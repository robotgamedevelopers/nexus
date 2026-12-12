package main

import (
	"bytes"
	"encoding/base64"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
	"time"
)

const testAIKey = "-----BEGIN OPENSSH PRIVATE KEY-----\nAAAA\n-----END OPENSSH PRIVATE KEY-----\n"

func ownArgv(ai string, extra ...string) []string {
	argv := []string{"/usr/bin/ssh", "-F", "/dev/null", "-oUser=" + ai, "-oBatchMode=yes", "-oConnectTimeout=15",
		"-oClearAllForwardings=yes", "-oForwardAgent=no", "-oIdentitiesOnly=yes", "-oIdentityAgent=none",
		"-oControlPath=none", "-oControlMaster=no", "-oStrictHostKeyChecking=yes"}
	return append(append(argv, extra...), "--", "amd-1.example.ts.net", "id")
}

func TestAISSHRunsTheClientWithTheAIsOwnKeyOnly(t *testing.T) {
	var ran []string
	var keyText string
	h := aiSSHHost{
		keyDir: testKeyDir(t),
		value: func(name string) (string, error) {
			if name != "ID_STELLA" {
				return "", errors.New("no such name")
			}
			return base64.StdEncoding.EncodeToString([]byte(testAIKey)), nil
		},
		run: func(argv, env []string) (int, error) {
			ran = argv
			file := strings.TrimPrefix(argv[1], "-oIdentityFile=")
			info, err := os.Stat(file)
			if err != nil || info.Mode().Perm() != 0o600 {
				t.Fatalf("key file %s: %v %v", file, info, err)
			}
			raw, _ := os.ReadFile(file)
			keyText = string(raw)
			return 7, nil
		},
	}
	h.now, h.after = fakeClock(nil)
	var stderr bytes.Buffer
	if code := aiSSH(h, append([]string{"stella", "--"}, ownArgv("stella")...), &stderr); code != 7 {
		t.Fatalf("exit %d, %s", code, stderr.String())
	}
	if ran[0] != "/usr/bin/ssh" || !strings.HasPrefix(ran[1], "-oIdentityFile=") || keyText != testAIKey {
		t.Fatalf("argv %v key %q", ran, keyText)
	}
	if left, _ := os.ReadDir(h.keyDir); len(left) != 0 {
		t.Fatalf("the key outlived the client: %v", left)
	}
}

func TestAISSHRefusesAnythingButTheAIsOwnCall(t *testing.T) {
	h := aiSSHHost{keyDir: testKeyDir(t), value: func(string) (string, error) { return testAIKey, nil },
		run: func([]string, []string) (int, error) { t.Fatal("the client ran"); return 0, nil }}
	h.now, h.after = fakeClock(nil)
	bad := map[string][]string{
		"person's config":           append([]string{"/usr/bin/ssh", "-F", "/Users/x/.ssh/config"}, ownArgv("stella")[3:]...),
		"another user":              ownArgv("glenn"),
		"an identity":               ownArgv("stella", "-i/Users/x/.ssh/id_ed25519"),
		"an identity file":          ownArgv("stella", "-oIdentityFile=/Users/x/.ssh/id"),
		"agent forwarding":          ownArgv("stella", "-A"),
		"a proxy command":           ownArgv("stella", "-oProxyCommand=sh -c id"),
		"a mux socket":              append(ownArgv("stella")[:11], append([]string{"-oControlPath=/tmp/cm", "-oControlMaster=no", "-oStrictHostKeyChecking=yes"}, ownArgv("stella")[14:]...)...),
		"an agent":                  ownArgv("stella", "-oIdentityAgent=/tmp/agent"),
		"another program":           append([]string{"/bin/sh"}, ownArgv("stella")[1:]...),
		"no host key check":         ownArgv("stella", "-oStrictHostKeyChecking=no"),
		"a user in the destination": append(ownArgv("stella")[:len(ownArgv("stella"))-2], "glenn@amd-1", "id"),
		"an ssh URI":                append(ownArgv("stella")[:len(ownArgv("stella"))-2], "ssh://glenn@amd-1", "id"),
		"scp between two hosts": append(append([]string{"/usr/bin/scp"}, ownArgv("stella")[1:len(ownArgv("stella"))-2]...),
			"amd-1:/etc/x", "amd-2:/tmp/x"),
		"scp as another user": append(append([]string{"/usr/bin/scp"}, ownArgv("stella")[1:len(ownArgv("stella"))-2]...),
			"/tmp/f", "glenn@amd-1:/tmp/x"),
		"scp with no host": append(append([]string{"/usr/bin/scp"}, ownArgv("stella")[1:len(ownArgv("stella"))-2]...),
			"/tmp/f", "/tmp/x"),
	}
	for what, argv := range bad {
		ai := "stella"
		var stderr bytes.Buffer
		if code := aiSSH(h, append([]string{ai, "--"}, argv...), &stderr); code != 125 || !strings.HasPrefix(stderr.String(), "nexus-ai-ssh: refused") {
			t.Errorf("%s: exit %d %q", what, code, stderr.String())
		}
	}
	for _, ai := range []string{"Stella", "../x", "", "a-b"} {
		var stderr bytes.Buffer
		if code := aiSSH(h, append([]string{ai, "--"}, ownArgv(ai)...), &stderr); code != 125 {
			t.Errorf("AI %q: exit %d", ai, code)
		}
	}
}

