//go:build functional

package main

import (
	"net"
	"os"
	"strconv"
	"syscall"
	"testing"

	"github.com/stretchr/testify/assert"
)

const msgFastopenFlag = 0x20000000

// dialHow: tcp is a plain connect; tfo a TCP Fast Open send (sendto with MSG_FASTOPEN, a connect inside the send that
// Landlock's connect rule does not see); mptcp a connect on an MPTCP socket. addr is 127.0.0.1:<port>.
func dialHow(how, addr string) error {
	if how == "tcp" {
		return dialTCP(addr)
	}
	_, p, err := net.SplitHostPort(addr)
	if err != nil {
		return err
	}
	port, err := strconv.Atoi(p)
	if err != nil {
		return err
	}
	sa := &syscall.SockaddrInet4{Port: port, Addr: [4]byte{127, 0, 0, 1}}
	proto := 0
	if how == "mptcp" {
		proto = ipprotoMPTCP
	} else if how != "tfo" {
		return os.ErrInvalid
	}
	fd, err := syscall.Socket(syscall.AF_INET, syscall.SOCK_STREAM, proto)
	if err != nil {
		return err
	}
	defer syscall.Close(fd)
	if how == "tfo" {
		return syscall.Sendto(fd, []byte("x"), msgFastopenFlag, sa)
	}
	return syscall.Connect(fd, sa)
}

// TestFunctionalNoSSHClosesTheWaysAroundLandlock: Landlock's connect rule does not see a TCP Fast Open send or an
// MPTCP socket, so under --no-ssh the seccomp filter refuses both (denied), where without the flag each is the
// network's answer (or the kernel's lack of MPTCP), never a denial.
func TestFunctionalNoSSHClosesTheWaysAroundLandlock(t *testing.T) {
	t.Parallel()
	job, _ := scratch(t)
	for _, how := range []string{"tfo", "mptcp"} {
		assert.NotEqual(t, "denied", walledConnect(t, job, nil, how, "127.0.0.1:22"), how+" without --no-ssh")
		assert.Equal(t, "denied", walledConnect(t, job, []string{"--no-ssh"}, how, "127.0.0.1:22"), how+" under --no-ssh")
	}
}
