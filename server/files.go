package main

import (
	"encoding/json"
	"errors"
	"io"
	"mime"
	"net/http"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"time"
	"unicode"
	"unicode/utf8"
)

type fileMeta struct {
	ID      string `json:"id"`
	Name    string `json:"name"`
	Type    string `json:"type"`
	Size    int64  `json:"size"`
	Source  string `json:"source"`
	Expires int64  `json:"expires"`
}

var artifact = regexp.MustCompile(`^([0-9a-f]{32})\.(blob|meta\.json|upload|pending)$`)

func cleanName(name string) string {
	name = strings.ReplaceAll(name, "\\", "/")
	name = filepath.Base(name)
	name = strings.Map(func(r rune) rune {
		if unicode.IsControl(r) || strings.ContainsRune(`<>:"/\|?*`, r) {
			return '_'
		}
		return r
	}, name)
	name = strings.Trim(name, " .")
	if name == "" {
		return "file"
	}
	stem := strings.ToUpper(strings.TrimRight(strings.SplitN(name, ".", 2)[0], " "))
	if winDevice.MatchString(stem) {
		name = "_" + name
	}
	for len(name) > 180 {
		_, n := utf8.DecodeLastRuneInString(name)
		name = name[:len(name)-n]
	}
	return strings.TrimRight(name, " .")
}

var winDevice = regexp.MustCompile(`^(CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|(?:COM|LPT)[0-9¹²³])$`)

func (s *relay) path(id, ext string) string { return filepath.Join(s.c.Store, id+ext) }

func (s *relay) restore() error {
	if err := os.MkdirAll(s.c.Store, 0700); err != nil {
		return err
	}
	entries, err := os.ReadDir(s.c.Store)
	if err != nil {
		return err
	}
	for _, e := range entries {
		m := artifact.FindStringSubmatch(e.Name())
		if m == nil || e.IsDir() || m[2] != "meta.json" {
			continue
		}
		raw, err := os.ReadFile(s.path(m[1], ".meta.json"))
		if err != nil {
			return err
		}
		var f fileMeta
		if err = json.Unmarshal(raw, &f); err != nil || f.ID != m[1] || f.Size < 0 || cleanName(f.Name) != f.Name {
			return errors.New("invalid file sidecar " + m[1])
		}
		stat, err := os.Lstat(s.path(f.ID, ".blob"))
		if err != nil || !stat.Mode().IsRegular() || stat.Size() != f.Size {
			return errors.New("missing or damaged blob " + f.ID)
		}
		s.files[f.ID] = f
		s.used += f.Size
	}
	for _, e := range entries {
		m := artifact.FindStringSubmatch(e.Name())
		if m == nil || e.IsDir() {
			continue
		}
		_, live := s.files[m[1]]
		if m[2] == "upload" || m[2] == "pending" || (m[2] == "blob" && !live) {
			if err := os.Remove(filepath.Join(s.c.Store, e.Name())); err != nil {
				return err
			}
		}
	}
	s.sweep()
	return nil
}

func (s *relay) fileListLocked(device string) []fileMeta {
	files := make([]fileMeta, 0, len(s.files))
	now := time.Now().Unix()
	for _, f := range s.files {
		if f.Expires > now && f.Source != device {
			files = append(files, f)
		}
	}
	sort.Slice(files, func(i, j int) bool {
		if files[i].Expires == files[j].Expires {
			return files[i].ID < files[j].ID
		}
		return files[i].Expires < files[j].Expires
	})
	return files
}

func (s *relay) removeLocked(f fileMeta) error {
	if err := os.Remove(s.path(f.ID, ".meta.json")); err != nil && !os.IsNotExist(err) {
		return err
	}
	if err := os.Remove(s.path(f.ID, ".blob")); err != nil && !os.IsNotExist(err) {
		return err
	}
	delete(s.files, f.ID)
	s.used -= f.Size
	s.fileVersion++
	s.notifyLocked()
	return nil
}

