package main

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"image/png"
	"io"
	"mime"
	"net/http"
	"net/url"
	"strings"
	"sync"
	"time"
	"unicode/utf8"
)

const inlineLimit = 32 << 10

type clipMeta struct {
	Revision string  `json:"revision"`
	Source   string  `json:"source"`
	Type     string  `json:"type"`
	Size     int     `json:"size"`
	Expires  int64   `json:"expires"`
	Text     *string `json:"text,omitempty"`
}
type relay struct {
	c                        config
	mux                      *http.ServeMux
	mu                       sync.Mutex
	clip                     *clipMeta
	body                     []byte
	files                    map[string]fileMeta
	used, reserved           int64
	uploads                  int
	staged                   int // archive entries written but not yet published
	clipUploads              chan struct{}
	clipVersion, fileVersion uint64
	listeners                map[chan struct{}]bool
}

func newRelay(c config) (*relay, error) {
	s := &relay{c: c, files: map[string]fileMeta{}, listeners: map[chan struct{}]bool{}, clipUploads: make(chan struct{}, 2), mux: http.NewServeMux()}
	if err := s.restore(); err != nil {
		return nil, err
	}
	s.mux.HandleFunc("GET /health", func(w http.ResponseWriter, r *http.Request) { w.WriteHeader(204) })
	s.mux.HandleFunc("POST /clipboard", func(w http.ResponseWriter, r *http.Request) { s.setClipboard(w, r, s.c.device(r)) })
	s.mux.HandleFunc("GET /clipboard", s.getClipboard)
	s.mux.HandleFunc("GET /events", s.events)
	s.mux.HandleFunc("POST /files", func(w http.ResponseWriter, r *http.Request) { s.uploadFile(w, r, s.c.device(r)) })
	s.mux.HandleFunc("GET /files", func(w http.ResponseWriter, r *http.Request) {
		s.mu.Lock()
		v := s.fileListLocked(s.c.device(r))
		s.mu.Unlock()
		if r.URL.Query().Get("view") == "shortcuts" {
			menu := make(map[string]string, len(v))
			for _, f := range v {
				menu[f.Name+" ["+f.ID+"]"] = "/files/" + f.ID + "/" + url.PathEscape(f.Name)
			}
			writeJSON(w, 200, menu)
			return
		}
		writeJSON(w, 200, v)
	})
	s.mux.HandleFunc("POST /files.tar", s.uploadArchive)
	s.mux.HandleFunc("GET /files.tar", s.takeFiles)
	for _, pattern := range []string{"DELETE /files/{id}", "GET /files/{id}", "GET /files/{id}/{filename}"} {
		s.mux.HandleFunc(pattern, s.file)
	}
	return s, nil
}
func (s *relay) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Cache-Control", "no-store")
	w.Header().Set("X-Content-Type-Options", "nosniff")
	if r.URL.Path != "/health" && s.c.device(r) == "" {
		w.Header().Set("WWW-Authenticate", "Bearer")
		fail(w, 401)
		return
	}
	s.mux.ServeHTTP(w, r)
}
func fail(w http.ResponseWriter, status int) { http.Error(w, http.StatusText(status), status) }
func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(status)
	json.NewEncoder(w).Encode(v)
}
func (s *relay) notifyLocked() {
	for ch := range s.listeners {
		select {
		case ch <- struct{}{}:
		default:
		}
	}
}
func (s *relay) sweep() {
	s.mu.Lock()
	defer s.mu.Unlock()
	now := time.Now().Unix()
	if s.clip != nil && s.clip.Expires <= now {
		s.clip = nil
		s.body = nil
		s.clipVersion++
		s.notifyLocked()
	}
	for _, f := range s.files {
		if f.Expires <= now {
			s.removeLocked(f)
		}
	}
}
func (s *relay) currentLocked() *clipMeta {
	if s.clip != nil && s.clip.Expires > time.Now().Unix() {
		return s.clip
	}
	return nil
}

var pngMagic = []byte("\x89PNG\r\n\x1a\n")

