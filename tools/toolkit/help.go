package main

import (
	"encoding/json"
	"fmt"
	"slices"
	"strings"
)

// The catalog as help gives it: every family (a nova-* command, ports.json's tool) with each verb and the nexus_* tool
// that runs it, so an AI finds every tool from one call with no guessing. help.json holds the upstream manuals; a
// family or verb without one (sprint: nova-sprint's own manual comes from nexus_sprint help, live) is answered from the
// catalog row, so every topic the catalog names has an answer.

func rows() ([]port, error) {
	raw, err := data.ReadFile("assets/ports.json")
	if err != nil {
		return nil, err
	}
	var out []port
	return out, json.Unmarshal(raw, &out)
}

func manuals() (map[string]map[string]string, error) {
	raw, err := data.ReadFile("assets/help.json")
	if err != nil {
		return nil, err
	}
	var out map[string]map[string]string
	return out, json.Unmarshal(raw, &out)
}

// families is every family the catalog has, in its first-seen order sorted by name.
func families(all []port) []string {
	var out []string
	for _, row := range all {
		if !slices.Contains(out, row.Tool) {
			out = append(out, row.Tool)
		}
	}
	slices.Sort(out)
	return out
}

// how is a row's call: the Nexus operation up to its first explanation, or, for a verb with no Nexus equivalent, why.
func how(row port) string {
	if row.Status == "pending" || row.Nexus == "" {
		return "not a tool (" + row.Scope + ")"
	}
	// Cut at the first ";" outside parentheses: one inside them is the explanation's own, and a cut there left the line
	// with an open parenthesis (Emma, 2026-12-02: "inventory: nexus_registry inventory (the fleet's registry").
	depth := 0
	for i, c := range row.Nexus {
		switch {
		case c == '(':
			depth++
		case c == ')' && depth > 0:
			depth--
		case c == ';' && depth == 0:
			return strings.TrimSpace(row.Nexus[:i])
		}
	}
	return strings.TrimSpace(row.Nexus)
}

// liveManual is how to read a family's manual that is not bundled, from the tool that runs it.
var liveManual = map[string]string{
	"sprint": `nova-sprint's own manual: nexus_sprint {"action":"help"}; one verb's table: nexus_sprint {"action":"help","args":["<verb>"]}; a role's playbook: nexus_sprint {"action":"help","args":["playbook","worker"]}. nova-sprint v2 has no card render, lint or verify (those were nova-swarm's): add lints every brief, and nexus_sprint {"action":"add","args":["--stream","<s>","--brief-file","<f>","--dry-run"]} checks one without adding it.`,
}

func family(all []port, tool string) string {
	var out strings.Builder
	fmt.Fprintf(&out, "%s (nova-%s)\n", tool, tool)
	for _, row := range all {
		if row.Tool == tool {
			fmt.Fprintf(&out, "  %s: %s\n", row.Verb, how(row))
		}
	}
	if m := liveManual[tool]; m != "" {
		fmt.Fprintf(&out, "  %s\n", m)
	}
	return out.String()
}

const intro = `nexus tools: every nova-tools and nova-sprint verb, by family, and the nexus_* MCP tool that runs it.
Call the tool named with "action" set to the verb and the rest of the command line in "args" where the tool takes them
(nexus_fleet {"action":"rented"}, nexus_sprint {"action":"take","args":["c1@2"]}, nexus_registry {"args":["machine","list"]}).
A family's manual: nexus_tools {"action":"help","tool":"<family>"}; one verb's: add "name":"<verb>".
Every row, with its scope and evidence: nexus_tools {"action":"catalog"} (narrow it with tool and name).
`

// help answers nexus_tools help: no topic, the whole catalog by family; a family, its manual (bundled, or how to read
// it live) and its verbs; a family and a verb, that verb's manual or its row. A topic the catalog does not have is
// refused with the topics it does.
func help(tool, name string) (string, error) {
	all, err := rows()
	if err != nil {
		return "", err
	}
	books, err := manuals()
	if err != nil {
		return "", err
	}
	names := families(all)
	if tool == "" && name == "" {
		var out strings.Builder
		out.WriteString(intro)
		fmt.Fprintf(&out, "Families: %s; and nexus's own: %s.\n", strings.Join(names, ", "), strings.Join(nativeNames(), ", "))
		for _, f := range names {
			out.WriteString("\n" + family(all, f))
		}
		for _, f := range nativeNames() {
			out.WriteString("\n" + nativeLine[f] + "\n")
		}
		return out.String(), nil
	}
	// A family of nexus's own (native.go): its manual, whole, with or without a verb.
	if manual, ok := native[tool]; ok {
		return manual, nil
	}
	names = append(names, nativeNames()...)
	if tool == "" {
		var out strings.Builder
		for _, row := range all {
			if row.Verb == name {
				fmt.Fprintf(&out, "%s %s: %s\n", row.Tool, row.Verb, how(row))
			}
		}
		if out.Len() == 0 {
			return "", fmt.Errorf("unknown help topic %q: no family has that verb; give tool (one of %s), or leave both out for the whole catalog", name, strings.Join(names, ", "))
		}
		return out.String(), nil
	}
	if !slices.Contains(names, tool) {
		return "", fmt.Errorf("unknown help topic tool=%q: the families are %s; leave tool out for the whole catalog", tool, strings.Join(names, ", "))
	}
	if name == "" {
		manual := books[tool][""]
		if manual != "" && !strings.HasSuffix(manual, "\n") {
			manual += "\n"
		}
		return manual + "\nIn nexus:\n" + family(all, tool), nil
	}
	if manual, ok := books[tool][name]; ok {
		return manual, nil
	}
	var topics []string
	for _, row := range all {
		if row.Tool != tool {
			continue
		}
		if row.Verb == name {
			line := fmt.Sprintf("%s %s: %s\n", row.Tool, row.Verb, how(row))
			if m := liveManual[tool]; m != "" {
				line += m + "\n"
			}
			return line, nil
		}
		topics = append(topics, row.Verb)
	}
	return "", fmt.Errorf("unknown help topic %s %q: %s's topics are %s", tool, name, tool, strings.Join(topics, ", "))
}

// nativeNames is nexus's own families, sorted.
func nativeNames() []string {
	var out []string
	for name := range native {
		out = append(out, name)
	}
	slices.Sort(out)
	return out
}
