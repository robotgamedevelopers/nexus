package main

import (
	"runtime"
	"unsafe"

	"golang.org/x/sys/unix"
)

// fdPath is where an open descriptor is, as the kernel has it (F_GETPATH): a link swapped in after the open cannot
// move it.
func fdPath(fd int) (string, error) {
	buf := make([]byte, unix.PathMax) // on the heap, which does not move while the kernel writes it
	_, err := unix.FcntlInt(uintptr(fd), unix.F_GETPATH, int(uintptr(unsafe.Pointer(&buf[0]))))
	runtime.KeepAlive(buf)
	if err != nil {
		return "", err
	}
	return unix.ByteSliceToString(buf), nil
}
