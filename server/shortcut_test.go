package main

import (
	"archive/tar"
	"bytes"
	"context"
	"encoding/json"
	"image"
	"image/png"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"testing"
	"time"
)

const phoneIP = "100.64.0.10"

// phone configures address identity and returns a request helper that sends
// requests the way a Shortcut reaches the relay: through a connection the
// server attributes to tailscaled, with no Authorization header and the
// forwarded tailnet address that Tailscale Serve adds. The fixture's own
// server stays unproxied.
func phone(f *fixture) func(method, path, mime string, body io.Reader, headers ...string) *http.Response {
	f.s.c.Addresses = map[string][]string{"iphone": {phoneIP, "fd7a:115c:a1e0::a"}}
	if err := f.s.c.validate(); err != nil {
		f.Fatal(err)
	}
	direct := f.h
	f.h = httptest.NewUnstartedServer(f.s)
	f.h.Config.ConnContext = func(ctx context.Context, _ net.Conn) context.Context {
		return context.WithValue(ctx, fromProxy{}, true)
	}
	f.h.Start()
	f.Cleanup(f.h.Close)
	proxied := f.h
	return func(method, path, mime string, body io.Reader, headers ...string) *http.Response {
		f.Helper()
		req, err := http.NewRequest(method, f.h.URL+path, body)
		if err != nil {
			f.Fatal(err)
		}
		if mime != "" {
			req.Header.Set("Content-Type", mime)
		}
		req.Header.Set("X-Forwarded-For", phoneIP)
		server := proxied
		for i := 0; i < len(headers); i += 2 {
			if headers[i] == "Direct" {
				server = direct
				continue
			}
			req.Header.Set(headers[i], headers[i+1])
		}
		req.URL.Host = server.Listener.Addr().String()
		r, err := server.Client().Do(req)
		if err != nil {
			f.Fatal(err)
		}
		return r
	}
}

func TestAddressIdentity(t *testing.T) {
	f := setup(t)
	do := phone(f)
	f.check(do("GET", "/clipboard", "", nil), 204)
	f.check(do("GET", "/clipboard", "", nil, "X-Forwarded-For", "100.64.0.9"), 401)
	f.check(do("GET", "/clipboard", "", nil, "X-Forwarded-For", "fd7a:115c:a1e0::a"), 204)
	f.check(do("GET", "/clipboard", "", nil, "Authorization", "Bearer wrong"), 401)
	f.check(do("POST", "/clipboard", "", strings.NewReader("hi")), 204)
	f.s.mu.Lock()
	source := f.s.clip.Source
	f.s.mu.Unlock()
	if source != "iphone" {
		t.Fatal("source", source)
	}
	// A local process that connects directly cannot claim the address.
	f.check(do("GET", "/clipboard", "", nil, "Direct", ""), 401)
}

func TestPeerUID(t *testing.T) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer ln.Close()
	client, err := net.Dial("tcp", ln.Addr().String())
	if err != nil {
		t.Fatal(err)
	}
	defer client.Close()
	server, err := ln.Accept()
	if err != nil {
		t.Fatal(err)
	}
	defer server.Close()
	if uid, ok := peerUID(server); !ok || uid != os.Getuid() {
		t.Fatal("socket owner lookup", uid, ok)
	}
}

func TestShortcutClipboard(t *testing.T) {
	f := setup(t)
	do := phone(f)
	text := "héllo\n🙂"
	f.check(do("POST", "/clipboard", "application/octet-stream", strings.NewReader("\xef\xbb\xbf"+text)), 204)
	r := do("GET", "/clipboard", "", nil)
	if r.Header.Get("Content-Type") != "text/plain; charset=utf-8" || string(f.check(r, 200)) != text {
		t.Fatal("shortcut text round trip")
	}
	r = f.request("GET", "/clipboard", "windows", "", nil, "User-Agent", "iOS Windows Share/1")
	if r.Header.Get("Content-Type") != "text/plain" {
		t.Fatal("Windows release 1 needs the exact type")
	}
	f.check(r, 200)
	var b bytes.Buffer
	png.Encode(&b, image.NewRGBA(image.Rect(0, 0, 4, 4)))
	f.check(do("POST", "/clipboard", "", bytes.NewReader(b.Bytes())), 204)
	r = do("GET", "/clipboard", "", nil)
	if r.Header.Get("Content-Type") != "image/png" || !bytes.Equal(f.check(r, 200), b.Bytes()) {
		t.Fatal("sniffed PNG")
	}
	f.check(do("POST", "/clipboard", "image/jpeg", strings.NewReader("\xff\xd8\xff")), 415)
	f.check(do("POST", "/clipboard", "", strings.NewReader("\xff\xd8\xff")), 415)
	f.check(do("POST", "/clipboard", "", strings.NewReader("")), 400)
}

