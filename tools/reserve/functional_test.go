//go:build functional

package main

// nexus_reserve run end to end: the built helper and the packaged wall beside it (as a server build stages them), a
// granted AI, a bound project, and real processes. Run by CI's go-functional jobs (.github/go-tests.sh tools/reserve
// -tags functional .), on Linux and on macOS.

import (
	"bytes"
	"encoding/json"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"testing"
)

var (
	buildOnce sync.Once
	helper    string
	buildErr  error
)

// built is nexus-reserve with nexus-sandbox beside it, built once for the package.
func built(t *testing.T) string {
	t.Helper()
	buildOnce.Do(func() {
		dir, err := os.MkdirTemp("", "nexus-reserve-bin-")
		if err != nil {
			buildErr = err
			return
		}
		helper = filepath.Join(dir, "nexus-reserve")
		for _, b := range [][2]string{{".", helper}, {"../sandbox", filepath.Join(dir, "nexus-sandbox")}} {
			cmd := exec.Command("go", "build", "-o", b[1], ".")
			cmd.Dir = b[0]
			if out, err := cmd.CombinedOutput(); err != nil {
				buildErr = errors.New(string(out))
				return
			}
		}
	})
	if buildErr != nil {
		t.Fatal(buildErr)
	}
	return helper
}

type host struct {
	t              *testing.T
	state, project string
}

// newHost is a server directory of capacity slots, and a project beside it.
func newHost(t *testing.T, capacity string) host {
	root, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	h := host{t: t, state: filepath.Join(root, "state"), project: filepath.Join(root, "project")}
	for _, d := range []string{filepath.Join(h.state, "reserve"), h.project} {
		if err := os.MkdirAll(d, 0700); err != nil {
			t.Fatal(err)
		}
	}
	if err := os.WriteFile(filepath.Join(h.state, "reserve", "capacity"), []byte(capacity+"\n"), 0600); err != nil {
		t.Fatal(err)
	}
	return h
}

// call is one MCP call of session's: the helper's exit, its answer (stdout) and its message (stderr).
func (h host) call(session string, args map[string]any) (int, map[string]any, string) {
	h.t.Helper()
	body, err := json.Marshal(args)
	if err != nil {
		h.t.Fatal(err)
	}
	cmd := exec.Command(built(h.t), "mcp-call", filepath.Join(h.state, "reserve", session), "test-ai", h.project)
	// Nothing of the test's environment but TMPDIR, where the run's own directory is made (os.MkdirTemp): a fleet
	// runner's job cannot write /tmp (Glenn, 2026-12-03: "jobs write only their own work dir"), its TMPDIR is its own.
	cmd.Env = []string{"TMPDIR=" + os.TempDir()}
	cmd.Stdin = bytes.NewReader(body)
	var out, errb bytes.Buffer
	cmd.Stdout, cmd.Stderr = &out, &errb
	err = cmd.Run()
	code := 0
	var exit *exec.ExitError
	if errors.As(err, &exit) {
		code = exit.ExitCode()
	} else if err != nil {
		h.t.Fatal(err)
	}
	var answer map[string]any
	if out.Len() > 0 {
		if err := json.Unmarshal(out.Bytes(), &answer); err != nil {
			h.t.Fatalf("answer %q: %v", out.String(), err)
		}
	}
	return code, answer, errb.String()
}

func finished(t *testing.T, code int, answer map[string]any, message string, exit float64) {
	t.Helper()
	if code != 0 || answer["state"] != "finished" || answer["exit"] != exit {
		t.Fatalf("helper exit %d, answer %v, message %q; want finished with exit %v", code, answer, message, exit)
	}
}

