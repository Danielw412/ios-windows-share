package main

import (
	"context"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"log"
	"net"
	"net/http"
	"net/netip"
	"os"
	"os/signal"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"time"
)

type config struct {
	Listen           string            `json:"listen"`
	Store            string            `json:"file_directory"`
	Tokens           map[string]string `json:"tokens"`
	ClipboardSeconds int               `json:"clipboard_ttl_seconds"`
	FileSeconds      int               `json:"file_ttl_seconds"`
	ClipLimit        int64             `json:"clipboard_bytes"`
	FileLimit        int64             `json:"file_bytes"`
	StorageLimit     int64             `json:"storage_bytes"`
	FileCount        int               `json:"file_count"`
	// Addresses maps a device name to the tailnet IPs that identify it
	// without a token. Tailscale Serve sets X-Forwarded-For to the
	// connecting node's address and replaces any value a client sends. The
	// header is trusted only on connections opened by root, which is how
	// tailscaled runs, so other local accounts cannot claim an address.
	Addresses map[string][]string `json:"addresses,omitempty"`
	peers     map[netip.Addr]string
}

func randomID(n int) string {
	b := make([]byte, n)
	if _, err := rand.Read(b); err != nil {
		panic(err)
	}
	return hex.EncodeToString(b)
}

func defaults() config {
	return config{Listen: "127.0.0.1:8799", Store: "files", Tokens: map[string]string{"windows": randomID(32), "iphone": randomID(32)}, ClipboardSeconds: 3600, FileSeconds: 86400, ClipLimit: 8 << 20, FileLimit: 1 << 30, StorageLimit: 4 << 30, FileCount: 256}
}

func (c *config) validate() error {
	host, _, err := net.SplitHostPort(c.Listen)
	if err != nil || !net.ParseIP(host).IsLoopback() {
		return errors.New("listen must use a loopback IP")
	}
	if c.Store == "" || c.ClipboardSeconds < 1 || c.FileSeconds < 1 || c.ClipboardSeconds > 31536000 || c.FileSeconds > 31536000 || c.ClipLimit < 1 || c.ClipLimit > 64<<20 || c.FileLimit < 1 || c.StorageLimit < c.FileLimit || c.FileCount < 1 || c.FileCount > 4096 || len(c.Tokens) == 0 {
		return errors.New("invalid storage, lifetime, or token settings")
	}
	seen := map[string]bool{}
	for name, t := range c.Tokens {
		if name == "" || len(t) < 32 || seen[t] || strings.ContainsAny(t, " \r\n\t") {
			return errors.New("device names and unique tokens of at least 32 characters required")
		}
		seen[t] = true
	}
	c.peers = map[netip.Addr]string{}
	for name, ips := range c.Addresses {
		for _, ip := range ips {
			a, err := netip.ParseAddr(ip)
			if name == "" || err != nil || c.peers[a.Unmap()] != "" {
				return errors.New("addresses need device names and distinct IPs")
			}
			c.peers[a.Unmap()] = name
		}
	}
	return nil
}

// device identifies the caller by bearer token or, when the request carries
// no Authorization header, by the tailnet address Tailscale Serve forwarded.
func (c config) device(r *http.Request) string {
	auth := r.Header.Get("Authorization")
	if auth == "" {
		if proxied, _ := r.Context().Value(fromProxy{}).(bool); !proxied {
			return ""
		}
		v := r.Header.Values("X-Forwarded-For")
		if len(v) == 0 {
			return ""
		}
		last := v[len(v)-1]
		last = strings.TrimSpace(last[strings.LastIndexByte(last, ',')+1:])
		a, err := netip.ParseAddr(last)
		if err != nil {
			return ""
		}
		return c.peers[a.Unmap()]
	}
	token, ok := strings.CutPrefix(auth, "Bearer ")
	if !ok || token == "" {
		return ""
	}
	got := sha256.Sum256([]byte(token))
	for id, v := range c.Tokens {
		want := sha256.Sum256([]byte(v))
		if subtle.ConstantTimeCompare(got[:], want[:]) == 1 {
			return id
		}
	}
	return ""
}

type fromProxy struct{}

// procAddr formats an address the way /proc/net/tcp and tcp6 print it: each
// 32-bit word of the IP in hex as the CPU stores it, then the port.
func procAddr(a netip.AddrPort) string {
	ip := a.Addr().AsSlice()
	var b strings.Builder
	for i := 0; i < len(ip); i += 4 {
		fmt.Fprintf(&b, "%08X", binary.NativeEndian.Uint32(ip[i:i+4]))
	}
	fmt.Fprintf(&b, ":%04X", a.Port())
	return b.String()
}

