// Package programtest builds the one program's Go half for a helper's functional tests: tools/nexusgo as a plain
// program (the dispatch nexus's nexus_go_main runs), linked under the helper's name, as bin/ holds it. Only tests
// import it; it is never in nexus.
package programtest

import (
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"testing"
)

// Helper builds tools/nexusgo into dir as nexus-go and returns dir/nexus-<verb>, a link to it: the helper as the server
// and the drivers run it. A build that fails fails the test.
func Helper(t testing.TB, dir, verb string) string {
	t.Helper()
	link, err := Build(dir, verb)
	if err != nil {
		t.Fatal(err)
	}
	return link
}

// Build is Helper for a caller with no test at hand (a build shared by a package's tests).
func Build(dir, verb string) (string, error) {
	_, here, _, ok := runtime.Caller(0)
	if !ok {
		return "", errors.New("programtest: no source path for tools/nexusgo")
	}
	program := filepath.Join(dir, "nexus-go")
	build := exec.Command("go", "build", "-o", program, ".")
	build.Dir = filepath.Join(filepath.Dir(here), "..", "..", "nexusgo")
	build.Env = append(os.Environ(), "CGO_ENABLED=0")
	if out, err := build.CombinedOutput(); err != nil {
		return "", fmt.Errorf("programtest: building tools/nexusgo: %v\n%s", err, out)
	}
	link := filepath.Join(dir, "nexus-"+verb)
	if err := os.Symlink("nexus-go", link); err != nil {
		return "", err
	}
	return link, nil
}
