package main

import (
	"go/parser"
	"go/token"
	"sort"
	"strings"
	"testing"
)

// reads is what scanFile finds in src, a file of package path: each literal name, and "@" + place for a computed one.
func reads(t *testing.T, path, src string) []string {
	t.Helper()
	f, err := parser.ParseFile(token.NewFileSet(), "f.go", src, parser.SkipObjectResolution)
	if err != nil {
		t.Fatal(err)
	}
	var got []string
	for _, r := range scanFile(path, "f.go", f, map[string]string{"knob": "KNOB_CONST"}) {
		if r.name == "" {
			got = append(got, "@"+r.where)
		} else {
			got = append(got, r.name)
		}
	}
	sort.Strings(got)
	return got
}

func expect(t *testing.T, got []string, want ...string) {
	t.Helper()
	sort.Strings(want)
	if strings.Join(got, ",") != strings.Join(want, ",") {
		t.Errorf("reads %v, want %v", got, want)
	}
}

// Every way the Go code the shim links reads the environment is a read: the os package's, syscall's and
// golang.org/x/sys's lookups, os.ExpandEnv (which reads the names its argument holds), and a package's own unqualified
// calls of its lookups (os.TempDir's Getenv("TMPDIR") inside package os).
func TestEveryReadIsFound(t *testing.T) {
	expect(t, reads(t, "example.com/p", `package p
import (
	"os"
	"syscall"
	"golang.org/x/sys/unix"
	"golang.org/x/sys/windows"
)
func f(s string) {
	os.Getenv("A_OS")
	os.LookupEnv(knob)
	syscall.Getenv("B_SYSCALL")
	unix.Getenv("C_UNIX")
	windows.Getenv("D_WINDOWS")
	os.ExpandEnv(s)
	syscall.Environ()
}
`), "A_OS", "KNOB_CONST", "B_SYSCALL", "C_UNIX", "D_WINDOWS", "@example.com/p/f.go:f", "@example.com/p/f.go:f")
	expect(t, reads(t, "os", `package os
func TempDir() string {
	return Getenv("TMPDIR")
}
func g() {
	LookupEnv("HOME")
}
`), "HOME", "TMPDIR")
	expect(t, reads(t, "golang.org/x/sys/unix", `package unix
func h() { Getenv("E_INSIDE") }
`), "E_INSIDE")
}

// A call of a function that is no lookup reads nothing, whatever its name.
func TestOtherCallsAreNoReads(t *testing.T) {
	expect(t, reads(t, "example.com/p", `package p
import "os"
func Getenv(string) string { return "" }
func f() {
	Getenv("NOT_A_READ")
	os.Hostname()
}
`))
}
