package main

import (
	"os"
	"strconv"
)

// fdPath is where an open descriptor is, as the kernel has it (/proc/self/fd): a link swapped in after the open
// cannot move it.
func fdPath(fd int) (string, error) {
	return os.Readlink("/proc/self/fd/" + strconv.Itoa(fd))
}
