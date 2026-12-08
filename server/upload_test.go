package main

import (
	"errors"
	"io"
	"net/http"
	"os"
	"strings"
	"testing"
	"time"
)

func TestInFlightQuotaAndInterruptedUpload(t *testing.T) {
	f := setup(t)
	f.s.c.StorageLimit = 10
	f.s.c.FileLimit = 10
	body, writer := io.Pipe()
	request, err := http.NewRequest("POST", f.h.URL+"/files?name=interrupted", body)
	if err != nil {
		t.Fatal(err)
	}
	request.Header.Set("Authorization", "Bearer "+f.s.c.Tokens["iphone"])
	ended := make(chan struct{})
	go func() {
		defer close(ended)
		response, _ := f.h.Client().Do(request)
		if response != nil {
			response.Body.Close()
		}
	}()
	defer writer.Close()
	if _, err = io.WriteString(writer, "12345678"); err != nil {
		t.Fatal(err)
	}
	wait := func(test func() bool) {
		t.Helper()
		until := time.Now().Add(4 * time.Second)
		for time.Now().Before(until) {
			f.s.mu.Lock()
			ok := test()
			f.s.mu.Unlock()
			if ok {
				return
			}
			time.Sleep(5 * time.Millisecond)
		}
		t.Fatal("upload state transition timed out")
	}
	wait(func() bool { return f.s.reserved == 8 })
	f.check(f.request("POST", "/files", "windows", "", strings.NewReader("123")), 507)
	f.check(f.request("GET", "/files", "windows", "", nil), 200)
	writer.CloseWithError(errors.New("simulate interrupted network"))
	<-ended
	wait(func() bool { return f.s.uploads == 0 })
	files, err := os.ReadDir(f.s.c.Store)
	if err != nil || len(files) != 0 {
		t.Fatal("incomplete upload was published or left on disk")
	}
	f.check(f.request("POST", "/files", "windows", "", strings.NewReader("1234567890")), 201)
}

func TestRecoveryRemovesOnlyOwnedStagingFiles(t *testing.T) {
	f := setup(t)
	for _, suffix := range []string{".upload", ".pending", ".blob"} {
		if err := os.WriteFile(f.s.path(randomID(16), suffix), []byte("staging"), 0600); err != nil {
			t.Fatal(err)
		}
	}
	if err := os.WriteFile(f.s.path("unrelated", ".txt"), []byte("keep"), 0600); err != nil {
		t.Fatal(err)
	}
	if _, err := newRelay(f.s.c); err != nil {
		t.Fatal(err)
	}
	entries, err := os.ReadDir(f.s.c.Store)
	if err != nil || len(entries) != 1 || entries[0].Name() != "unrelated.txt" {
		t.Fatal("startup cleanup")
	}
}

func TestSanitizedFilenameSurvivesReload(t *testing.T) {
	for _, original := range []string{"CON." + strings.Repeat("a", 200), strings.Repeat("é", 100) + ".txt", " .. ", "../NUL", "ok.txt"} {
		name := cleanName(original)
		if len(name) > 180 || name == "" || cleanName(name) != name {
			t.Fatalf("invalid persisted filename %q", name)
		}
	}
}
