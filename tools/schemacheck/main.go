// Command schemacheck checks every tool schema Nexus advertises against what every harness that is shown it accepts, by
// the validators the harnesses use, so that a schema one harness refuses is caught before it ships
// (docs/ci-tiers.md, "Tool schemas"). It is written in Go so that its regexp IS the RE2 Antigravity compiles patterns
// with: Emma, 2026-12-01, could not run at all ("agent executor error: building toolbox: tool
// mcp_nexus_project_nexus_sprint advertises an invalid parameter schema") because nexus_sprint's action pattern had a
// lookahead.
//
//	schemacheck FILE...
//
// Each FILE is a dump: {"tools": [{"source": "rpc"|"claude", "listing": "...", "name": "...", "inputSchema": {...}}]},
// as drivers/rpc/tool_schemas.py dump and drivers/claude/test/dump-tools.ts print. Every problem is one line on
// standard error, naming the tool and the place in its schema; exit 0 none, 1 problems, 2 usage or a dump that does not
// read.
package main

import (
	"encoding/json"
	"fmt"
	"io"
	"os"
)

func main() {
	os.Exit(run(os.Args[1:], os.Stdout, os.Stderr))
}

func run(args []string, stdout, stderr io.Writer) int {
	if len(args) == 0 {
		fmt.Fprintln(stderr, "usage: schemacheck FILE... (dumps of tool schemas: drivers/rpc/tool_schemas.py dump, drivers/claude/test/dump-tools.ts)")
		return 2
	}
	var tools []Tool
	for _, path := range args {
		data, err := os.ReadFile(path)
		if err != nil {
			fmt.Fprintf(stderr, "schemacheck: %v\n", err)
			return 2
		}
		read, err := ReadDump(data)
		if err != nil {
			fmt.Fprintf(stderr, "schemacheck: %s: %v\n", path, err)
			return 2
		}
		tools = append(tools, read...)
	}
	problems := Check(tools)
	for _, p := range problems {
		fmt.Fprintln(stderr, p)
	}
	if len(problems) > 0 {
		fmt.Fprintf(stderr, "schemacheck: %d problems in %d tools; a harness shown such a schema can refuse the AI's whole toolbox\n", len(problems), len(tools))
		return 1
	}
	fmt.Fprintf(stdout, "schemacheck: %d tools, every schema accepted\n", len(tools))
	return 0
}

// Tool is one listed tool, as a dump names it.
type Tool struct {
	Source      string          `json:"source"`
	Listing     string          `json:"listing"`
	Name        string          `json:"name"`
	InputSchema json.RawMessage `json:"inputSchema"`
}

// ReadDump reads one dump. A dump with no tool does not read: a check of nothing is no check.
func ReadDump(data []byte) ([]Tool, error) {
	var dump struct {
		Tools []Tool `json:"tools"`
	}
	if err := json.Unmarshal(data, &dump); err != nil {
		return nil, fmt.Errorf("not a dump of tools: %v", err)
	}
	if len(dump.Tools) == 0 {
		return nil, fmt.Errorf("lists no tool: the dump is empty, so nothing would be checked")
	}
	for i, t := range dump.Tools {
		if t.Source == "" || t.Name == "" || len(t.InputSchema) == 0 {
			return nil, fmt.Errorf("tool %d has no source, name or inputSchema", i)
		}
	}
	return dump.Tools, nil
}