func TestAISSHWithNoKeyNeverFallsBack(t *testing.T) {
	h := aiSSHHost{keyDir: testKeyDir(t), value: func(string) (string, error) { return "", errors.New("no-name") },
		run: func([]string, []string) (int, error) { t.Fatal("the client ran"); return 0, nil }}
	h.now, h.after = fakeClock(nil)
	var stderr bytes.Buffer
	if code := aiSSH(h, append([]string{"johnny", "--"}, ownArgv("johnny")...), &stderr); code != 125 ||
		!strings.Contains(stderr.String(), "ID_JOHNNY") || !strings.Contains(stderr.String(), "never falls back") {
		t.Fatalf("exit %d %q", code, stderr.String())
	}
}

func TestAISSHKeyForms(t *testing.T) {
	for _, v := range []string{testAIKey, base64.StdEncoding.EncodeToString([]byte(testAIKey))} {
		if k, err := aiSSHKey(v); err != nil || string(k) != testAIKey {
			t.Errorf("%q: %q %v", v[:8], k, err)
		}
	}
	if _, err := aiSSHKey("bm90IGEga2V5"); err == nil {
		t.Error("a value that is no key was taken")
	}
	if !slices.Contains(aiSSHClients, "/usr/bin/scp") {
		t.Error("scp is a client")
	}
}

// The broker's own client calls (tests/driver/ai_ssh_cases.json, made by broker_tools.own_argv) are what ai-ssh takes.
func TestAISSHTakesTheBrokersCalls(t *testing.T) {
	raw, err := os.ReadFile(filepath.Join("..", "..", "tests", "driver", "ai_ssh_cases.json"))
	if err != nil {
		t.Fatal(err)
	}
	var cases map[string]json.RawMessage
	if err := json.Unmarshal(raw, &cases); err != nil {
		t.Fatal(err)
	}
	for name, c := range cases {
		if name == "note" {
			continue
		}
		var one struct {
			AI   string   `json:"ai"`
			Argv []string `json:"argv"`
		}
		if err := json.Unmarshal(c, &one); err != nil {
			t.Fatal(err)
		}
		if one.Argv[1] != "ai-ssh" || one.Argv[2] != one.AI || one.Argv[3] != "--" {
			t.Fatalf("%s: %v", name, one.Argv)
		}
		ran := false
		h := aiSSHHost{keyDir: testKeyDir(t), value: func(string) (string, error) { return testAIKey, nil },
			run: func([]string, []string) (int, error) { ran = true; return 0, nil }}
		h.now, h.after = fakeClock(nil)
		var stderr bytes.Buffer
		if code := aiSSH(h, one.Argv[2:], &stderr); code != 0 || !ran {
			t.Errorf("%s: exit %d %q", name, code, stderr.String())
		}
	}
}

