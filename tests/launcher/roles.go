package main

// The signals the driver was started with ignored, read before the Go runtime puts in its own handlers: a C
// constructor runs first (cgo), and the runtime would hide an inherited SIG_IGN from signal.Ignored.

/*
#include <signal.h>
#include <string.h>

static int ignored_at_start[NSIG];

__attribute__((constructor)) static void record_ignored(void) {
	for (int s = 1; s < NSIG; s++) {
		struct sigaction a;
		memset(&a, 0, sizeof a);
		if (sigaction(s, 0, &a) == 0 && a.sa_handler == SIG_IGN) {
			ignored_at_start[s] = 1;
		}
	}
}

static int was_ignored(int s) { return s > 0 && s < NSIG && ignored_at_start[s]; }
*/
import "C"

import (
	"encoding/json"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"syscall"
)

// The driver a case's launcher starts: it writes what it was started with to <root>/driver.json and exits 0.
func probe() int {
	root := filepath.Dir(filepath.Dir(os.Args[0]))
	// The descriptors open as it starts, before this program opens any of its own.
	var descriptors []int
	for fd := 0; fd < 256; fd++ {
		if _, _, errno := syscall.Syscall(syscall.SYS_FCNTL, uintptr(fd), syscall.F_GETFD, 0); errno == 0 {
			descriptors = append(descriptors, fd)
		}
	}
	report := Probe{Argv: os.Args, Env: map[string]string{}, Descriptors: descriptors, Ignored: []string{}}
	for _, kv := range os.Environ() {
		k, v, _ := strings.Cut(kv, "=")
		report.Env[k] = v
	}
	mask := syscall.Umask(0)
	syscall.Umask(mask)
	report.Umask = fmt.Sprintf("%04o", mask)
	report.Directory, _ = os.Getwd()
	signals := map[string]syscall.Signal{"SIGPIPE": syscall.SIGPIPE, "SIGXFSZ": syscall.SIGXFSZ, "SIGINT": syscall.SIGINT,
		"SIGQUIT": syscall.SIGQUIT, "SIGTERM": syscall.SIGTERM, "SIGHUP": syscall.SIGHUP, "SIGCHLD": syscall.SIGCHLD,
		"SIGTSTP": syscall.SIGTSTP, "SIGTTIN": syscall.SIGTTIN, "SIGTTOU": syscall.SIGTTOU, "SIGUSR1": syscall.SIGUSR1}
	for name, s := range signals {
		if C.was_ignored(C.int(s)) != 0 {
			report.Ignored = append(report.Ignored, name)
		}
	}
	sort.Strings(report.Ignored)
	// The startup descriptor: the number after the launcher's flag, the last two words.
	if n := len(os.Args); n >= 3 && (os.Args[n-2] == "--startup-context-fd" || os.Args[n-2] == "--primary-context-fd") {
		text := "(unreadable)"
		if fd, err := strconv.Atoi(os.Args[n-1]); err == nil {
			if data, err := io.ReadAll(os.NewFile(uintptr(fd), "context")); err == nil {
				text = string(data)
			}
		}
		report.Context = &text
	}
	data, _ := json.MarshalIndent(report, "", " ")
	if err := os.WriteFile(filepath.Join(root, "driver.json"), data, 0o644); err != nil {
		fmt.Fprintln(os.Stderr, "probe:", err)
		return 3
	}
	return 0
}

// The AI registry (nova-config): it notes how it was called in <root>/registry/calls and prints
// <root>/registry/answer, exiting with <root>/registry/status when there is one.
func registry() int {
	root := filepath.Dir(filepath.Dir(os.Args[0]))
	call, _ := json.Marshal(os.Args[1:])
	f, err := os.OpenFile(filepath.Join(root, "registry/calls"), os.O_CREATE|os.O_APPEND|os.O_WRONLY, 0o644)
	if err == nil {
		_, _ = f.Write(append(call, '\n'))
		_ = f.Close()
	}
	answer, _ := os.ReadFile(filepath.Join(root, "registry/answer"))
	_, _ = os.Stdout.Write(answer)
	if data, err := os.ReadFile(filepath.Join(root, "registry/status")); err == nil {
		status, _ := strconv.Atoi(strings.TrimSpace(string(data)))
		return status
	}
	return 0
}