func (s *relay) uploadFile(w http.ResponseWriter, r *http.Request, device string) {
	length := r.ContentLength
	if length > s.c.FileLimit {
		fail(w, 413)
		return
	}
	s.mu.Lock()
	if len(s.files)+s.uploads+s.staged >= s.c.FileCount || (length >= 0 && length > s.c.StorageLimit-s.used-s.reserved) {
		s.mu.Unlock()
		fail(w, 507)
		return
	}
	if s.uploads >= 4 {
		s.mu.Unlock()
		fail(w, 429)
		return
	}
	reserved := max(length, 0)
	s.reserved += reserved
	s.uploads++
	s.mu.Unlock()
	defer func() { s.mu.Lock(); s.reserved -= reserved; s.uploads--; s.mu.Unlock() }()
	id := randomID(16)
	f, err := os.OpenFile(s.path(id, ".upload"), os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
	if err != nil {
		fail(w, 507)
		return
	}
	defer f.Close()
	defer os.Remove(s.path(id, ".upload"))
	defer os.Remove(s.path(id, ".pending"))
	buf := make([]byte, 64<<10)
	var size int64
	ctl := http.NewResponseController(w)
	for {
		ctl.SetReadDeadline(time.Now().Add(90 * time.Second))
		n, readErr := r.Body.Read(buf)
		if n > 0 {
			if int64(n) > s.c.FileLimit-size {
				fail(w, 413)
				return
			}
			if length < 0 {
				s.mu.Lock()
				if int64(n) > s.c.StorageLimit-s.used-s.reserved {
					s.mu.Unlock()
					fail(w, 507)
					return
				}
				s.reserved += int64(n)
				reserved += int64(n)
				s.mu.Unlock()
			}
			if _, err = f.Write(buf[:n]); err != nil {
				fail(w, 507)
				return
			}
			size += int64(n)
		}
		if readErr == io.EOF {
			break
		}
		if readErr != nil {
			fail(w, 400)
			return
		}
	}
	ctl.SetReadDeadline(time.Time{})
	if err = f.Close(); err != nil {
		fail(w, 507)
		return
	}
	name := cleanName(r.URL.Query().Get("name"))
	typ, _, err := mime.ParseMediaType(r.Header.Get("Content-Type"))
	if err != nil {
		typ = "application/octet-stream"
	}
	meta := fileMeta{id, name, typ, size, device, time.Now().Unix() + int64(s.c.FileSeconds)}
	raw, _ := json.Marshal(meta)
	if err = os.WriteFile(s.path(id, ".pending"), raw, 0600); err != nil {
		fail(w, 507)
		return
	}
	if err = os.Rename(s.path(id, ".upload"), s.path(id, ".blob")); err != nil {
		fail(w, 507)
		return
	}
	if err = os.Rename(s.path(id, ".pending"), s.path(id, ".meta.json")); err != nil {
		os.Remove(s.path(id, ".blob"))
		fail(w, 507)
		return
	}
	s.mu.Lock()
	s.files[id] = meta
	s.used += size
	s.reserved -= reserved
	reserved = 0
	s.fileVersion++
	s.notifyLocked()
	s.mu.Unlock()
	writeJSON(w, 201, meta)
}

func (s *relay) file(w http.ResponseWriter, r *http.Request) {
	id := r.PathValue("id")
	s.mu.Lock()
	f, ok := s.files[id]
	if !ok || f.Expires <= time.Now().Unix() {
		s.mu.Unlock()
		fail(w, 404)
		return
	}
	if r.Method == "DELETE" {
		err := s.removeLocked(f)
		s.mu.Unlock()
		if err != nil {
			fail(w, 500)
			return
		}
		w.WriteHeader(204)
		return
	}
	blob, err := os.Open(s.path(id, ".blob"))
	s.mu.Unlock()
	if err != nil {
		fail(w, 500)
		return
	}
	defer blob.Close()
	w.Header().Set("Content-Type", f.Type)
	w.Header().Set("Content-Disposition", mime.FormatMediaType("attachment", map[string]string{"filename": f.Name}))
	w.Header().Set("ETag", `"`+id+`"`)
	http.ServeContent(w, r, f.Name, time.Time{}, blob)
}