// setClipboard accepts UTF-8 text or PNG. A client that declares neither type,
// such as a Shortcut posting a file, gets its body classified by content.
func (s *relay) setClipboard(w http.ResponseWriter, r *http.Request, device string) {
	declared, _, _ := mime.ParseMediaType(r.Header.Get("Content-Type"))
	if r.ContentLength > s.c.ClipLimit {
		fail(w, 413)
		return
	}
	select {
	case s.clipUploads <- struct{}{}:
		defer func() { <-s.clipUploads }()
	default:
		fail(w, 429)
		return
	}
	ctl := http.NewResponseController(w)
	ctl.SetReadDeadline(time.Now().Add(90 * time.Second))
	defer ctl.SetReadDeadline(time.Time{})
	data, err := io.ReadAll(http.MaxBytesReader(w, r.Body, s.c.ClipLimit))
	if err != nil {
		var tooBig *http.MaxBytesError
		if errors.As(err, &tooBig) {
			fail(w, 413)
		} else {
			fail(w, 400)
		}
		return
	}
	typ := declared
	if typ != "text/plain" && typ != "image/png" {
		if strings.HasPrefix(typ, "image/") {
			fail(w, 415) // Windows renders PNG only. Shortcuts convert first.
			return
		}
		typ = "text/plain"
		if bytes.HasPrefix(data, pngMagic) {
			typ = "image/png"
		}
	}
	if typ == "text/plain" {
		data = bytes.TrimPrefix(data, []byte("\xef\xbb\xbf"))
	}
	if len(data) == 0 {
		fail(w, 400)
		return
	}
	meta := &clipMeta{Revision: randomID(16), Source: device, Type: typ, Size: len(data), Expires: time.Now().Unix() + int64(s.c.ClipboardSeconds)}
	if typ == "text/plain" {
		if !utf8.Valid(data) || bytes.IndexByte(data, 0) >= 0 {
			fail(w, 415)
			return
		}
		if len(data) <= inlineLimit {
			v := string(data)
			meta.Text = &v
		}
	} else {
		img, err := png.DecodeConfig(bytes.NewReader(data))
		if err != nil || int64(img.Width) > 16000000/int64(img.Height) {
			fail(w, 422)
			return
		}
	}
	s.mu.Lock()
	if r.Header.Get("If-None-Match") == "*" && s.currentLocked() != nil {
		s.mu.Unlock()
		fail(w, 412)
		return
	}
	if match := r.Header.Get("If-Match"); match != "" && (s.currentLocked() == nil || match != quote(s.clip.Revision)) {
		s.mu.Unlock()
		fail(w, 412)
		return
	}
	s.clip = meta
	s.body = data
	s.clipVersion++
	s.notifyLocked()
	s.mu.Unlock()
	w.Header().Set("ETag", quote(meta.Revision))
	w.WriteHeader(204)
}
func quote(id string) string { return `"` + id + `"` }
func (s *relay) getClipboard(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	m := s.currentLocked()
	data := s.body
	s.mu.Unlock()
	if m == nil {
		w.WriteHeader(204)
		return
	}
	tag := quote(m.Revision)
	w.Header().Set("ETag", tag)
	if match := r.Header.Get("If-Match"); match != "" && match != tag {
		fail(w, 412)
		return
	}
	if r.Header.Get("If-None-Match") == tag {
		w.WriteHeader(304)
		return
	}
	typ := m.Type
	// Windows client release 1 compares this header exactly. Other clients,
	// such as Shortcuts, should not have to guess the text encoding.
	if typ == "text/plain" && r.UserAgent() != "iOS Windows Share/1" {
		typ += "; charset=utf-8"
	}
	w.Header().Set("Content-Type", typ)
	w.Header().Set("Content-Length", fmt.Sprint(m.Size))
	w.Write(data)
}
func (s *relay) events(w http.ResponseWriter, r *http.Request) {
	device := s.c.device(r)
	ch := make(chan struct{}, 1)
	s.mu.Lock()
	if len(s.listeners) >= 32 {
		s.mu.Unlock()
		fail(w, 429)
		return
	}
	s.listeners[ch] = true
	s.mu.Unlock()
	defer func() { s.mu.Lock(); delete(s.listeners, ch); s.mu.Unlock() }()
	w.Header().Set("Content-Type", "text/event-stream")
	w.Header().Set("X-Accel-Buffering", "no")
	ctl := http.NewResponseController(w)
	tick := time.NewTicker(25 * time.Second)
	defer tick.Stop()
	var cv, fv uint64
	first := true
	for {
		s.mu.Lock()
		state := map[string]any{"device": device}
		if first || cv != s.clipVersion {
			state["clipboard"] = s.currentLocked()
		}
		if first || fv != s.fileVersion {
			state["files"] = s.fileListLocked(device)
		}
		cv, fv = s.clipVersion, s.fileVersion
		s.mu.Unlock()
		if len(state) > 1 {
			event := "change"
			if first {
				event = "snapshot"
			}
			first = false
			data, err := json.Marshal(state)
			if err != nil {
				return
			}
			ctl.SetWriteDeadline(time.Now().Add(10 * time.Second))
			if _, err = fmt.Fprintf(w, "event: %s\ndata: %s\n\n", event, data); err != nil || ctl.Flush() != nil {
				return
			}
			ctl.SetWriteDeadline(time.Time{})
		}
		select {
		case <-r.Context().Done():
			return
		case <-ch:
		case <-tick.C:
			ctl.SetWriteDeadline(time.Now().Add(10 * time.Second))
			if _, err := io.WriteString(w, ": keepalive\n\n"); err != nil || ctl.Flush() != nil {
				return
			}
			ctl.SetWriteDeadline(time.Time{})
		}
	}
}
