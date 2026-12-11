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
)

const testAIKey = "-----BEGIN OPENSSH PRIVATE KEY-----\nAAAA\n-----END OPENSSH PRIVATE KEY-----\n"

func ownArgv(ai string, extra ...string) []string {
	argv := []string{"/usr/bin/ssh", "-F", "/dev/null", "-oUser=" + ai, "-oBatchMode=yes", "-oConnectTimeout=15",
		"-oClearAllForwardings=yes", "-oForwardAgent=no", "-oIdentitiesOnly=yes", "-oIdentityAgent=none",
		"-oControlPath=none", "-oControlMaster=no", "-oStrictHostKeyChecking=yes"}
	return append(append(argv, extra...), "--", "amd-1.example.ts.net", "id")
}

func TestAISSHRunsTheClientWithTheAIsOwnKeyOnly(t *testing.T) {
	dir := t.TempDir()
	var ran []string
	var keyText string
	h := aiSSHHost{
		keyDir: filepath.Join(dir, "ai-ssh"),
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
	h := aiSSHHost{keyDir: t.TempDir(), value: func(string) (string, error) { return testAIKey, nil },
		run: func([]string, []string) (int, error) { t.Fatal("the client ran"); return 0, nil }}
	bad := map[string][]string{
		"person's config":   append([]string{"/usr/bin/ssh", "-F", "/Users/x/.ssh/config"}, ownArgv("stella")[3:]...),
		"another user":      ownArgv("glenn"),
		"an identity":       ownArgv("stella", "-i/Users/x/.ssh/id_ed25519"),
		"an identity file":  ownArgv("stella", "-oIdentityFile=/Users/x/.ssh/id"),
		"agent forwarding":  ownArgv("stella", "-A"),
		"a proxy command":   ownArgv("stella", "-oProxyCommand=sh -c id"),
		"a mux socket":      append(ownArgv("stella")[:11], append([]string{"-oControlPath=/tmp/cm", "-oControlMaster=no", "-oStrictHostKeyChecking=yes"}, ownArgv("stella")[14:]...)...),
		"an agent":          ownArgv("stella", "-oIdentityAgent=/tmp/agent"),
		"another program":   append([]string{"/bin/sh"}, ownArgv("stella")[1:]...),
		"no host key check": ownArgv("stella", "-oStrictHostKeyChecking=no"),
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
	h := aiSSHHost{keyDir: t.TempDir(), value: func(string) (string, error) { return "", errors.New("no-name") },
		run: func([]string, []string) (int, error) { t.Fatal("the client ran"); return 0, nil }}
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
		h := aiSSHHost{keyDir: t.TempDir(), value: func(string) (string, error) { return testAIKey, nil },
			run: func([]string, []string) (int, error) { ran = true; return 0, nil }}
		var stderr bytes.Buffer
		if code := aiSSH(h, one.Argv[2:], &stderr); code != 0 || !ran {
			t.Errorf("%s: exit %d %q", name, code, stderr.String())
		}
	}
}
