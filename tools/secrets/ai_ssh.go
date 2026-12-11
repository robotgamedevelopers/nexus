package main

import (
	"bytes"
	"encoding/base64"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"slices"
	"strings"
	"syscall"
	"time"
)

// ai-ssh: a walled AI's nexus_ssh (drivers/rpc/nexus_rpc/broker_tools.py) runs as the AI's own login on the fleet
// machine, with the AI's own key, never the person's ssh setup (owner, 2026-12-11: "No other AIs should be able to get
// root."). The broker names the AI (the server's name for the session, never the AI's word) and the ssh or scp argv
// it built; this helper reads the AI's key ID_<NAME> from the server login's store, seat nexus-server, into a file of
// its own (a 0700 directory under the server's home, removed when the client ends), and runs the client with that
// key as its only identity. Nothing of the key reaches the broker, the AI or a log.
//
//	nexus-secrets ai-ssh <ai> -- <ssh or scp> -F /dev/null -oUser=<ai> ... -- <address> ...
//
// The argv must already be the AI's own (aiSSHArgvRefusal): no config file but /dev/null, the AI's own user, no agent,
// no ControlMaster socket, no forwarding. The helper puts the identity first, so no later option replaces it.
// Exit: the client's own status; 125 with one "nexus-ai-ssh:" line when the client never ran.

// aiSSHSeat is the seat of the server login's store that holds each AI's own key.
const aiSSHSeat = "nexus-server"

var aiSSHName = regexp.MustCompile(`^[a-z][a-z0-9]{0,31}$`)

// aiSSHClients are the clients the broker may name: the nova-fleet openssh build's links first, then the system's.
var aiSSHClients = []string{"/usr/local/bin/ssh", "/usr/local/bin/scp", "/usr/bin/ssh", "/usr/bin/scp"}

// aiSSHOptions are the only options an AI's own client call may carry (besides -q and -T); aiSSHFixed those whose
// value is fixed, every one of which it must carry: no agent, no ControlMaster socket, no forwarding, no other key,
// and a known host key.
var aiSSHOptions = map[string]bool{"batchmode": true, "connecttimeout": true, "loglevel": true, "clearallforwardings": true,
	"forwardagent": true, "identitiesonly": true, "identityagent": true, "controlpath": true, "controlmaster": true,
	"stricthostkeychecking": true}
var aiSSHFixed = map[string]string{"batchmode": "yes", "clearallforwardings": "yes", "forwardagent": "no",
	"identitiesonly": "yes", "identityagent": "none", "controlpath": "none", "controlmaster": "no",
	"stricthostkeychecking": "yes"}

// aiSSHSecret is the store name of an AI's own key: ID_ and its name in capitals.
func aiSSHSecret(ai string) string { return "ID_" + strings.ToUpper(ai) }

// aiSSHArgvRefusal says why argv is not an AI's own client call, or "".
func aiSSHArgvRefusal(ai string, argv []string) string {
	if !aiSSHName.MatchString(ai) {
		return fmt.Sprintf("the AI's name %q is no fleet login name: the login and its key ID_<NAME> are made only "+
			"for names of lowercase letters and digits, starting with a letter, at most 32 (no capitals, no '-')", ai)
	}
	if len(argv) < 4 || !slices.Contains(aiSSHClients, argv[0]) {
		return "the client is not one of " + strings.Join(aiSSHClients, ", ")
	}
	if argv[1] != "-F" || argv[2] != "/dev/null" || argv[3] != "-oUser="+ai {
		return "the client call must start -F /dev/null -oUser=" + ai
	}
	end := slices.Index(argv, "--")
	if end < 0 {
		return "the client call has no -- before its destination"
	}
	seen := map[string]bool{}
	for _, a := range argv[4:end] {
		if a == "-q" || a == "-T" {
			continue
		}
		key, value, ok := strings.Cut(strings.TrimPrefix(a, "-o"), "=")
		if !strings.HasPrefix(a, "-o") || !ok || !aiSSHOptions[strings.ToLower(key)] {
			return "the client call names " + a + ", which is not one of the AI's own options"
		}
		if want, fixed := aiSSHFixed[strings.ToLower(key)]; fixed && !strings.EqualFold(value, want) {
			return "the client call sets " + a + "; the AI's own call is " + key + "=" + want
		}
		seen[strings.ToLower(key)] = true
	}
	for key, want := range aiSSHFixed {
		if !seen[key] {
			return "the client call lacks -o" + key + "=" + want
		}
	}
	operands := argv[end+1:]
	remote := func(o string) bool {
		colon := strings.Index(o, ":")
		return colon > 0 && !strings.Contains(o[:colon], "/")
	}
	if filepath.Base(argv[0]) == "ssh" {
		if len(operands) < 2 || strings.ContainsAny(operands[0], "@:/") || strings.HasPrefix(operands[0], "-") {
			return "the ssh call names one machine by its address (no user@, no URI), then its command"
		}
	} else {
		n := 0
		for _, o := range operands {
			if remote(o) {
				n++
				if strings.ContainsAny(o[:strings.Index(o, ":")], "@[") {
					return "the scp call names the machine by its address alone (no user@)"
				}
			}
		}
		if len(operands) != 2 || n != 1 {
			return "the scp call copies one file between this machine and exactly one host:path"
		}
	}
	return ""
}

