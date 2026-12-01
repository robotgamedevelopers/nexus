package main

// #include <stdlib.h>
import "C"

import "unsafe"

// nexus_go_main runs the Go helper that argv names (helpers.go run) and returns its status: nexus's main calls it for
// a helper's name or verb (src/nexus_main.cpp, src/program_modes.h), with the program's own argc and argv.
//
//export nexus_go_main
func nexus_go_main(argc C.int, argv **C.char) C.int {
	n := int(argc)
	args := make([]string, n)
	if n > 0 {
		for i, p := range unsafe.Slice(argv, n) {
			args[i] = C.GoString(p)
		}
	}
	return C.int(run(args))
}
