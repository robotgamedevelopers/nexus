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
	if got := Refusal(dir, "", "fleet.run").Error(); !strings.Contains(got, `"<your AI name> fleet.run"`) {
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

// grantsFile writes tool-grants in a directory of its own as the server keeps it (this login's, 0600).
func grantsFile(t *testing.T, text string) string {
	t.Helper()
	dir := t.TempDir()
	if err := os.WriteFile(filepath.Join(dir, "tool-grants"), []byte(text), 0o600); err != nil {
		t.Fatal(err)
	}
	return dir
}

// secrets.exec hands every name; secrets.exec-name.NAME lines hand exactly theirs, decided from tool-grants alone.
func TestSecretsRefusalScopesByName(t *testing.T) {
	t.Parallel()
	scoped := grantsFile(t, "stella secrets.exec-name.AWS_ACCESS_KEY_ID\nstella secrets.exec-name.AWS_SECRET_ACCESS_KEY\n"+
		"stella secrets.exec.minimax-m4-probe\nemma secrets.exec\nemma secrets.exec-name.ONLY_THIS\n")
	for _, c := range []struct {
		name, ai string
		names    []string
		refused  string // "" allowed; else the capability the refusal names
	}{
		{"both scoped names", "stella", []string{"AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY"}, ""},
		{"one scoped name", "stella", []string{"AWS_SECRET_ACCESS_KEY"}, ""},
		{"an extra name", "stella", []string{"GH_GATE_TOKEN"}, "secrets.exec-name.GH_GATE_TOKEN"},
		{"mixed: the name outside is named", "stella", []string{"AWS_ACCESS_KEY_ID", "TAILSCALE_API_KEY", "AWS_SECRET_ACCESS_KEY"}, "secrets.exec-name.TAILSCALE_API_KEY"},
		{"a name that cannot be one", "stella", []string{"AWS_ACCESS_KEY_ID", "A-B"}, "secrets.exec"},
		{"the whole grant", "emma", []string{"ANYTHING", "ONLY_THIS"}, ""},
		{"no grant at all", "johnny", []string{"AWS_ACCESS_KEY_ID"}, "secrets.exec"},
		{"a named job's grant is no name's", "stella", []string{"minimax-m4-probe"}, "secrets.exec"},
	} {
		err := SecretsRefusal(scoped, c.ai, c.names)
		if c.refused == "" {
			if err != nil {
				t.Errorf("%s: refused: %v", c.name, err)
			}
			continue
		}
		if err == nil {
			t.Errorf("%s: allowed", c.name)
			continue
		}
		if want := Refusal(scoped, c.ai, c.refused).Error(); err.Error() != want {
			t.Errorf("%s:\n got %q\nwant %q", c.name, err, want)
		}
	}
	// A name line grants neither the whole capability nor a named job, and a job's line no name.
	if Granted(scoped, "stella", SecretsExec) || Granted(scoped, "stella", "secrets.exec.AWS_ACCESS_KEY_ID") {
		t.Error("a name line granted more than its name")
	}
	if !Granted(scoped, "stella", "secrets.exec.minimax-m4-probe") {
		t.Error("the named job's grant was lost")
	}
	// One malformed line grants nothing, names included, as for every capability.
	broken := grantsFile(t, "stella secrets.exec-name.AWS_ACCESS_KEY_ID\nnot a grant line\n")
	if err := SecretsRefusal(broken, "stella", []string{"AWS_ACCESS_KEY_ID"}); err == nil {
		t.Error("a malformed tool-grants granted a name")
	}
}
