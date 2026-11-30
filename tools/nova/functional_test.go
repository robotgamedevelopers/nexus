//go:build functional

package main

// Functional: the real runner starts /bin/sh, so it is not a unit test (go test -tags=functional).

import (
	"strings"
	"testing"
)

func TestExecRunnerKeepsExitAndOutput(t *testing.T) {
	for _, c := range []struct {
		script string
		code   int
		out    string
	}{
		{"echo out; echo err >&2; exit 0", 0, "out\nerr\n"},
		{"echo nova-fleet: no such play >&2; exit 2", 2, "nova-fleet: no such play\n"},
		{"exit 125", 125, ""},
		{"kill -9 $$", 137, ""},
	} {
		var out strings.Builder
		code, err := execRunner(t.Context(), "/bin/sh", t.TempDir(), []string{"-c", c.script}, []string{"PATH=/usr/bin:/bin"}, &out)
		if err != nil || code != c.code || out.String() != c.out {
			t.Errorf("%q: exit %d %q %v", c.script, code, out.String(), err)
		}
	}
}
