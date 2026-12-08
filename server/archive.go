package main

import (
	"archive/tar"
	"encoding/json"
	"errors"
	"io"
	"mime"
	"net/http"
	"os"
	"path"
	"strconv"
	"strings"
	"time"
)

// The /files.tar routes let a Shortcut move any number of files with one
// action each way: Make Archive (tar) before sending, Extract Archive after
// receiving. Tar needs no compression work and streams in both directions.

// idleReader and idleWriter renew the connection deadline on every call, so a
// stalled peer is dropped while a slow transfer that keeps moving continues.
type idleReader struct {
	r   io.Reader
	ctl *http.ResponseController
}

func (d idleReader) Read(p []byte) (int, error) {
	d.ctl.SetReadDeadline(time.Now().Add(90 * time.Second))
	return d.r.Read(p)
}

type idleWriter struct {
	w   io.Writer
	ctl *http.ResponseController
}

func (d idleWriter) Write(p []byte) (int, error) {
	d.ctl.SetWriteDeadline(time.Now().Add(90 * time.Second))
	return d.w.Write(p)
}

// skipEntry reports entries an archiver adds beside the selected files, such
// as AppleDouble metadata.
func skipEntry(h *tar.Header) bool {
	if h.Typeflag != tar.TypeReg {
		return true
	}
	name := strings.ReplaceAll(h.Name, "\\", "/")
	base := path.Base(name)
	return strings.HasPrefix(base, "._") || base == ".DS_Store" || strings.HasPrefix(name, "__MACOSX/")
}

func typeByName(name string) string {
	if t, _, err := mime.ParseMediaType(mime.TypeByExtension(path.Ext(name))); err == nil {
		return t
	}
	return "application/octet-stream"
}

// uploadArchive publishes each regular file in a tar body as its own relay
// file. Either every file in the archive is published or none is.
func (s *relay) uploadArchive(w http.ResponseWriter, r *http.Request) {
	device := s.c.device(r)
	limit := s.c.StorageLimit + 16<<20 // headers and skipped entries
	if r.ContentLength > limit {
		fail(w, 413)
		return
	}
	s.mu.Lock()
	if s.uploads >= 4 {
		s.mu.Unlock()
		fail(w, 429)
		return
	}
	s.uploads++
	s.mu.Unlock()
	var staged []fileMeta
	var reserved int64
	committed := false
	defer func() {
		if !committed {
			for _, m := range staged {
				os.Remove(s.path(m.ID, ".upload"))
				os.Remove(s.path(m.ID, ".pending"))
			}
		}
		s.mu.Lock()
		s.reserved -= reserved
		if !committed {
			s.staged -= len(staged)
		}
		s.uploads--
		s.mu.Unlock()
	}()
	ctl := http.NewResponseController(w)
	defer ctl.SetReadDeadline(time.Time{})
	tr := tar.NewReader(idleReader{http.MaxBytesReader(w, r.Body, limit), ctl})
	expires := time.Now().Unix() + int64(s.c.FileSeconds)
	for {
		h, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			var tooBig *http.MaxBytesError
			if errors.As(err, &tooBig) {
				fail(w, 413)
			} else {
				fail(w, 400)
			}
			return
		}
		if skipEntry(h) {
			continue
		}
		if h.Size > s.c.FileLimit {
			fail(w, 413)
			return
		}
		// This archive's upload slot stands for the entry being written.
		s.mu.Lock()
		if len(s.files)+s.uploads+s.staged > s.c.FileCount || h.Size > s.c.StorageLimit-s.used-s.reserved {
			s.mu.Unlock()
			fail(w, 507)
			return
		}
		s.reserved += h.Size
		reserved += h.Size
		s.staged++
		s.mu.Unlock()
		name := cleanName(h.Name)
		m := fileMeta{randomID(16), name, typeByName(name), h.Size, device, expires}
		staged = append(staged, m)
		f, err := os.OpenFile(s.path(m.ID, ".upload"), os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
		if err != nil {
			fail(w, 507)
			return
		}
		_, err = io.CopyN(f, tr, h.Size)
		if closeErr := f.Close(); err == nil {
			err = closeErr
		}
		if err != nil {
			var disk *os.PathError
			if errors.As(err, &disk) {
				fail(w, 507)
			} else {
				fail(w, 400)
			}
			return
		}
	}
	if len(staged) == 0 {
		fail(w, 422)
		return
	}
	for i, m := range staged {
		raw, _ := json.Marshal(m)
		err := os.WriteFile(s.path(m.ID, ".pending"), raw, 0600)
		if err == nil {
			err = os.Rename(s.path(m.ID, ".upload"), s.path(m.ID, ".blob"))
		}
		if err == nil {
			err = os.Rename(s.path(m.ID, ".pending"), s.path(m.ID, ".meta.json"))
		}
		if err != nil {
			for _, done := range staged[:i+1] {
				os.Remove(s.path(done.ID, ".meta.json"))
				os.Remove(s.path(done.ID, ".blob"))
			}
			fail(w, 507)
			return
		}
	}
	s.mu.Lock()
	for _, m := range staged {
		s.files[m.ID] = m
		s.used += m.Size
	}
	s.reserved -= reserved
	reserved = 0
	s.staged -= len(staged)
	committed = true
	s.fileVersion++
	s.notifyLocked()
	s.mu.Unlock()
	writeJSON(w, 201, staged)
}

