// nexus-tools reads embedded reference material and runs two fixed host diagnostics.
package main

import (
	"bytes"
	"context"
	"embed"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path"
	"path/filepath"
	"strings"
	"time"
)

//go:embed assets
var data embed.FS

type request struct {
	Action, Tool, Name string
	Full               bool // the whole answer, where the default is a summary or the head of a long one
}
type port struct{ Tool, Verb, Status, Nexus, Scope, Evidence string }

func call(raw []byte) (string, error) {
	var r request
	d := json.NewDecoder(bytes.NewReader(raw))
	d.DisallowUnknownFields()
	if len(raw) > 4096 || !json.Valid(raw) || d.Decode(&r) != nil {
		return "", errors.New("invalid toolkit request")
	}
	read := func(name string) (string, error) { b, err := data.ReadFile("assets/" + name); return string(b), err }
	switch r.Action {
	case "catalog":
		contents, err := read("ports.json")
		if err != nil {
			return "", err
		}
		var rows []port
		if err = json.Unmarshal([]byte(contents), &rows); err != nil {
			return "", err
		}
		if r.Tool == "" && r.Name == "" && !r.Full {
			return catalogSummary(rows), nil
		}
		var out strings.Builder
		for _, row := range rows {
			if (r.Tool == "" || row.Tool == r.Tool) && (r.Name == "" || row.Verb == r.Name) {
				fmt.Fprintf(&out, "%s %s — %s", row.Tool, row.Verb, row.Status)
				if row.Nexus != "" {
					fmt.Fprintf(&out, " — %s", row.Nexus)
				}
				fmt.Fprintf(&out, " — %s — %s\n", row.Scope, row.Evidence)
			}
		}
		if out.Len() == 0 {
			return "", errors.New("unknown upstream tool or verb")
		}
		return out.String(), nil
	case "help":
		return help(r.Tool, r.Name)
	case "plays":
		if r.Tool == "fleet" && r.Name == "" {
			return read("plays.txt")
		}
	case "show":
		if r.Tool == "fleet" && r.Name != "" {
			files, err := data.ReadDir("assets/fleet")
			if err != nil {
				return "", err
			}
			for _, file := range files {
				name := file.Name()
				if r.Name == strings.TrimSuffix(name, path.Ext(name)) {
					text, err := read("fleet/" + name)
					return head(text, name, r.Full), err
				}
			}
			return "", errors.New("unknown bundled fleet play or file")
		}
	case "schema":
		if r.Tool == "config" && r.Name == "" {
			text, err := read("schema.sql")
			return head(text, "schema.sql", r.Full), err
		}
	case "plan", "check", "probe":
		if r.Tool == "fleet" && r.Action != "probe" {
			return fleetPreview(r.Action, r.Name)
		}
		if r.Tool == "sandbox" && r.Name == "" {
			self, err := os.Executable()
			if err != nil {
				return "", err
			}
			ctx, cancel := context.WithTimeout(context.Background(), 12*time.Second)
			defer cancel()
			cmd := exec.CommandContext(ctx, filepath.Join(filepath.Dir(self), "nexus-sandbox"), r.Action)
			cmd.Env = []string{"PATH=/usr/bin:/bin"}
			output, err := cmd.CombinedOutput()
			if err != nil {
				return "", fmt.Errorf("sandbox %s failed: %s (%w)", r.Action, strings.TrimSpace(string(output)), err)
			}
			return string(output), nil
		}
	}
	return "", fmt.Errorf("unsupported toolkit operation (action %q, tool %q, name %q): %s", r.Action, r.Tool, r.Name, operations)
}

// operations is every call nexus_tools answers, named in its refusal so the next call is right (Emma, 2026-12-02: a bare
// "unsupported toolkit operation" for schema without tool).
const operations = `nexus_tools answers catalog [tool] [name] [full]; help [tool] [name]; plays with tool fleet; ` +
	`show with tool fleet and name (a play or file); schema with tool config; plan or check with tool fleet and name; ` +
	`check or probe with tool sandbox`

func main() {
	if len(os.Args) != 2 || os.Args[1] != "mcp-call" {
		os.Exit(2)
	}
	raw, err := io.ReadAll(io.LimitReader(os.Stdin, 4097))
	if err == nil {
		var out string
		out, err = call(raw)
		if err == nil {
			_, err = io.WriteString(os.Stdout, out)
		}
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
