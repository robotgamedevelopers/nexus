//go:build linux || darwin || freebsd || netbsd || openbsd || dragonfly

package reserve

import (
	"os"
	"strconv"
	"syscall"
	"time"

	"nexus.local/program"
)

// watchdog starts nova-reserve again as "--watch <ppid> <pgid>" (the program's
// verb reserve, tools/program), in a group of its own, to kill the command's
// group when this process dies without a word (SIGKILL). The returned func ends
// it once the command has been waited for.
func watchdog(pgid int) (func(), error) {
	w, err := program.Command("reserve", "--watch", strconv.Itoa(os.Getpid()), strconv.Itoa(pgid))
	if err != nil {
		return nil, err
	}
	w.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
	if err := w.Start(); err != nil {
		return nil, err
	}
	return func() {
		// ignored: a watchdog that has already ended needs no kill
		_ = w.Process.Kill()
		// ignored: only reaping; its status says nothing
		_ = w.Wait()
	}, nil
}

// A watchdog is this helper re-run with --watch; no verb starts with a dash. Main
// calls it first: the helper is one verb of nexus, so nothing reads os.Args at
// package init, which runs in every nexus process.
func watchMain() {
	if len(os.Args) != 4 || os.Args[1] != "--watch" {
		return
	}
	ppid, e1 := strconv.Atoi(os.Args[2])
	pgid, e2 := strconv.Atoi(os.Args[3])
	if e1 != nil || e2 != nil || pgid <= 1 {
		os.Stderr.WriteString("nova-reserve: --watch is internal: <ppid> <pgid>\n")
		os.Exit(2)
	}
	g := guard{
		parentGone: func() bool { return os.Getppid() != ppid || !running(ppid) },
		groupGone:  func() bool { return syscall.Kill(-pgid, 0) == syscall.ESRCH },
		// ignored: a group that has already ended needs no kill
		killGroup: func() { _ = syscall.Kill(-pgid, syscall.SIGKILL) },
		sleep:     time.Sleep,
	}
	g.watch()
	os.Exit(0)
}
