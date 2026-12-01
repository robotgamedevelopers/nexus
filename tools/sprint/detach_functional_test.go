//go:build functional

// The detached run, for real: this test binary is the runner too (TestMain answers run-detached, as nexus-sprint's
// main does), a fake nova-sprint is a shell script that prints whether the store's passwords reached it and runs for
// a few seconds, and the call's wait is cut to one second so the run outlives it. Real processes and real time: a
// functional test, never a unit test.
//
//	go test -tags functional -count=1 -run FunctionalDetached ./...
package main

import (
	"context"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"testing"
	"time"
)

func TestMain(m *testing.M) {
	if len(os.Args) > 1 && os.Args[1] == "run-detached" {
		os.Exit(runnerMain(os.Args[2:]))
	}
	os.Exit(m.Run())
}

func TestFunctionalDetachedUpOutlivesTheCall(t *testing.T) {
	dir := t.TempDir()
	sprint := filepath.Join(dir, "nova-sprint")
	script := "#!/bin/sh\necho \"start $* pg=${NOVA_SPRINT_PG_PASSWORD-unset} admin=${NOVA_PG_ADMIN_PASSWORD-unset} as=$NOVA_SPRINT_AS\"\nsleep 3\necho UP 10/10\nexit 0\n"
	if err := os.WriteFile(sprint, []byte(script), 0o755); err != nil {
		t.Fatal(err)
	}
	l := launcher{Sprint: sprint, Dir: dir, Env: []string{"PATH=/usr/bin:/bin", "NOVA_SPRINT_PG_PASSWORD=x", "NOVA_PG_ADMIN_PASSWORD=y"}}
	c := caller{Name: "emma", Hooks: filepath.Join(dir, kHooksDir), Runs: filepath.Join(dir, kRunsDir)}
	attachWait = time.Second
	defer func() { attachWait = kAttach }()
	up := func() result {
		t.Helper()
		r, err := call(context.Background(), c, strings.NewReader(`{"action":"up"}`), l, execRun)
		if err != nil {
			t.Fatal(err)
		}
		return r
	}
	first := up()
	out := string(first.Output)
	if first.Code != 0 || !strings.Contains(out, "is still running after 1s") || !strings.Contains(out, "start up --as emma pg=unset admin=unset as=emma") {
		t.Fatalf("first: %+v\n%s", first, out)
	}
	pidText, err := os.ReadFile(filepath.Join(c.Runs, "emma.up.pid"))
	if err != nil {
		t.Fatal(err)
	}
	var pid int
	if _, err := fmt.Sscan(string(pidText), &pid); err != nil {
		t.Fatal(err)
	}
	// The runner is in a session of its own: ending the call's process group never reaches it.
	if sid, err := syscall.Getpgid(pid); err != nil || sid == syscall.Getpgrp() {
		t.Fatalf("runner %d in group %d (ours %d): %v", pid, sid, syscall.Getpgrp(), err)
	}
	if again := up(); !strings.Contains(string(again.Output), "is still running") {
		t.Fatalf("again:\n%s", again.Output)
	}
	deadline := time.Now().Add(30 * time.Second)
	for {
		if _, err := os.Stat(filepath.Join(c.Runs, "emma.up.exit")); err == nil {
			break
		}
		if time.Now().After(deadline) {
			t.Fatal("the run never ended")
		}
		time.Sleep(200 * time.Millisecond)
	}
	ended := up()
	if ended.Code != 0 || !strings.Contains(string(ended.Output), "has ended") || !strings.Contains(string(ended.Output), "UP 10/10") {
		t.Fatalf("ended: %+v\n%s", ended, ended.Output)
	}
	if got := recordedRole(c.Hooks, "emma"); got != "coordinator" {
		t.Fatalf("record %q", got)
	}
}