func TestShortcutFilePicker(t *testing.T) {
	f := setup(t)
	path := "/files?view=shortcuts"
	f.check(f.request("GET", path, "", "", nil), 401)
	f.check(f.request("POST", "/files?name=Notes%20%231.txt", "windows", "", strings.NewReader("notes")), 201)
	f.check(f.request("POST", "/files?name=Notes%20%231.txt", "windows", "", strings.NewReader("notes")), 201)
	f.check(f.request("POST", "/files?name=own.txt", "iphone", "", strings.NewReader("own")), 201)
	var menu map[string]string
	if err := json.Unmarshal(f.check(f.request("GET", path, "iphone", "", nil), 200), &menu); err != nil {
		t.Fatal(err)
	}
	if len(menu) != 2 {
		t.Fatalf("expected two distinct files, got %v", menu)
	}
	for label, path := range menu {
		if !strings.HasPrefix(label, "Notes #1.txt [") || !strings.HasSuffix(path, "/Notes%20%231.txt") {
			t.Fatalf("unexpected file picker entry %q: %q", label, path)
		}
		if body := string(f.check(f.request("GET", path, "iphone", "", nil), 200)); body != "notes" {
			t.Fatalf("unexpected download %q", body)
		}
	}
}

func makeTar(t *testing.T, entries ...*tar.Header) *bytes.Buffer {
	var b bytes.Buffer
	tw := tar.NewWriter(&b)
	for _, h := range entries {
		if err := tw.WriteHeader(h); err != nil {
			t.Fatal(err)
		}
		if h.Typeflag == tar.TypeReg {
			tw.Write(bytes.Repeat([]byte{'x'}, int(h.Size)))
		}
	}
	tw.Close()
	return &b
}

func TestSendArchive(t *testing.T) {
	f := setup(t)
	do := phone(f)
	reg := func(name string, size int64) *tar.Header {
		return &tar.Header{Typeflag: tar.TypeReg, Name: name, Size: size, Mode: 0644}
	}
	archive := makeTar(t,
		&tar.Header{Typeflag: tar.TypeDir, Name: "Folder/", Mode: 0755},
		reg("Folder/notes é.txt", 5),
		reg("IMG_0001.HEIC", 3),
		reg("._IMG_0001.HEIC", 2),
		&tar.Header{Typeflag: tar.TypeSymlink, Name: "link", Linkname: "/etc/passwd"},
	)
	var sent []fileMeta
	if err := json.Unmarshal(f.check(do("POST", "/files.tar", "application/x-tar", archive), 201), &sent); err != nil {
		t.Fatal(err)
	}
	if len(sent) != 2 || sent[0].Name != "notes é.txt" || sent[0].Type != "text/plain" || sent[1].Name != "IMG_0001.HEIC" || sent[1].Source != "iphone" {
		t.Fatalf("unpacked %+v", sent)
	}
	var listed []fileMeta
	json.Unmarshal(f.check(f.request("GET", "/files", "windows", "", nil), 200), &listed)
	if len(listed) != 2 {
		t.Fatal("Windows does not see unpacked files")
	}
	got := f.check(f.request("GET", "/files/"+sent[0].ID+"/x", "windows", "", nil), 200)
	if string(got) != "xxxxx" {
		t.Fatal("content")
	}

	f.s.c.FileLimit = 4
	f.check(do("POST", "/files.tar", "", makeTar(t, reg("ok", 1), reg("big", 5))), 413)
	f.check(do("POST", "/files.tar", "", strings.NewReader("not a tar archive at all")), 400)
	f.check(do("POST", "/files.tar", "", makeTar(t, &tar.Header{Typeflag: tar.TypeDir, Name: "d/"})), 422)
	f.s.mu.Lock()
	clean := len(f.s.files) == 2 && f.s.reserved == 0 && f.s.staged == 0 && f.s.uploads == 0
	f.s.mu.Unlock()
	entries, _ := os.ReadDir(f.s.c.Store)
	if !clean || len(entries) != 4 {
		t.Fatal("failed archive left state or files", len(entries))
	}
}

