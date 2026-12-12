package capabilities

import (
	"encoding/json"
	"os"
	"path/filepath"
	"slices"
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
	if got := Refusal(dir, "", "fleet.run.health").Error(); !strings.Contains(got, `"<your AI name> fleet.run.health"`) {
		t.Errorf("a refusal with no principal names no line to add: %q", got)
	}
}

// RefusalCase is one case of tests/policy/refusal_cases.json, the refusals defined once for every site that says one.
type RefusalCase struct {
	Name       string   `json:"name"`
	Site       string   `json:"site"`
	Line       string   `json:"line"`
	How        string   `json:"how"`
	What       string   `json:"what"`
	Dir        string   `json:"dir"`
	Principal  string   `json:"principal"`
	Capability string   `json:"capability"`
	Args       []string `json:"args"`
}

// The shared refusal cases, read from the repository (no clock, no network; only this file).
func refusalCases(t *testing.T) ([]string, []RefusalCase) {
	t.Helper()
	raw, err := os.ReadFile(filepath.Join("..", "..", "tests", "policy", "refusal_cases.json"))
	if err != nil {
		t.Fatal(err)
	}
	var corpus struct {
		Sites []string      `json:"sites"`
		Cases []RefusalCase `json:"cases"`
	}
	if err := json.Unmarshal(raw, &corpus); err != nil {
		t.Fatal(err)
	}
	return corpus.Sites, corpus.Cases
}

// The answerers of the corpus: a site none of them names fails here, as in every other answerer.
var knownSites = []string{"way-out", "tool-grants", "registry", "credentials", "secret-ask"}

// This package answers every way-out and tool-grants case, and every line of every site ends with the way out.
func TestRefusalCases(t *testing.T) {
	sites, cases := refusalCases(t)
	if !slices.Equal(sites, knownSites) {
		t.Fatalf("the corpus names sites %v; the answerers know %v", sites, knownSites)
	}
	answered := map[string]int{}
	for _, c := range cases {
		if !slices.Contains(sites, c.Site) {
			t.Errorf("%s: site %q has no answerer", c.Name, c.Site)
			continue
		}
		if strings.Contains(c.Line, "\n") || !strings.Contains(c.Line, "; ask for it with nexus_bus_send to the admin AI, or ask the person in your tab, naming ") ||
			!strings.HasSuffix(c.Line, " and what you need it for") {
			t.Errorf("%s: the line does not end with the way out: %q", c.Name, c.Line)
		}
		var got string
		switch c.Site {
		case "way-out":
			got = WayOut(c.How, c.What)
		case "tool-grants":
			got = Refusal(c.Dir, c.Principal, c.Capability).Error()
		default:
			continue
		}
		answered[c.Site]++
		if got != c.Line {
			t.Errorf("%s:\n got %q\nwant %q", c.Name, got, c.Line)
		}
	}
	for _, site := range []string{"way-out", "tool-grants"} {
		if answered[site] == 0 {
			t.Errorf("no case of %s", site)
		}
	}
}