// peerUID returns the account that owns the client end of a loopback TCP
// connection, read from the kernel's socket table.
func peerUID(c net.Conn) (int, bool) {
	peer, err1 := netip.ParseAddrPort(c.RemoteAddr().String())
	local, err2 := netip.ParseAddrPort(c.LocalAddr().String())
	if err1 != nil || err2 != nil || !peer.Addr().IsLoopback() {
		return 0, false
	}
	table := "/proc/net/tcp"
	if peer.Addr().Is6() {
		table = "/proc/net/tcp6"
	}
	data, err := os.ReadFile(table)
	if err != nil {
		return 0, false
	}
	from, to := procAddr(peer), procAddr(local)
	for _, line := range strings.Split(string(data), "\n") {
		f := strings.Fields(line)
		if len(f) > 7 && f[1] == from && f[2] == to {
			uid, err := strconv.Atoi(f[7])
			return uid, err == nil
		}
	}
	return 0, false
}

var version = "dev" // set at release build time

func main() {
	log.SetFlags(0)
	path := flag.String("config", "relay.json", "private JSON configuration")
	initFile := flag.Bool("init", false, "create configuration with random per-device tokens")
	doSetup := flag.Bool("setup", false, "create or update the configuration, enable Tailscale Serve, and print pairing details")
	iphone := flag.String("iphone", "auto", "with -setup: tailnet device name of the iPhone, auto, or none")
	port := flag.Int("port", 8799, "with -setup: port for a new configuration")
	device := flag.String("show-token", "", "write one device token to standard output for pairing")
	showVersion := flag.Bool("version", false, "print the version")
	flag.Parse()
	if *showVersion {
		fmt.Println(version)
		return
	}
	if *initFile {
		f, err := os.OpenFile(*path, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
		if err != nil {
			log.Fatal(err)
		}
		enc := json.NewEncoder(f)
		enc.SetIndent("", "  ")
		if err := errors.Join(enc.Encode(defaults()), f.Close()); err != nil {
			log.Fatal(errors.Join(err, os.Remove(*path)))
		}
		return
	}
	if *doSetup {
		if err := runSetup(*path, *iphone, *port); err != nil {
			log.Fatal("setup: ", err)
		}
		return
	}
	data, err := os.ReadFile(*path)
	if err != nil {
		log.Fatal(err)
	}
	var c config
	if err = json.Unmarshal(data, &c); err != nil {
		log.Fatal("invalid configuration JSON")
	}
	if err = c.validate(); err != nil {
		log.Fatal(err)
	}
	if *device != "" {
		token, ok := c.Tokens[*device]
		if !ok {
			log.Fatal("unknown device")
		}
		fmt.Println(token)
		return
	}
	if !filepath.IsAbs(c.Store) {
		c.Store = filepath.Join(filepath.Dir(*path), c.Store)
	}
	// Recovery removes abandoned uploads. Only the process holding this
	// directory lock may recover or serve the shared store.
	if err = os.MkdirAll(c.Store, 0700); err != nil {
		log.Fatal(err)
	}
	store, err := os.Open(c.Store)
	if err != nil {
		log.Fatal(err)
	}
	defer store.Close()
	if err = syscall.Flock(int(store.Fd()), syscall.LOCK_EX|syscall.LOCK_NB); err != nil {
		log.Fatal("another relay holds the file directory, or locking is unavailable")
	}
	relay, err := newRelay(c)
	if err != nil {
		log.Fatal(err)
	}
	srv := http.Server{Addr: c.Listen, Handler: relay, ReadHeaderTimeout: 10 * time.Second, IdleTimeout: 90 * time.Second, MaxHeaderBytes: 16 << 10}
	if len(c.peers) > 0 {
		srv.ConnContext = func(ctx context.Context, conn net.Conn) context.Context {
			if uid, ok := peerUID(conn); ok && uid == 0 {
				ctx = context.WithValue(ctx, fromProxy{}, true)
			}
			return ctx
		}
	}
	signals := make(chan os.Signal, 1)
	signal.Notify(signals, syscall.SIGTERM, syscall.SIGINT)
	go func() {
		tick := time.NewTicker(time.Minute)
		defer tick.Stop()
		for {
			select {
			case <-tick.C:
				relay.sweep()
			case <-signals:
				srv.Close()
				return
			}
		}
	}()
	fmt.Println("share-relay", version, "listening on", c.Listen)
	if err := srv.ListenAndServe(); !errors.Is(err, http.ErrServerClosed) {
		log.Fatal(err)
	}
}