// aiSSHKey turns the stored value into the private key's text: the store keeps it base64 (one line), or as the key.
func aiSSHKey(value string) ([]byte, error) {
	const begin = "-----BEGIN OPENSSH PRIVATE KEY-----"
	if strings.HasPrefix(value, begin) {
		return []byte(strings.TrimSpace(value) + "\n"), nil
	}
	raw, err := base64.StdEncoding.DecodeString(strings.TrimSpace(value))
	if err != nil || !bytes.HasPrefix(raw, []byte(begin)) {
		return nil, errors.New("the stored key is neither an OpenSSH private key nor one in base64")
	}
	return raw, nil
}

// aiSSHHost is how ai-ssh reaches the machine: the store's value for a name, a directory for the key, the client, and
// the clock (now, and after, which runs f once d has passed and returns what stops it).
type aiSSHHost struct {
	value  func(name string) (string, error)
	keyDir string
	run    func(argv, env []string) (int, error)
	env    []string
	now    func() time.Time
	after  func(d time.Duration, f func()) (stop func())
}

// aiSSHKeyLife is how long a call's key file stays: past the client's login (its ConnectTimeout is 15 s); aiSSHStale
// how old a key directory a killed helper left must be before a later call removes it.
const (
	aiSSHKeyLife = 2 * time.Minute
	aiSSHStale   = 10 * time.Minute
)

var aiSSHLeft = regexp.MustCompile(`^[a-z][a-z0-9]{0,31}-[0-9]+$`)

// aiSSHKeyDir makes the key directory if it is not there and refuses one that is not this login's own: a directory, no
// link, owned by this login, 0700; its parent owned by this login and writable by no one else.
func aiSSHKeyDir(dir string) error {
	if err := os.MkdirAll(dir, 0o700); err != nil {
		return fmt.Errorf("could not make %s: %v", dir, err)
	}
	for _, c := range []struct {
		path string
		deny os.FileMode
	}{{dir, 0o077}, {filepath.Dir(dir), 0o022}} {
		info, err := os.Lstat(c.path)
		if err != nil {
			return err
		}
		st, ok := info.Sys().(*syscall.Stat_t)
		if !info.IsDir() || info.Mode()&os.ModeSymlink != 0 || !ok || st.Uid != uint32(os.Geteuid()) ||
			info.Mode().Perm()&c.deny != 0 {
			return fmt.Errorf("%s is not a directory of this login's that no one else can reach (want owner %d, "+
				"no %o bits); fix it: chmod %o %s", c.path, os.Geteuid(), c.deny, 0o777&^c.deny, c.path)
		}
	}
	return nil
}

// aiSSHSweep removes the key directories killed helpers left in dir, those older than aiSSHStale.
func aiSSHSweep(dir string, now time.Time) {
	entries, err := os.ReadDir(dir)
	if err != nil {
		return
	}
	for _, e := range entries {
		if !aiSSHLeft.MatchString(e.Name()) {
			continue
		}
		path := filepath.Join(dir, e.Name())
		if info, err := os.Lstat(path); err == nil && info.IsDir() && now.Sub(info.ModTime()) > aiSSHStale {
			_ = os.RemoveAll(path)
		}
	}
}

