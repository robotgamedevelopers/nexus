package main

import (
	"encoding/json"
	"strings"
	"testing"
)

func ask(t *testing.T, r request) string {
	t.Helper()
	raw, _ := json.Marshal(r)
	out, err := call(raw)
	if err != nil {
		t.Fatalf("%+v: %v", r, err)
	}
	return out
}

// The default answers fit an AI's context (answerCap); "full" is the way to everything.
func TestDefaultAnswersAreSmallAndFullGivesAll(t *testing.T) {
	summary := ask(t, request{Action: "catalog"})
	all := ask(t, request{Action: "catalog", Full: true})
	if len(summary) > 4096 || len(all) < answerCap*3/2 {
		t.Errorf("catalog is %d bytes by default and %d with full", len(summary), len(all))
	}
	for _, want := range []string{"reserve:", "secrets:", `"full":true`} {
		if !strings.Contains(summary, want) {
			t.Errorf("the catalog summary lacks %q:\n%s", want, summary)
		}
	}
	if rows := ask(t, request{Action: "catalog", Tool: "reserve"}); !strings.Contains(rows, "reserve.set") || len(rows) > answerCap {
		t.Errorf("a family's rows are the rows themselves, and small: %d bytes", len(rows))
	}

	cut := ask(t, request{Action: "show", Tool: "fleet", Name: "README"})
	whole := ask(t, request{Action: "show", Tool: "fleet", Name: "README", Full: true})
	if len(whole) <= answerCap || len(cut) > answerCap+256 || !strings.Contains(cut, `"full": true`) || !strings.HasPrefix(whole, cut[:answerCap/2]) {
		t.Errorf("README is %d bytes whole and %d by default", len(whole), len(cut))
	}
	if small := ask(t, request{Action: "show", Tool: "fleet", Name: "health"}); strings.Contains(small, "full") && len(small) <= answerCap {
		t.Errorf("a file that fits is given as it is")
	}
}
