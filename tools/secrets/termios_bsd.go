//go:build darwin || freebsd || openbsd || netbsd

package secrets

import "golang.org/x/sys/unix"

const getTermios, setTermios = unix.TIOCGETA, unix.TIOCSETA
