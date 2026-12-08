package main

import (
	"bufio"
	"bytes"
	"encoding/json"
	"image"
	"image/png"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"testing"
	"time"
)

type fixture struct {
	*testing.T
	s *relay
	h *httptest.Server
}

func setup(t *testing.T) *fixture {
	c := defaults()
	c.Store = t.TempDir()
	s, e := newRelay(c)
	if e != nil {
		t.Fatal(e)
	}
	h := httptest.NewServer(s)
	t.Cleanup(h.Close)
	return &fixture{t, s, h}
}
func (f *fixture) request(method, path, device, mime string, body io.Reader, headers ...string) *http.Response {
	f.Helper()
	req, e := http.NewRequest(method, f.h.URL+path, body)
	if e != nil {
		f.Fatal(e)
	}
	req.Header.Set("Content-Type", mime)
	req.Header.Set("Authorization", "Bearer "+f.s.c.Tokens[device])
	for i := 0; i < len(headers); i += 2 {
		req.Header.Set(headers[i], headers[i+1])
	}
	r, e := f.h.Client().Do(req)
	if e != nil {
		f.Fatal(e)
	}
	return r
}
func (f *fixture) check(r *http.Response, status int) []byte {
	f.Helper()
	defer r.Body.Close()
	b, e := io.ReadAll(r.Body)
	if e != nil || r.StatusCode != status {
		f.Fatalf("want %d got %d, read error %v", status, r.StatusCode, e)
	}
	return b
}
func TestClipboardAndReconnect(t *testing.T) {
	f := setup(t)
	f.check(f.request("GET", "/clipboard", "", "", nil), 401)
	f.check(f.request("GET", "/clipboard", "windows", "", nil), 204)
	stream := f.request("GET", "/events", "windows", "", nil)
	defer stream.Body.Close()
	scanner := bufio.NewScanner(stream.Body)
	next := func() map[string]any {
		t.Helper()
		var state map[string]any
		for scanner.Scan() {
			line := scanner.Text()
			if strings.HasPrefix(line, "data: ") {
				if e := json.Unmarshal([]byte(line[6:]), &state); e != nil {
					t.Fatal(e)
				}
			}
			if line == "" {
				return state
			}
		}
		t.Fatal("stream closed")
		return nil
	}
	if _, ok := next()["files"]; !ok {
		t.Fatal("missing snapshot")
	}
	body := "multiline\r\n🙂"
	up := f.request("POST", "/clipboard", "iphone", "text/plain", strings.NewReader(body))
	tag := up.Header.Get("ETag")
	f.check(up, 204)
	clip := next()["clipboard"].(map[string]any)
	if clip["text"] != body || clip["source"] != "iphone" {
		t.Fatal("inline text or source")
	}
	stream.Body.Close()
	f.check(f.request("POST", "/clipboard", "windows", "text/plain", strings.NewReader("stale initial write"), "If-None-Match", "*"), 412)
	f.check(f.request("POST", "/clipboard", "windows", "text/plain", strings.NewReader("stale"), "If-Match", `"old"`), 412)
	large := strings.Repeat("a", inlineLimit+1)
	f.check(f.request("POST", "/clipboard", "iphone", "text/plain", strings.NewReader(large), "If-Match", tag), 204)
	stream = f.request("GET", "/events", "windows", "", nil)
	defer stream.Body.Close()
	scanner = bufio.NewScanner(stream.Body)
	clip = next()["clipboard"].(map[string]any)
	if _, ok := clip["text"]; ok {
		t.Fatal("oversized inline")
	}
	f.check(f.request("GET", "/clipboard", "windows", "", nil, "If-Match", tag), 412)
	if string(f.check(f.request("GET", "/clipboard", "windows", "", nil), 200)) != large {
		t.Fatal("fetch latest")
	}
	f.check(f.request("POST", "/clipboard", "iphone", "image/png", strings.NewReader("bad")), 422)
	var b bytes.Buffer
	png.Encode(&b, image.NewRGBA(image.Rect(0, 0, 2, 3)))
	f.check(f.request("POST", "/clipboard", "iphone", "image/png", bytes.NewReader(b.Bytes())), 204)
	if !bytes.Equal(b.Bytes(), f.check(f.request("GET", "/clipboard", "windows", "", nil), 200)) {
		t.Fatal("PNG changed")
	}
}
func TestFiles(t *testing.T) {
	f := setup(t)
	f.s.c.StorageLimit = 10
	f.s.c.FileLimit = 8
	var m fileMeta
	if e := json.Unmarshal(f.check(f.request("POST", "/files?name=..%2FCON.txt", "iphone", "application/octet-stream", strings.NewReader("12345678")), 201), &m); e != nil {
		t.Fatal(e)
	}
	if m.Name != "_CON.txt" {
		t.Fatal("filename")
	}
	if string(f.check(f.request("GET", "/files", "iphone", "", nil), 200)) != "[]\n" {
		t.Fatal("sender sees own upload")
	}
	if !strings.Contains(string(f.check(f.request("GET", "/files", "windows", "", nil), 200)), m.ID) {
		t.Fatal("recipient missing upload")
	}
	if string(f.check(f.request("GET", "/files/"+m.ID+"/"+m.Name, "windows", "", nil, "Range", "bytes=4-"), 206)) != "5678" {
		t.Fatal("range")
	}
	if _, e := newRelay(f.s.c); e != nil {
		t.Fatal(e)
	}
	f.check(f.request("POST", "/files", "iphone", "", strings.NewReader("123456789")), 413)
	f.check(f.request("POST", "/files", "iphone", "", io.NopCloser(strings.NewReader("123"))), 507)
	f.check(f.request("DELETE", "/files/"+m.ID, "windows", "", nil), 204)
	f.check(f.request("GET", "/files/"+m.ID, "windows", "", nil), 404)
	f.check(f.request("POST", "/files", "iphone", "", strings.NewReader("12345678")), 201)
	entries, _ := os.ReadDir(f.s.c.Store)
	if len(entries) != 2 {
		t.Fatal("leftover artifacts", len(entries))
	}
}
func TestExpiryAndRecovery(t *testing.T) {
	f := setup(t)
	f.check(f.request("POST", "/clipboard", "iphone", "text/plain", strings.NewReader("x")), 204)
	var m fileMeta
	json.Unmarshal(f.check(f.request("POST", "/files", "iphone", "", strings.NewReader("x")), 201), &m)
	restored, e := newRelay(f.s.c)
	if e != nil || len(restored.files) != 1 || restored.clip != nil {
		t.Fatal("restart")
	}
	f.s.mu.Lock()
	m.Expires = time.Now().Unix() - 1
	f.s.files[m.ID] = m
	f.s.clip.Expires = m.Expires
	f.s.mu.Unlock()
	f.check(f.request("GET", "/files/"+m.ID, "windows", "", nil), 404)
	f.check(f.request("GET", "/clipboard", "windows", "", nil), 204)
	f.s.sweep()
	if f.s.used != 0 || f.s.body != nil {
		t.Fatal("expiry cleanup")
	}
}
