//go:build linux

package main

import (
	"os"
	"path/filepath"
	"syscall"
	"testing"
)

// A caller's directory that a link replaced after the wall was built is not granted: the descriptor the rule would be
// added by names another place.
func TestARuleIsAddedOnlyForThePathThatWasChecked(t *testing.T) {
	root, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	dir, other := filepath.Join(root, "dir"), filepath.Join(root, "other")
	for _, d := range []string{dir, other} {
		if err := os.Mkdir(d, 0o700); err != nil {
			t.Fatal(err)
		}
	}
	open := func(p string) int {
		fd, err := syscall.Open(p, 0x200000|syscall.O_CLOEXEC, 0) // O_PATH, as addPath opens
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { syscall.Close(fd) })
		return fd
	}
	if err := stillAt(open(dir), dir); err != nil {
		t.Errorf("the checked directory itself: %v", err)
	}
	if err := os.Remove(dir); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink(other, dir); err != nil {
		t.Fatal(err)
	}
	if err := stillAt(open(dir), dir); err == nil {
		t.Errorf("a link put in its place was taken for it")
	}
}

// A caller's directory is opened with no link followed in any component: a link put in its place, or above it, is
// refused by the kernel (ELOOP) when it has openat2, and by stillAt when it has not.
func TestACallersRuleFollowsNoLink(t *testing.T) {
	root, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	dir, other := filepath.Join(root, "dir"), filepath.Join(root, "other")
	if err := os.MkdirAll(filepath.Join(other, "sub"), 0o700); err != nil {
		t.Fatal(err)
	}
	if err := os.Mkdir(dir, 0o700); err != nil {
		t.Fatal(err)
	}
	fd, err := openRule(rule{path: dir, must: true})
	if err != nil {
		t.Fatalf("the checked directory itself: %v", err)
	}
	syscall.Close(fd)
	if err := os.Remove(dir); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink(other, dir); err != nil {
		t.Fatal(err)
	}
	for _, p := range []string{dir, filepath.Join(dir, "sub")} {
		fd, err := openRule(rule{path: p, must: true})
		if err == nil {
			err = stillAt(fd, p)
			syscall.Close(fd)
		}
		if err == nil {
			t.Errorf("%s: a link in its path was followed", p)
		}
	}
}
