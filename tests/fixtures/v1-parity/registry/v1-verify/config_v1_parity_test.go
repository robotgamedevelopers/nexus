package main

// v1-parity fixture check (tests/fixtures/v1-parity/registry): every nexus_config case in cases.json, run through v1's
// own call (tools/config/call.go) as nexus-config mcp-call answers a driver, over an empty record store. Copy this file
// into tools/config of main 01058c7a and run
//   NEXUS_PARITY_FIXTURE=<repo>/tests/fixtures/v1-parity/registry go test -run TestV1ParityConfig ./

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestV1ParityConfig(t *testing.T) {
	dir := os.Getenv("NEXUS_PARITY_FIXTURE")
	if dir == "" {
		t.Skip("NEXUS_PARITY_FIXTURE names the fixture directory")
	}
	raw, err := os.ReadFile(filepath.Join(dir, "cases.json"))
	if err != nil {
		t.Fatal(err)
	}
	var doc struct {
		Cases []struct {
			Name, Tool, Caller string
			Arguments          map[string]any
			Grants             *struct{ Text, Mode string }
			Expect             struct {
				IsError bool `json:"is_error"`
				Text    string
			}
		}
	}
	if err := json.Unmarshal(raw, &doc); err != nil {
		t.Fatal(err)
	}
	checked := 0
	for _, c := range doc.Cases {
		if c.Tool != "nexus_config" {
			continue
		}
		checked++
		t.Run(c.Name, func(t *testing.T) {
			root := t.TempDir()
			if c.Grants != nil {
				mode := os.FileMode(0o600)
				if c.Grants.Mode == "0644" {
					mode = 0o644
				}
				if err := os.WriteFile(filepath.Join(root, "tool-grants"), []byte(c.Grants.Text), mode); err != nil {
					t.Fatal(err)
				}
			}
			body, _ := json.Marshal(c.Arguments)
			var out bytes.Buffer
			err := call([]string{"mcp-call", filepath.Join(root, "fleet-config"), c.Caller}, bytes.NewReader(body), &out)
			want := strings.ReplaceAll(c.Expect.Text, "<server>", root)
			switch {
			case c.Expect.IsError && err == nil:
				t.Fatalf("want error %q, got answer %q", want, out.String())
			case c.Expect.IsError && err.Error() != want:
				t.Fatalf("error\n got %q\nwant %q", err.Error(), want)
			case !c.Expect.IsError && err != nil:
				t.Fatalf("want answer, got error %v", err)
			case !c.Expect.IsError && out.String() != want:
				t.Fatalf("answer\n got %q\nwant %q", out.String(), want)
			}
		})
	}
	if checked == 0 {
		t.Fatal("no nexus_config case")
	}
}
