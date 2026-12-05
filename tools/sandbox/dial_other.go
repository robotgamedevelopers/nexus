//go:build !linux

package main

import (
	"fmt"
	"io"
	"os"
)

// --dial-fd is Linux only (buildLinuxOnly refuses it first); these keep the verb's answer honest elsewhere.
func dialSocket(fd int) (*os.File, *refusal) {
	r := refuse("bad_dial", "--dial-fd is Linux only")
	return nil, &r
}

func dial(_ io.Reader, _, stderr io.Writer) int {
	fmt.Fprintln(stderr, "nova-sandbox dial: Linux only; on macOS a unix socket inside a --write is reachable")
	return 1
}
