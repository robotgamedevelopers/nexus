package capabilities

import (
	"path/filepath"
	"strings"
	"testing"
)

// A refusal names the capability, who grants it, the exact line and its file, and how to ask: never a dead end.
func TestRefusalNamesTheWayOut(t *testing.T) {
	dir := t.TempDir()
	got := Refusal(dir, "stella", "reserve.set").Error()
	for _, want := range []string{"reserve.set", "stella", `"stella reserve.set"`, filepath.Join(dir, "tool-grants"),
		"the AI marked admin", "nexus_bus_send", "the person"} {
		if !strings.Contains(got, want) {
			t.Errorf("refusal %q lacks %q", got, want)
		}
	}
	if strings.Contains(got, "\n") {
		t.Errorf("refusal is not one line: %q", got)
	}
	if got := Refusal(dir, "", "fleet.run").Error(); !strings.Contains(got, `"<your AI name> fleet.run"`) {
		t.Errorf("a refusal with no principal names no line to add: %q", got)
	}
}
