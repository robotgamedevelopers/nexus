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

type request struct{ Action, Tool, Name string }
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
		// A row whose verb is * is every other verb of its tool, as that tool's own help lists them (nova-sprint's:
		// the list is nexus_sprint help, never a copy here). A name with no row of its own matches it.
		exact := false
		for _, row := range rows {
			exact = exact || row.Tool == r.Tool && row.Verb == r.Name
		}
		var out strings.Builder
		for _, row := range rows {
			if (r.Tool == "" || row.Tool == r.Tool) && (r.Name == "" || row.Verb == r.Name || row.Verb == "*" && r.Tool != "" && !exact) {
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
		contents, err := read("help.json")
		if err != nil {
			return "", err
		}
		var manuals map[string]map[string]string
		if err = json.Unmarshal([]byte(contents), &manuals); err != nil {
			return "", err
		}
		manual, ok := manuals[r.Tool][r.Name]
		if !ok {
			return "", errors.New("unknown upstream help topic")
		}
		return manual, nil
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
					return read("fleet/" + name)
				}
			}
			return "", errors.New("unknown bundled fleet play or file")
		}
	case "schema":
		if r.Tool == "config" && r.Name == "" {
			return read("schema.sql")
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
	return "", errors.New("unsupported toolkit operation")
}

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
