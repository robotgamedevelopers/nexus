//go:build linux

package main

import (
	"fmt"
	"io"
	"os"

	"golang.org/x/sys/unix"
)

// dialSocket is the caller's --dial-fd descriptor, checked to be a unix stream socket: anything else (a file, a TCP
// socket, a listening socket of the caller's) is refused, never carried into the wall.
func dialSocket(fd int) (*os.File, *refusal) {
	if err := unixStream(fd); err != nil {
		r := refuse("bad_dial", "--dial-fd %d %v", fd, err)
		return nil, &r
	}
	return os.NewFile(uintptr(fd), "dial"), nil
}

// unixStream says why descriptor fd is not a connected unix stream socket, or nil.
func unixStream(fd int) error {
	domain, err := unix.GetsockoptInt(fd, unix.SOL_SOCKET, unix.SO_DOMAIN)
	if err != nil {
		return fmt.Errorf("is not an open socket: %v", err)
	}
	typ, err := unix.GetsockoptInt(fd, unix.SOL_SOCKET, unix.SO_TYPE)
	if err != nil {
		return fmt.Errorf("is not an open socket: %v", err)
	}
	if domain != unix.AF_UNIX || typ != unix.SOCK_STREAM {
		return fmt.Errorf("is not a unix stream socket")
	}
	if listening, err := unix.GetsockoptInt(fd, unix.SOL_SOCKET, unix.SO_ACCEPTCONN); err == nil && listening != 0 {
		return fmt.Errorf("is a listening socket; give one end of a socketpair")
	}
	return nil
}

// keepDialFd leaves the command's descriptor 3 open across the exec, once checked: closeInheritedFDs marked it.
func keepDialFd(w *wall) error {
	if w.dialFd == 0 {
		return nil
	}
	if err := unixStream(w.dialFd); err != nil {
		return fmt.Errorf("descriptor %d %v", w.dialFd, err)
	}
	_, err := unix.FcntlInt(uintptr(w.dialFd), unix.F_SETFD, 0)
	return err
}

// dial is the verb: one connection to the caller over descriptor 3.
func dial(stdin io.Reader, stdout, stderr io.Writer) int {
	fail := func(format string, a ...any) int {
		fmt.Fprintf(stderr, "nova-sandbox dial: "+format+"\n", a...)
		return 1
	}
	if err := unixStream(dialChildFd); err != nil {
		return fail("descriptor %d %v: run it inside a wall started with --dial-fd", dialChildFd, err)
	}
	pair, err := unix.Socketpair(unix.AF_UNIX, unix.SOCK_STREAM|unix.SOCK_CLOEXEC, 0)
	if err != nil {
		return fail("socketpair: %v", err)
	}
	// One byte, carrying the caller's end: the caller reads them one at a time, so dials made at once never mix.
	err = unix.Sendmsg(dialChildFd, []byte{0}, unix.UnixRights(pair[1]), nil, 0)
	unix.Close(pair[1])
	if err != nil {
		unix.Close(pair[0])
		return fail("the caller could not be sent its end: %v", err)
	}
	conn := os.NewFile(uintptr(pair[0]), "dial")
	defer conn.Close()
	go func() {
		_, _ = io.Copy(conn, stdin)
		_ = unix.Shutdown(pair[0], unix.SHUT_WR) // the caller sees the end of what was sent
	}()
	// Done when the caller closes its end: nothing more comes back, and what stdin still holds has nowhere to go.
	_, _ = io.Copy(stdout, conn)
	return 0
}
