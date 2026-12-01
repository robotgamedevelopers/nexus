//go:build linux

package sandbox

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