// slots=1 on a host of eight takes one slot and runs (it was refused, the host's capacity being asked for); slots
// above the capacity is refused with the capacity named; no slot is exit 75 with a plain line, never the command's
// exit; and the command's own exit, 1 among them, comes back untouched.
func TestRunTakesTheSlotsAsked(t *testing.T) {
	h := newHost(t, "8")
	code, answer, message := h.call("1", map[string]any{"action": "run", "slots": 1, "argv": []string{"/bin/sh", "-c", "exit 3"}})
	finished(t, code, answer, message, 3)
	code, answer, message = h.call("1", map[string]any{"action": "run", "argv": []string{"/bin/sh", "-c", "exit 1"}})
	finished(t, code, answer, message, 1)
	code, _, message = h.call("1", map[string]any{"action": "run", "slots": 9, "argv": []string{"/bin/true"}})
	if code != 1 || !strings.Contains(message, "capacity, 8") {
		t.Fatalf("slots 9 of 8: exit %d, %q", code, message)
	}

	// Session 2 holds six: two are free.
	code, answer, message = h.call("2", map[string]any{"action": "acquire", "slots": 6})
	if code != 0 || answer["state"] != "held" || answer["available"] != 2.0 {
		t.Fatalf("acquire 6: exit %d, %v, %q", code, answer, message)
	}
	code, answer, message = h.call("1", map[string]any{"action": "run", "slots": 3, "waitSeconds": 0, "argv": []string{"/bin/true"}})
	if code != noSlotExit || answer != nil || !strings.Contains(message, "no slot") || !strings.Contains(message, "2 were free") {
		t.Fatalf("3 asked, 2 free: exit %d, %v, %q", code, answer, message)
	}
	code, answer, message = h.call("1", map[string]any{"action": "run", "slots": 2, "argv": []string{"/bin/sh", "-c", "exit 0"}})
	finished(t, code, answer, message, 0)
	code, answer, message = h.call("1", map[string]any{"action": "run", "exclusive": true, "waitSeconds": 0, "argv": []string{"/bin/true"}})
	if code != noSlotExit || !strings.Contains(message, "asked for 8") {
		t.Fatalf("exclusive with six held: exit %d, %v, %q", code, answer, message)
	}
}

// What tests/driver/reserve_run_package.py checked (never registered as a test; carried here), with the grant gone: a
// run needs no tool-grants line, a file outside the project is not readable from a job, and a job past its seconds is
// ended.
func TestRunGrantWallAndDeadline(t *testing.T) {
	h := newHost(t, "1")
	outside := filepath.Join(filepath.Dir(h.project), "outside")
	if err := os.WriteFile(outside, []byte("private fixture"), 0600); err != nil {
		t.Fatal(err)
	}
	code, answer, message := h.call("1", map[string]any{"action": "sandbox", "argv": []string{"/bin/cat", outside}})
	if code != 0 || answer["exit"] == 0.0 || strings.Contains(answer["output"].(string), "private fixture") {
		t.Fatalf("read outside the project: exit %d, %v, %q", code, answer, message)
	}
	code, _, message = h.call("1", map[string]any{"action": "sandbox", "seconds": 1, "argv": []string{"/bin/sleep", "10"}})
	if code != 1 || !strings.Contains(message, "timed out") {
		t.Fatalf("past its seconds: exit %d, %q", code, message)
	}
	code, answer, message = h.call("1", map[string]any{"action": "run", "slots": 1, "argv": []string{"true"}})
	if code != 0 || answer["exit"] != 0.0 {
		t.Fatalf("without a grant: exit %d, %v, %q", code, answer, message)
	}
	code, answer, message = h.call("1", map[string]any{"action": "sandbox", "argv": []string{"/bin/sh", "-c", "echo '{}' > .mcp.json"}})
	if runtime.GOOS == "darwin" {
		if code != 0 || answer["exit"] == 0.0 {
			t.Fatalf("writing .mcp.json on darwin: exit %d, %v, %q", code, answer, message)
		}
	} else if code != 1 || !strings.Contains(message, "protected path .mcp.json") {
		t.Fatalf("writing .mcp.json: exit %d, %q", code, message)
	}
	if _, err := os.Stat(filepath.Join(h.project, ".mcp.json")); !os.IsNotExist(err) {
		t.Fatalf(".mcp.json was kept")
	}
}
