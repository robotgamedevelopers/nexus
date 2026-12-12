//go:build functional && !linux

package main

import "syscall"

// testProcAttr: no parent-death signal off Linux.
func testProcAttr() *syscall.SysProcAttr { return nil }
