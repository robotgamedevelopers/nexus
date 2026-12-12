//go:build linux

package main

import "golang.org/x/sys/unix"

// noCore keeps the values this process decrypts out of a core file and out of every other process of the same user,
// as nexus-server and the window keep theirs (src/no_core.h): RLIMIT_CORE 0, soft and hard, so no child raises it again,
// and not dumpable (PR_SET_DUMPABLE 0), which also refuses ptrace and /proc/<pid>/mem to the login's other processes.
// A refusal is not fatal: the process goes on as before.
func noCore() {
	_ = unix.Setrlimit(unix.RLIMIT_CORE, &unix.Rlimit{}) // ignored: see above
	_ = unix.Prctl(unix.PR_SET_DUMPABLE, 0, 0, 0, 0)     // ignored: see above
}
