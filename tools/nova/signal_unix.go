//go:build unix

package main

import (
	"os/exec"
	"syscall"
)

// A command killed by a signal exits 128+N, as a shell and nova-sandbox report it.
func signalOf(exit *exec.ExitError) int {
	if status, ok := exit.Sys().(syscall.WaitStatus); ok && status.Signaled() {
		return int(status.Signal())
	}
	return 0
}
