package main

import (
	"os"
	"path/filepath"
)

// --installed: the native launcher started as a server's drivers file starts it (docs/launcher.md, "The drivers
// file"), <dir>/current/bin/nexus-server launch, where current is a link to the build placed under builds/ and the
// program in it is named nexus-server (here a link to the one given). Returns that path.
func install(base, program string) (string, error) {
	dir := filepath.Join(base, "installed")
	bin := filepath.Join(dir, "builds", "corpus", "bin")
	if err := os.MkdirAll(bin, 0o700); err != nil {
		return "", err
	}
	if err := os.Symlink(program, filepath.Join(bin, "nexus-server")); err != nil {
		return "", err
	}
	if err := os.Symlink(filepath.Join("builds", "corpus"), filepath.Join(dir, "current")); err != nil {
		return "", err
	}
	return filepath.Join(dir, "current", "bin", "nexus-server"), nil
}
