package main

import "os"

// main is the plain program's (`go build`, the tests' stand-in for nexus); in nexus's c-archive it is never called,
// and nexus_go_main (export.go) is the entry.
func main() {
	os.Exit(run(os.Args))
}
