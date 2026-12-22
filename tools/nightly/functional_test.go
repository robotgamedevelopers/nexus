//go:build functional

package main

import (
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

// Exercise the durable claim across a crash between POST and acknowledging
// its reply. The fresh process must cancel by title at cutoff, with no POST.
func TestDurableClaim(t *testing.T) {
	dir := t.TempDir()
	f, s, c := setup("test")
	var st state
	s.Save = func(current state) error {
		if len(current.Active) > 0 && current.Active[0].ID > 0 {
			return os.ErrClosed
		}
		return save(dir, current)
	}
	if s.tick(context.Background(), c, &st) == nil {
		t.Fatal("missed simulated crash")
	}
	path := filepath.Join(dir, "state.json")
	info, err := os.Stat(path)
	if err != nil || info.Mode().Perm() != 0600 {
		t.Fatal(info, err)
	}
	var fresh state
	if err = read(path, &fresh); err != nil {
		t.Fatal(err)
	}
	if len(fresh.Active) != 1 || fresh.Active[0].ID != 0 {
		t.Fatal(fresh.Active)
	}
	s.Save = func(current state) error { return save(dir, current) }
	f.now = at(7, 0)
	for i := 0; i < 2; i++ {
		if err = s.tick(context.Background(), c, &fresh); err != nil {
			t.Fatal(err)
		}
		f.now = f.now.Add(5 * time.Second)
	}
	var settled state
	if err = read(path, &settled); err != nil {
		t.Fatal(err)
	}
	if len(settled.Active) != 0 || len(f.sent) != 1 || len(f.cancelled) == 0 || settled.Queue[0].Result != "cancelled" {
		t.Fatal(settled, f.sent, f.cancelled)
	}
}

func TestLocalPlanAndCheck(t *testing.T) {
	dir := t.TempDir()
	if err := os.Chmod(dir, 0700); err != nil {
		t.Fatal(err)
	}
	_, _, c := setup("test")
	w := pinnedFixture(workflowFixture)
	c.Projects[0].Workflows = []Workflow{w}
	cfg, _ := json.Marshal(c)
	if err := os.WriteFile(filepath.Join(dir, "config.json"), cfg, 0600); err != nil {
		t.Fatal(err)
	}
	if strings.ContainsRune(string(fixtureContents(workflowFixture)), 39) {
		t.Fatal("invalid fixture")
	}
	// Only the fake CLI is on PATH. It rejects every write request.
	fakeCLI := "#!/bin/sh\n" + `case "$*" in
 *"--method GET"*"/contents/"*) echo '` + string(fixtureContents(workflowFixture)) + `';;
 *"--method GET"*"/commits?"*) echo '[]';;
 *"--method GET"*"/runs?"*) echo '{"workflow_runs":[],"total_count":0}';;
 *) exit 1;;
 esac
`
	if err := os.WriteFile(filepath.Join(dir, "gh"), []byte(fakeCLI), 0700); err != nil {
		t.Fatal(err)
	}
	t.Setenv("PATH", dir)
	for _, action := range []string{"check", "plan", "status"} {
		if err := run(dir, action); err != nil {
			t.Fatal(action, err)
		}
	}
	if _, err := os.Stat(filepath.Join(dir, "state.json")); !os.IsNotExist(err) {
		t.Fatal("preview wrote state")
	}
}