func TestTakeFiles(t *testing.T) {
	f := setup(t)
	do := phone(f)
	f.check(do("GET", "/files.tar", "", nil), 204)
	for _, up := range [][2]string{{"a.txt", "one"}, {"A.txt", "two"}, {"b é.txt", "three"}} {
		f.check(f.request("POST", "/files?name="+strings.ReplaceAll(up[0], " ", "%20"), "windows", "", strings.NewReader(up[1])), 201)
	}
	f.check(do("POST", "/files.tar", "", makeTar(t, &tar.Header{Typeflag: tar.TypeReg, Name: "mine", Size: 1})), 201)
	f.check(do("HEAD", "/files.tar", "", nil), 405)
	tr := tar.NewReader(bytes.NewReader(f.check(do("GET", "/files.tar", "", nil), 200)))
	got := map[string]string{}
	for {
		h, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatal(err)
		}
		b, _ := io.ReadAll(tr)
		got[h.Name] = string(b)
	}
	if len(got) != 3 || got["b é.txt"] != "three" || got["a.txt"]+got["A (2).txt"] != "onetwo" && got["A.txt"]+got["a (2).txt"] != "twoone" {
		t.Fatalf("archive %v", got)
	}
	f.check(do("GET", "/files.tar", "", nil), 204)
	var left []fileMeta
	json.Unmarshal(f.check(f.request("GET", "/files", "windows", "", nil), 200), &left)
	if len(left) != 1 || left[0].Name != "mine" {
		t.Fatal("sender's own file must stay for Windows")
	}

	// An interrupted download keeps the files.
	big := bytes.Repeat([]byte{'z'}, 32<<20)
	f.check(f.request("POST", "/files?name=big", "windows", "", bytes.NewReader(big)), 201)
	r := do("GET", "/files.tar", "", nil)
	io.ReadFull(r.Body, make([]byte, 4096))
	r.Body.Close()
	time.Sleep(300 * time.Millisecond)
	f.s.mu.Lock()
	n := len(f.s.fileListLocked("iphone"))
	f.s.mu.Unlock()
	if n != 1 {
		t.Fatal("interrupted download removed files")
	}
}

func TestPickIPhone(t *testing.T) {
	phone := tsNode{DNSName: "my-phone.example.ts.net.", OS: "iOS", TailscaleIPs: []string{"100.64.0.10"}}
	pad := tsNode{DNSName: "my-pad.example.ts.net.", OS: "iOS", TailscaleIPs: []string{"100.64.0.11"}}
	pc := tsNode{DNSName: "my-pc.example.ts.net.", OS: "windows", TailscaleIPs: []string{"100.64.0.12"}}
	one := tsStatus{Peer: map[string]tsNode{"a": phone, "c": pc}}
	if p, err := pickIPhone(one, "auto", nil); err != nil || p.name() != "my-phone" {
		t.Fatal("single iOS device", p, err)
	}
	two := tsStatus{Peer: map[string]tsNode{"a": phone, "b": pad, "c": pc}}
	if _, err := pickIPhone(two, "auto", nil); err == nil || !strings.Contains(err.Error(), "my-pad, my-phone") {
		t.Fatal("ambiguous devices must be listed", err)
	}
	if p, err := pickIPhone(two, "auto", []string{"100.64.0.11"}); err != nil || p.name() != "my-pad" {
		t.Fatal("keep the configured device", p, err)
	}
	if p, err := pickIPhone(two, "MY-PHONE", nil); err != nil || p.name() != "my-phone" {
		t.Fatal("pick by name", p, err)
	}
	if _, err := pickIPhone(one, "missing", nil); err == nil {
		t.Fatal("unknown name accepted")
	}
	if _, err := pickIPhone(tsStatus{}, "auto", nil); err == nil {
		t.Fatal("no phone accepted")
	}
}
