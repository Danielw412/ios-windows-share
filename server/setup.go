package main

import (
	"encoding/json"
	"errors"
	"fmt"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"slices"
	"sort"
	"strconv"
	"strings"
)

// tsNode and tsStatus hold the fields setup reads from `tailscale status --json`.
type tsNode struct {
	DNSName      string
	OS           string
	TailscaleIPs []string
}

type tsStatus struct {
	BackendState string
	Self         tsNode
	Peer         map[string]tsNode
}

// name is the device name shown in the Tailscale admin console. iOS reports
// "localhost" as its host name, so the MagicDNS label is used instead.
func (n tsNode) name() string { return strings.SplitN(n.DNSName, ".", 2)[0] }

func tailscaleStatus() (tsStatus, error) {
	var st tsStatus
	out, err := exec.Command("tailscale", "status", "--json").Output()
	if err != nil {
		return st, errors.New("could not run 'tailscale status'. Install Tailscale and run 'sudo tailscale up'")
	}
	if err = json.Unmarshal(out, &st); err != nil {
		return st, errors.New("could not read 'tailscale status --json'")
	}
	if st.BackendState != "Running" || st.Self.DNSName == "" {
		return st, errors.New("tailscale is not connected. Run 'sudo tailscale up' first")
	}
	return st, nil
}

// pickIPhone finds the tailnet device whose addresses identify the iPhone.
// With "auto" it accepts the only iOS device, or the one already configured.
func pickIPhone(st tsStatus, want string, current []string) (tsNode, error) {
	var found []tsNode
	for _, p := range st.Peer {
		if want == "auto" && strings.EqualFold(p.OS, "iOS") || want != "auto" && strings.EqualFold(p.name(), want) {
			found = append(found, p)
		}
	}
	sort.Slice(found, func(i, j int) bool { return found[i].name() < found[j].name() })
	if len(found) == 1 {
		return found[0], nil
	}
	if want != "auto" {
		return tsNode{}, fmt.Errorf("no tailnet device is named %q", want)
	}
	if len(found) == 0 {
		return tsNode{}, errors.New("no iPhone is on this tailnet yet. Install Tailscale on the iPhone, sign in to the same tailnet, then run the installer again")
	}
	names := make([]string, len(found))
	for i, p := range found {
		if slices.Equal(p.TailscaleIPs, current) {
			return p, nil
		}
		names[i] = p.name()
	}
	return tsNode{}, fmt.Errorf("found several iOS devices (%s). Run the installer again with IPHONE=<name>", strings.Join(names, ", "))
}

func writeConfig(path string, c config) error {
	if err := os.MkdirAll(filepath.Dir(path), 0700); err != nil {
		return err
	}
	data, err := json.MarshalIndent(c, "", "  ")
	if err != nil {
		return err
	}
	tmp := path + ".tmp"
	os.Remove(tmp)
	if err = os.WriteFile(tmp, append(data, '\n'), 0600); err != nil {
		return err
	}
	return os.Rename(tmp, path)
}

// runSetup creates the configuration on first run and keeps existing tokens and
// limits on later runs. It records the iPhone's tailnet addresses, publishes
// the relay with Tailscale Serve, and prints what the other devices need.
func runSetup(path, iphone string, port int) error {
	st, err := tailscaleStatus()
	if err != nil {
		return err
	}
	c := defaults()
	c.Listen = net.JoinHostPort("127.0.0.1", strconv.Itoa(port))
	if data, err := os.ReadFile(path); err == nil {
		c = config{}
		if err = json.Unmarshal(data, &c); err != nil {
			return fmt.Errorf("%s is not valid JSON", path)
		}
	} else if !errors.Is(err, os.ErrNotExist) {
		return err
	}
	phone := "not configured"
	if iphone != "none" {
		p, err := pickIPhone(st, iphone, c.Addresses["iphone"])
		switch {
		case err == nil:
			if c.Addresses == nil {
				c.Addresses = map[string][]string{}
			}
			c.Addresses["iphone"] = p.TailscaleIPs
			phone = p.name() + " (" + strings.Join(p.TailscaleIPs, ", ") + ")"
		case iphone == "auto":
			fmt.Fprintln(os.Stderr, "warning:", err)
			if len(c.Addresses["iphone"]) > 0 {
				phone = "unchanged (" + strings.Join(c.Addresses["iphone"], ", ") + ")"
			}
		default:
			return err
		}
	}
	if err = c.validate(); err != nil {
		return err
	}
	if err = writeConfig(path, c); err != nil {
		return err
	}
	_, p, _ := net.SplitHostPort(c.Listen)
	serve := exec.Command("tailscale", "serve", "--bg", "--https="+p, "http://"+c.Listen)
	serve.Stdout, serve.Stderr = os.Stderr, os.Stderr
	if serve.Run() != nil {
		return errors.New("'tailscale serve' failed. If it reported a permission problem, run 'sudo tailscale set --operator=$USER' and run the installer again")
	}
	fmt.Printf("Relay URL:      https://%s:%s\n", strings.TrimSuffix(st.Self.DNSName, "."), p)
	fmt.Printf("iPhone:         %s\n", phone)
	fmt.Printf("Windows token:  %s\n", c.Tokens["windows"])
	return nil
}