func aiSSH(h aiSSHHost, args []string, stderr io.Writer) int {
	fail := func(format string, a ...any) int {
		fmt.Fprintf(stderr, "nexus-ai-ssh: "+format+"\n", a...)
		return 125
	}
	if len(args) < 3 || args[1] != "--" {
		return fail("usage: nexus-secrets ai-ssh <ai> -- <ssh or scp> ...")
	}
	ai, argv := args[0], args[2:]
	if why := aiSSHArgvRefusal(ai, argv); why != "" {
		return fail("refused: %s", why)
	}
	name := aiSSHSecret(ai)
	value, err := h.value(name)
	if err != nil || value == "" {
		return fail("%s has no key of its own: the server login's store holds no %s in seat %s (the operator stores "+
			"it: nova-secrets set %s --as %s); nexus_ssh never falls back to the person's keys", ai, name, aiSSHSeat,
			name, aiSSHSeat)
	}
	key, err := aiSSHKey(value)
	if err != nil {
		return fail("%s in seat %s: %v", name, aiSSHSeat, err)
	}
	if err := aiSSHKeyDir(h.keyDir); err != nil {
		return fail("%v", err)
	}
	aiSSHSweep(h.keyDir, h.now())
	dir, err := os.MkdirTemp(h.keyDir, ai+"-")
	if err != nil {
		return fail("could not make a key directory: %v", err)
	}
	defer os.RemoveAll(dir)
	file := filepath.Join(dir, "key")
	if err := os.WriteFile(file, key, 0o600); err != nil {
		return fail("could not write the key: %v", err)
	}
	clear(key)
	// The client reads its key once, to log in; the file goes after aiSSHKeyLife whatever the call does next (a job's
	// wait may hold the client for hours). A helper killed outright (the broker ends a call with SIGKILL) leaves its
	// directory, which the next call's sweep removes.
	stop := h.after(aiSSHKeyLife, func() { _ = os.RemoveAll(dir) })
	defer stop()
	full := append([]string{argv[0], "-oIdentityFile=" + file}, argv[1:]...)
	code, err := h.run(full, h.env)
	if err != nil {
		return fail("%s did not run: %v", argv[0], err)
	}
	return code
}

// aiSSHMain is ai-ssh on the real machine: the store read through nova-secrets exec's own code, the key directory in
// the server's home (no AI's wall reads ~/.nexus), the client with the login's plain environment and no agent.
func aiSSHMain(args []string) int {
	h, err := serverHost()
	if err != nil {
		fmt.Fprintln(os.Stderr, "nexus-ai-ssh:", err)
		return 125
	}
	env := envWhere(h.environ, func(k string) bool { return k != "SSH_AUTH_SOCK" && k != "SSH_AGENT_PID" })
	host := aiSSHHost{
		keyDir: filepath.Join(h.home, ".nexus", "server", "ai-ssh"),
		env:    env,
		now:    time.Now,
		after: func(d time.Duration, f func()) func() {
			t := time.AfterFunc(d, f)
			return func() { t.Stop() }
		},
		value: func(name string) (string, error) {
			var diag bytes.Buffer
			got := ""
			t := tool{strings.NewReader(""), &diag, &diag, h.environ, h.sops, nil, h.lookPath, renameSynced}
			t.become = func(_, env []string) error {
				for _, kv := range env {
					if k, v, _ := strings.Cut(kv, "="); k == name {
						got = v
					}
				}
				return nil
			}
			flags := []string{"exec", "--only", name, "--as", aiSSHSeat}
			if h.sopsPath != "" {
				flags = append(flags, "--sops", h.sopsPath)
			}
			if code := t.main(append(flags, "--", "/bin/sh")); code != 0 {
				return "", errors.New(strings.TrimSpace(diag.String()))
			}
			return got, nil
		},
		run: func(argv, env []string) (int, error) {
			cmd := exec.Command(argv[0], argv[1:]...)
			cmd.Env, cmd.Stdin, cmd.Stdout, cmd.Stderr = env, os.Stdin, os.Stdout, os.Stderr
			err := cmd.Run()
			var exit *exec.ExitError
			if errors.As(err, &exit) {
				if ws, ok := exit.Sys().(syscall.WaitStatus); ok && ws.Signaled() {
					return 128 + int(ws.Signal()), nil
				}
				return exit.ExitCode(), nil
			}
			if err != nil {
				return 0, err
			}
			return 0, nil
		},
	}
	return aiSSH(host, args, os.Stderr)
}