// fakeClock is a clock that stands still at a fixed time and runs nothing later; fired collects what after was given.
func fakeClock(fired *[]time.Duration) (func() time.Time, func(time.Duration, func()) func()) {
	at := time.Date(2026, 12, 11, 12, 0, 0, 0, time.UTC)
	return func() time.Time { return at }, func(d time.Duration, f func()) func() {
		if fired != nil {
			*fired = append(*fired, d)
		}
		return func() {}
	}
}

func TestAISSHSweepsWhatAKilledCallLeftAndRefusesALooseDirectory(t *testing.T) {
	keys := testKeyDir(t)
	root := filepath.Dir(keys)
	if err := aiSSHKeyDir(keys); err != nil {
		t.Fatal(err)
	}
	now := time.Date(2026, 12, 11, 12, 0, 0, 0, time.UTC)
	for name, age := range map[string]time.Duration{"stella-111": time.Hour, "johnny-222": time.Minute, "keep": time.Hour} {
		p := filepath.Join(keys, name)
		if err := os.Mkdir(p, 0o700); err != nil {
			t.Fatal(err)
		}
		if err := os.Chtimes(p, now.Add(-age), now.Add(-age)); err != nil {
			t.Fatal(err)
		}
	}
	aiSSHSweep(keys, now)
	for name, kept := range map[string]bool{"stella-111": false, "johnny-222": true, "keep": true} {
		if _, err := os.Stat(filepath.Join(keys, name)); (err == nil) != kept {
			t.Errorf("%s: kept %v, want %v", name, err == nil, kept)
		}
	}
	if err := os.Chmod(keys, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := aiSSHKeyDir(keys); err == nil || !strings.Contains(err.Error(), "chmod 700") {
		t.Fatalf("a 0755 key directory was taken: %v", err)
	}
	_ = os.Chmod(keys, 0o700)
	if err := os.Chmod(root, 0o777); err != nil {
		t.Fatal(err)
	}
	if err := aiSSHKeyDir(keys); err == nil {
		t.Fatal("a key directory under a world-writable parent was taken")
	}
	_ = os.Chmod(root, 0o700)
	link := filepath.Join(root, "link")
	if err := os.Symlink(keys, link); err != nil {
		t.Fatal(err)
	}
	if err := aiSSHKeyDir(link); err == nil {
		t.Fatal("a link was taken as the key directory")
	}
}

func TestAISSHKeyGoesAfterItsLife(t *testing.T) {
	var fired []time.Duration
	h := aiSSHHost{keyDir: testKeyDir(t), value: func(string) (string, error) { return testAIKey, nil },
		run: func([]string, []string) (int, error) { return 0, nil }}
	h.now, h.after = fakeClock(&fired)
	var stderr bytes.Buffer
	if code := aiSSH(h, append([]string{"stella", "--"}, ownArgv("stella")...), &stderr); code != 0 {
		t.Fatalf("exit %d %s", code, stderr.String())
	}
	if len(fired) != 1 || fired[0] != aiSSHKeyLife {
		t.Fatalf("after: %v", fired)
	}
}

// testKeyDir is a key directory to be, under a parent only this login may write: a test's temporary directory follows
// the umask (0775 on a CI runner), which ai-ssh rightly refuses.
func testKeyDir(t *testing.T) string {
	root := t.TempDir()
	if err := os.Chmod(root, 0o700); err != nil {
		t.Fatal(err)
	}
	return filepath.Join(root, "ai-ssh")
}
