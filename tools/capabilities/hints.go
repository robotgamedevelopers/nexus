package capabilities

// A nova-* command's hint, as an AI in Nexus is given it. nova-sprint, nova-sandbox, nova-fleet and nova-config end
// their answers with the next command to run ("next: nova-sprint next --as emma", "next: nova-sandbox probe", "run:
// nova-fleet rented"). Inside Nexus those commands are stand-ins that refuse and name the tool (policy/nova_steer.py),
// so a hint passed through as written sent the AI to a refusal (Emma, 2026-12-02). Each such hint is rewritten as the
// nexus_* call that runs it; a hint this cannot map whole (a pipe, a quote, another program) is left as it is.

import (
	"bytes"
	"encoding/json"
	"regexp"
	"strings"
)

// hint is a "next:" or "run:" hint naming a nova-* command that has a Nexus tool, to the end of its line.
var hint = regexp.MustCompile(`(?m)(^|[ (;,])((?:next|run): )nova-(sprint|sandbox|fleet|config) ([^\n]*)$`)

// NexusHints is text with each nova-* hint it can map rewritten as its nexus_* call (HintCall); any other text as is.
func NexusHints(text []byte) []byte {
	if !bytes.Contains(text, []byte("nova-")) {
		return text
	}
	return hint.ReplaceAllFunc(text, func(m []byte) []byte {
		g := hint.FindSubmatch(m)
		call, ok := HintCall(string(g[3]), string(g[4]))
		if !ok {
			return m
		}
		return append(append(append([]byte{}, g[1]...), g[2]...), call...)
	})
}

// HintCall is the nexus_* call for `nova-<family> <rest>`, or false when rest is not plain words (a pipe, a quote, a
// substitution) or the family's tool cannot take it. --as and its name are dropped: Nexus adds the caller's own.
func HintCall(family, rest string) (string, bool) {
	if strings.ContainsAny(rest, "|;&$`'\"\\") {
		return "", false
	}
	words := strings.Fields(rest)
	var kept []string
	for i := 0; i < len(words); i++ {
		if words[i] == "--as" || words[i] == "--actor" || words[i] == "--pg" {
			i++
			continue
		}
		if strings.HasPrefix(words[i], "--as=") || strings.HasPrefix(words[i], "--actor=") || strings.HasPrefix(words[i], "--pg=") {
			continue
		}
		kept = append(kept, words[i])
	}
	if len(kept) == 0 {
		return "", false
	}
	quote := func(v any) string {
		var b bytes.Buffer
		e := json.NewEncoder(&b)
		e.SetEscapeHTML(false) // a placeholder reads <card>, not \u003ccard\u003e
		_ = e.Encode(v)
		return strings.TrimSuffix(b.String(), "\n")
	}
	withArgs := func(tool string) string {
		s := `{"action":` + quote(kept[0])
		if len(kept) > 1 {
			s += `,"args":` + quote(kept[1:])
		}
		return tool + " " + s + "}"
	}
	switch family {
	case "sprint":
		return withArgs("nexus_sprint"), true
	case "fleet":
		return withArgs("nexus_fleet"), true
	case "sandbox":
		// nexus_sandbox takes its verbs' arguments as fields, not a command line: only a bare verb maps whole.
		if len(kept) != 1 {
			return "", false
		}
		return `nexus_sandbox {"action":` + quote(kept[0]) + `}`, true
	case "config":
		return `nexus_registry {"args":` + quote(kept) + `}`, true
	}
	return "", false
}
