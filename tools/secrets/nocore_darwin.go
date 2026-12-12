//go:build darwin

package main

import "golang.org/x/sys/unix"

// noCore keeps the values this process decrypts out of a core file (RLIMIT_CORE 0, soft and hard, so no child raises
// it again) and refuses a debugger's attach (PT_DENY_ATTACH), as nexus-server keeps its own (src/no_core.h). A refusal
// is not fatal: the process goes on as before.
func noCore() {
	_ = unix.Setrlimit(unix.RLIMIT_CORE, &unix.Rlimit{}) // ignored: see above
	_ = unix.PtraceDenyAttach()                          // ignored: see above
}
