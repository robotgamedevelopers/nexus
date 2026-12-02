package main

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// nexus_sprint's action pattern as it shipped on 2026-11-30 and stopped Emma on 2026-12-01.
const lookahead = `^(?!(?:run|worker|dash)(?: |$))[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$`

func tool(source, name, schema string) Tool {
	return Tool{Source: source, Listing: "l", Name: name, InputSchema: json.RawMessage(schema)}
}

func sprint(pattern string) string {
	p, _ := json.Marshal(pattern)
	return `{"type":"object","properties":{"action":{"type":"string","pattern":` + string(p) + `},` +
		`"args":{"type":"array","items":{"type":"string"},"maxItems":64}},"required":["action"],"additionalProperties":false}`
}

func oneProblem(t *testing.T, problems []string, want ...string) {
	t.Helper()
	if len(problems) == 0 {
		t.Fatalf("no problem found; want one naming %q", want)
	}
	all := strings.Join(problems, "\n")
	for _, w := range want {
		if !strings.Contains(all, w) {
			t.Fatalf("problems do not name %q:\n%s", w, all)
		}
	}
}

func TestTheSprintPatternThatStoppedEmmaIsRefused(t *testing.T) {
	problems := Check([]Tool{tool("rpc", "nexus_sprint", sprint(lookahead))})
	oneProblem(t, problems, "rpc nexus_sprint", "/properties/action/pattern", "RE2", "(?!")
	// The Go MCP SDK's own schema package refuses it as well: that is what a Go harness runs.
	oneProblem(t, problems, "Go MCP SDK")
}

func TestTheFixedSprintPatternPasses(t *testing.T) {
	if problems := Check([]Tool{tool("rpc", "nexus_sprint", sprint(`^[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$`))}); len(problems) != 0 {
		t.Fatalf("refused: %v", problems)
	}
}

func TestEveryConstructRE2LacksIsRefused(t *testing.T) {
	for _, p := range []string{`(?<=a)b`, `(?<!a)b`, `(?>a+)b`, `(a)\1`, `a++b`, `(?=a)`} {
		if RE2(p) == "" {
			t.Errorf("RE2 took %q", p)
		}
	}
	for _, p := range []string{`^\d+-\d+$`, `^[A-Za-z0-9._-]{1,64}$`, `(?i)abc`, `^(?:a|b)$`} {
		if why := RE2(p); why != "" {
			t.Errorf("RE2 refused %q: %s", p, why)
		}
	}
}

func TestAPatternPropertiesKeyIsCompiled(t *testing.T) {
	schema := `{"type":"object","patternProperties":{"(?!x)":{"type":"string"}}}`
	// patternProperties is outside the subset too; the RE2 refusal is named on its own.
	oneProblem(t, CheckSchema("rpc", json.RawMessage(schema)), `/patternProperties "(?!x)": Go's regexp (RE2) refuses it`)
}

func TestAPropertyNamedPatternIsAName(t *testing.T) {
	schema := `{"type":"object","properties":{"pattern":{"type":"string","description":"(?!not a pattern)"}},"required":["pattern"]}`
	if problems := CheckSchema("rpc", json.RawMessage(schema)); len(problems) != 0 {
		t.Fatalf("refused: %v", problems)
	}
}

func TestTheMetaschemaIsChecked(t *testing.T) {
	for _, schema := range []string{
		`{"type":"object","required":"action"}`,
		`{"type":"object","properties":{"a":{"type":"strng"}}}`,
		`{"type":"object","properties":{"a":{"minLength":-1}}}`,
	} {
		oneProblem(t, CheckSchema("rpc", json.RawMessage(schema)), "2020-12 metaschema")
	}
}

func TestAKeywordOutsideTheSubsetIsRefused(t *testing.T) {
	oneProblem(t, CheckSchema("rpc", json.RawMessage(`{"type":"object","properties":{"a":{"anyOf":[{"type":"string"}]}}}`)),
		`/properties/a/anyOf: keyword "anyOf"`)
	// What the Claude Agent SDK writes reaches Claude alone, and is refused in a schema the rpc harnesses are shown.
	draft07 := `{"type":"object","$schema":"http://json-schema.org/draft-07/schema#","properties":{"m":{"type":"object","propertyNames":{"type":"string"}}}}`
	if problems := CheckSchema("claude", json.RawMessage(draft07)); len(problems) != 0 {
		t.Fatalf("claude refused: %v", problems)
	}
	oneProblem(t, CheckSchema("rpc", json.RawMessage(draft07)), `keyword "$schema"`, `keyword "propertyNames"`)
}

func TestShapeAndNames(t *testing.T) {
	oneProblem(t, CheckSchema("rpc", json.RawMessage(`{"type":"string"}`)), `not "object"`)
	oneProblem(t, CheckSchema("rpc", json.RawMessage(`{"type":"object","properties":{},"required":["x"]}`)), `"x" is not among its properties`)
	oneProblem(t, Check([]Tool{tool("rpc", "nexus sprint", `{"type":"object"}`)}), "name")
	oneProblem(t, Check([]Tool{tool("rpc", strings.Repeat("a", 47), `{"type":"object"}`)}), "name")
	oneProblem(t, Check([]Tool{tool("rpc", "a", `{"type":"object"}`), tool("rpc", "a", `{"type":"object"}`)}), "listed twice")
	oneProblem(t, Check([]Tool{tool("grok", "a", `{"type":"object"}`)}), `source "grok"`)
}

func TestRunSaysEachProblemAndExits1(t *testing.T) {
	dir := t.TempDir()
	good := filepath.Join(dir, "good.json")
	bad := filepath.Join(dir, "bad.json")
	empty := filepath.Join(dir, "empty.json")
	write := func(path string, tools ...Tool) {
		data, _ := json.Marshal(map[string]any{"tools": tools})
		if err := os.WriteFile(path, data, 0o600); err != nil {
			t.Fatal(err)
		}
	}
	write(good, tool("rpc", "nexus_sprint", sprint(`^[a-z]+$`)))
	write(bad, tool("rpc", "nexus_sprint", sprint(lookahead)))
	write(empty)
	var out, errs bytes.Buffer
	if code := run([]string{good}, &out, &errs); code != 0 {
		t.Fatalf("good: exit %d: %s", code, errs.String())
	}
	errs.Reset()
	if code := run([]string{good, bad}, &out, &errs); code != 1 || !strings.Contains(errs.String(), "RE2") {
		t.Fatalf("bad: exit %d: %s", code, errs.String())
	}
	errs.Reset()
	if code := run([]string{empty}, &out, &errs); code != 2 || !strings.Contains(errs.String(), "empty") {
		t.Fatalf("empty: exit %d: %s", code, errs.String())
	}
	if code := run(nil, &out, &errs); code != 2 {
		t.Fatalf("no file: exit %d", code)
	}
}
