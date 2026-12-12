//go:build !linux && !darwin && !windows

package main

import "golang.org/x/sys/unix"

// noCore keeps the values this process decrypts out of a core file: RLIMIT_CORE 0, soft and hard.
func noCore() {
	_ = unix.Setrlimit(unix.RLIMIT_CORE, &unix.Rlimit{}) // ignored: the process goes on as before
}
