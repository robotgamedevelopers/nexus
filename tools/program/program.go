// Package program is what a Go helper needs to know about the one program it runs inside (docs/builds.md "One
// program"). Every Go helper (nexus-reserve, nexus-sandbox and the rest) is a verb of nexus, linked into it as one Go
// c-archive (tools/nexusgo): the helper's own process is nexus, started under a link named for the helper
// (bin/nexus-reserve -> nexus) or as `nexus <verb>`. So a helper never finds a sibling by its file in bin/, and never
// runs itself again by os.Executable() alone: it runs `<the program> <verb> ...` (Command), and finds the build's bin/
// by the rule the server uses (BinDir, server/home.h helperDirOf).
package program

import (
	"context"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
)

// The one program inside its macOS application, below the folder that holds it (server/home.h kAppProgramTail).
const appProgramTail = "/Nexus.app/Contents/MacOS/Nexus"

// Self is this program's resolved absolute path: nexus (Linux's bin/nexus, the build tree's nexus, or
// Nexus.app/Contents/MacOS/Nexus), or in a Go test the test program tools/nexusgo builds.
func Self() (string, error) {
	self, err := os.Executable()
	if err != nil {
		return "", err
	}
	return filepath.EvalSymlinks(self)
}

// BinDirOf is server/home.h helperDirOf in Go: the build's bin/ for the program at the resolved absolute path self:
// bin/ beside Nexus.app when self is the application's executable (matched in any case, as macOS's disk matches it),
// otherwise the folder self is in. Empty when self is not an absolute path to a file.
func BinDirOf(self string) string {
	slash := strings.LastIndexByte(self, '/')
	if self == "" || self[0] != '/' || slash < 0 || slash+1 == len(self) {
		return ""
	}
	if len(self) > len(appProgramTail) && strings.EqualFold(self[len(self)-len(appProgramTail):], appProgramTail) {
		return self[:len(self)-len(appProgramTail)] + "/bin"
	}
	return self[:slash]
}

// BinDir is the build's bin/ for this program (BinDirOf(Self())): where the links to it under the helpers' names, the
// helpers that are not Go (nexus-sops, nexus-claude-auth, the sandbox folder) and their LICENSE files are.
func BinDir() (string, error) {
	self, err := Self()
	if err != nil {
		return "", err
	}
	return BinDirOf(self), nil
}

// Command is `<this program> <verb> args...`: a helper run as a child, this helper included (a watchdog, a supervisor).
// The verb is the helper's word (reserve, sandbox, ...: tools/nexusgo verbs), which the program dispatches on whatever
// its own name.
func Command(verb string, args ...string) (*exec.Cmd, error) {
	self, err := Self()
	if err != nil {
		return nil, err
	}
	return exec.Command(self, append([]string{verb}, args...)...), nil
}

// CommandContext is Command with a context, as exec.CommandContext.
func CommandContext(ctx context.Context, verb string, args ...string) (*exec.Cmd, error) {
	self, err := Self()
	if err != nil {
		return nil, err
	}
	return exec.CommandContext(ctx, self, append([]string{verb}, args...)...), nil
}
