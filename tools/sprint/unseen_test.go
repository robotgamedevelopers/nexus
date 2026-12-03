package main

import (
	"strings"
	"testing"
)

// nova-sprint's UNSEEN line tells a coordinator to run its bus hook under its harness's wake tool, which an AI in Nexus
// cannot do: the Nexus server keeps its bus hook and shows each NEEDS YOU as a turn (src/server/bus_sprint.h). The count
// is true and stays; the fix is the one an AI in Nexus can act on (Rowan, 2026-12-01: "UNSEEN 84 judgements open" on
// every call).
func TestUnseenNamesTheNexusFix(t *testing.T) {
	in := "UNSEEN 84 judgements open, oldest 3h2m1s: " + kUnseenUpstreamFix + "\n{\n  \"id\": \"c1\"\n}\nnext: nova-sprint next --as rowan\n"
	out := string(inNexus([]byte(in)))
	if strings.Contains(out, "harness's wake tool") {
		t.Fatalf("the harness's wake fix is still there:\n%s", out)
	}
	for _, s := range []string{"UNSEEN 84 judgements open, oldest 3h2m1s: ", "nexus_sprint next", "nexus_sprint judge", "NEEDS YOU",
		"{\n  \"id\": \"c1\"\n}\nnext: nexus_sprint {\"action\":\"next\"}\n"} {
		if !strings.Contains(out, s) {
			t.Fatalf("lacks %q:\n%s", s, out)
		}
	}
	// Output with no UNSEEN line, and a line that only mentions the words, is left as it is.
	for _, s := range []string{"HELD kim\n", "note: " + kUnseenUpstreamFix + "\n", ""} {
		if got := string(inNexus([]byte(s))); got != s {
			t.Fatalf("%q became %q", s, got)
		}
	}
}

// The line reaches the AI through call and main's output whole: a verb's output is passed through inNexus.
func TestUnseenThroughCall(t *testing.T) {
	line := "UNSEEN 2 judgements open, oldest 1h0m0s: " + kUnseenUpstreamFix + "\n"
	f := &fake{answers: []result{{Output: []byte(line + "HELD kim\n")}}}
	r, err := callWith(t, f, "rowan", `{"action":"hold","args":["kim","--reason","y"]}`)
	if err != nil || r.Code != 0 {
		t.Fatalf("%v %+v", err, r)
	}
	if out := string(r.Output); strings.Contains(out, "harness's wake tool") || !strings.Contains(out, "HELD kim") {
		t.Fatalf("%q", out)
	}
}
