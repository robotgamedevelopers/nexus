//go:build v1parity

package main

// The v1 check of tests/fixtures/v1-parity/sandbox/cases.json: copy this file into tools/nova of main 01058c7a and run
//
//	V1_PARITY_CASES=<abs path>/cases.json go test -tags v1parity -run TestV1ParityFixture .
//
// Every helper and schema case goes through v1's own mcpCall with a stand-in nova-sandbox (the fake runner of
// main_test.go), and its result is formatted as drivers/claude/src/nova.ts does: "Exit N\n" and the output, an error
// when N is not 0. Driver cases (timeouts, the 1 MiB limit, no packaged sandbox) are nova.ts's own and are read, not run.

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"reflect"
	"slices"
	"strings"
	"testing"
)

type fixtureCase struct {
	Name      string          `json:"name"`
	Layer     string          `json:"layer"`
	Arguments json.RawMessage `json:"arguments"`
	Context   *struct {
		WorkDir  *string  `json:"workDir"`
		Env      []string `json:"env"`
		Packaged *bool    `json:"packaged"`
		BigArg   *struct {
			Char  string `json:"char"`
			Count int    `json:"count"`
		} `json:"bigArg"`
	} `json:"context"`
	Nova *struct {
		Stdout string `json:"stdout"`
		Stderr string `json:"stderr"`
		Exit   int    `json:"exit"`
	} `json:"novaSandbox"`
	Expect struct {
		Ran       bool     `json:"ran"`
		Argv      []string `json:"argv"`
		Cwd       *string  `json:"cwd"`
		Env       []string `json:"env"`
		EnvAbsent []string `json:"envAbsent"`
		IsError   bool     `json:"isError"`
		Text      *string  `json:"text"`
	} `json:"expect"`
}

func TestV1ParityFixture(t *testing.T) {
	path := os.Getenv("V1_PARITY_CASES")
	if path == "" {
		t.Skip("V1_PARITY_CASES names no cases.json")
	}
	raw, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	var doc struct {
		Defaults struct {
			WorkDir string   `json:"workDir"`
			Env     []string `json:"env"`
		} `json:"defaults"`
		Cases []json.RawMessage `json:"cases"`
	}
	if err := json.Unmarshal(raw, &doc); err != nil {
		t.Fatal(err)
	}
	const sandbox = "/v1parity-fx/bin/nexus-sandbox"
	checked := 0
	for _, one := range doc.Cases {
		var c fixtureCase
		if err := json.Unmarshal(one, &c); err != nil {
			t.Fatal(err)
		}
		// workDir present and null means the driver gave none.
		var probe struct {
			Context map[string]json.RawMessage `json:"context"`
		}
		_ = json.Unmarshal(one, &probe)
		if c.Layer == "driver" {
			continue
		}
		work, env := []string{doc.Defaults.WorkDir}, doc.Defaults.Env
		if c.Context != nil {
			if w, ok := probe.Context["workDir"]; ok {
				work = nil
				if string(w) != "null" {
					work = []string{*c.Context.WorkDir}
				}
			}
			if c.Context.Env != nil {
				env = c.Context.Env
			}
		}
		args := c.Arguments
		if c.Context != nil && c.Context.BigArg != nil {
			var m map[string]any
			_ = json.Unmarshal(args, &m)
			m["argv"] = append(m["argv"].([]any), strings.Repeat(c.Context.BigArg.Char, c.Context.BigArg.Count))
			args, _ = json.Marshal(m)
		}
		var got ran
		run := func(_ context.Context, p, dir string, a, e []string, out io.Writer) (int, error) {
			got = ran{p, dir, a, e}
			io.WriteString(out, c.Nova.Stdout)
			io.WriteString(out, c.Nova.Stderr)
			return c.Nova.Exit, nil
		}
		if c.Nova == nil {
			run = func(context.Context, string, string, []string, []string, io.Writer) (int, error) {
				t.Errorf("%s: ran nova-sandbox; want refused before it runs", c.Name)
				return 0, nil
			}
		}
		code, out := call(t, "sandbox", append([]string{sandbox}, work...), string(args), env, run)
		text := fmt.Sprintf("Exit %d\n%s", code, out)
		checked++
		if (got.path != "") != c.Expect.Ran || (code != 0) != c.Expect.IsError {
			t.Errorf("%s: ran %v exit %d %q; want ran %v isError %v", c.Name, got.path != "", code, out, c.Expect.Ran, c.Expect.IsError)
			continue
		}
		if c.Expect.Text != nil && text != *c.Expect.Text {
			t.Errorf("%s: text\n  got  %q\n  want %q", c.Name, text, *c.Expect.Text)
		}
		if !c.Expect.Ran {
			continue
		}
		if !reflect.DeepEqual(got.args, c.Expect.Argv) {
			t.Errorf("%s: argv %q, want %q", c.Name, got.args, c.Expect.Argv)
		}
		if c.Expect.Cwd != nil && got.dir != *c.Expect.Cwd {
			t.Errorf("%s: cwd %q, want %q", c.Name, got.dir, *c.Expect.Cwd)
		}
		if c.Expect.Env != nil {
			a, b := slices.Clone(got.env), slices.Clone(c.Expect.Env)
			slices.Sort(a)
			slices.Sort(b)
			if !reflect.DeepEqual(a, b) {
				t.Errorf("%s: env %q, want %q", c.Name, a, b)
			}
		}
		for _, n := range c.Expect.EnvAbsent {
			for _, kv := range got.env {
				if strings.HasPrefix(kv, n+"=") {
					t.Errorf("%s: env holds %s", c.Name, n)
				}
			}
		}
	}
	t.Logf("%d of %d cases checked against v1", checked, len(doc.Cases))
}
