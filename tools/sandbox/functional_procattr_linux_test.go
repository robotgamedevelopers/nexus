//go:build functional && linux

package main

import "syscall"

// testProcAttr gives each nova-sandbox a test starts SIGKILL when the test dies: a test killed by its -timeout leaves
// no orphan relay behind (one ran 80 minutes on captain, 2026-12-12).
func testProcAttr() *syscall.SysProcAttr { return &syscall.SysProcAttr{Pdeathsig: syscall.SIGKILL} }
