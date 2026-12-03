package main

// The probe reaches only its own temporary directory (os.MkdirTemp) and /bin/sh: no guarded folder of the home
// directory, no other user's files, nothing a privacy prompt guards (owner, 2026-11-30, after an AI's walk of the
// disk put up macOS's "access your Apple Music" prompt). Read from the probe's source, so a path added later fails.

import (
	"os"
	"regexp"
	"strings"
	"testing"
)

func TestProbeTouchesOnlyItsTemporaryDirectory(t *testing.T) {
	for _, file := range []string{"probe.go", "probeclient_linux.go", "probeclient_other.go"} {
		src, err := os.ReadFile(file)
		if err != nil {
			t.Fatal(err)
		}
		text := string(src)
		for _, lit := range regexp.MustCompile(`"(/[^"]*|~[^"]*)"`).FindAllStringSubmatch(text, -1) {
			if lit[1] != "/bin/sh" && lit[1] != "/" {
				t.Errorf("%s names %s: the probe reaches only its temporary directory and /bin/sh", file, lit[1])
			}
		}
		for _, word := range []string{"UserHomeDir", `"HOME"`, "Music", "Pictures", "Documents", "Library", "/Volumes", "/Users"} {
			if strings.Contains(text, word) {
				t.Errorf("%s names %s", file, word)
			}
		}
	}
	src, _ := os.ReadFile("probe.go")
	if !strings.Contains(string(src), `os.MkdirTemp("", "nova-sandbox-probe-")`) {
		t.Error("the probe's root is no longer its own temporary directory")
	}
}