// takeFiles streams every file waiting for the caller as one tar and removes
// those files from the relay once the whole archive has been written.
func (s *relay) takeFiles(w http.ResponseWriter, r *http.Request) {
	if r.Method == http.MethodHead {
		fail(w, 405) // a HEAD must not consume the waiting files
		return
	}
	device := s.c.device(r)
	type waiting struct {
		m fileMeta
		f *os.File
	}
	var list []waiting
	defer func() {
		for _, o := range list {
			o.f.Close()
		}
	}()
	s.mu.Lock()
	for _, m := range s.fileListLocked(device) {
		// An open blob stays readable if expiry removes it mid-transfer.
		if f, err := os.Open(s.path(m.ID, ".blob")); err == nil {
			list = append(list, waiting{m, f})
		}
	}
	s.mu.Unlock()
	if len(list) == 0 {
		w.WriteHeader(204)
		return
	}
	w.Header().Set("Content-Type", "application/x-tar")
	w.Header().Set("Content-Disposition", `attachment; filename="files.tar"`)
	ctl := http.NewResponseController(w)
	defer ctl.SetWriteDeadline(time.Time{})
	tw := tar.NewWriter(idleWriter{w, ctl})
	seen := map[string]bool{}
	for _, o := range list {
		h := &tar.Header{Typeflag: tar.TypeReg, Name: uniqueName(o.m.Name, seen), Size: o.m.Size, Mode: 0644, ModTime: time.Unix(o.m.Expires-int64(s.c.FileSeconds), 0)}
		if tw.WriteHeader(h) != nil {
			return
		}
		if _, err := io.CopyN(tw, o.f, o.m.Size); err != nil {
			return
		}
	}
	if tw.Close() != nil || ctl.Flush() != nil {
		return
	}
	s.mu.Lock()
	for _, o := range list {
		if m, ok := s.files[o.m.ID]; ok {
			s.removeLocked(m)
		}
	}
	s.mu.Unlock()
}

// uniqueName numbers repeated names so extraction keeps every file.
func uniqueName(name string, seen map[string]bool) string {
	ext := path.Ext(name)
	stem := strings.TrimSuffix(name, ext)
	for i := 2; seen[strings.ToLower(name)]; i++ {
		name = stem + " (" + strconv.Itoa(i) + ")" + ext
	}
	seen[strings.ToLower(name)] = true
	return name
}
