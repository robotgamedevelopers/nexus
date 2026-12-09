package main

import (
	"encoding/json"
	"os"
	"strings"
	"testing"
)

func TestToolkitDiscovery(t *testing.T) {
	for _, c := range []struct{ action, tool, name, want string }{
		{"catalog", "reserve", "set", "reserve.set"},
		{"catalog", "fleet", "up", "nexus_fleet up"},
		{"help", "secrets", "", "nova-secrets"},
		{"schema", "config", "", "CREATE"},
		{"show", "fleet", "audit", "---"},
		{"plays", "fleet", "", "audit"},
	} {
		raw, _ := json.Marshal(request{Action: c.action, Tool: c.tool, Name: c.name})
		out, err := call(raw)
		if err != nil || !strings.Contains(out, c.want) {
			t.Errorf("%v: output missing %q, error %v", c, c.want, err)
		}
	}
}

// Each refusal for its own reason: a request that fails for another (an unknown field, say) would pass a test that
// accepted any error, whatever the operation did.
func TestKitRefusesUnsupportedOperations(t *testing.T) {
	for _, c := range []struct {
		request map[string]string
		want    string
	}{
		{map[string]string{"action": "show", "tool": "fleet", "name": "../schema.sql"}, "unknown bundled fleet play or file"},
		{map[string]string{"action": "up", "tool": "fleet"}, "unsupported toolkit operation"},
		{map[string]string{"action": "grant", "tool": "secrets"}, "unsupported toolkit operation"},
		{map[string]string{"action": "check", "tool": "sandbox", "name": "/bin/sh"}, "unsupported toolkit operation"},
		{map[string]string{"action": "probe", "tool": "sandbox", "name": "/bin/sh"}, "unsupported toolkit operation"},
		{map[string]string{"action": "probe", "tool": "sandbox", "path": "/bin/sh"}, "invalid toolkit request"},
	} {
		raw, _ := json.Marshal(c.request)
		out, err := call(raw)
		if err == nil {
			t.Errorf("accepted %v: %q", c.request, out)
		} else if !strings.HasPrefix(err.Error(), c.want) {
			t.Errorf("%v: refused with %q, not %q", c.request, err, c.want)
		}
	}
}

// help answers every topic the catalog has: no topic lists every family and verb with the tool that runs it; each
// family and each of its verbs (sprint's, whose manual is nova-sprint's own and live, included) has an answer; a topic
// the catalog lacks is refused with the topics it has (the 2026-12-01 dogfood: "unknown upstream help topic" for bare
// help and for tool=sprint, on Muse and on Codex alike).
func TestHelpAnswersEveryCatalogTopic(t *testing.T) {
	ask := func(tool, name string) (string, error) {
		raw, _ := json.Marshal(map[string]string{"action": "help", "tool": tool, "name": name})
		return call(raw)
	}
	all, err := rows()
	if err != nil {
		t.Fatal(err)
	}
	bare, err := ask("", "")
	if err != nil {
		t.Fatalf("bare help: %v", err)
	}
	for _, row := range all {
		if !strings.Contains(bare, row.Tool+" (nova-"+row.Tool+")\n") || !strings.Contains(bare, "  "+row.Verb+": ") {
			t.Errorf("bare help lacks %s %s", row.Tool, row.Verb)
		}
		if row.Status != "pending" && !strings.Contains(bare, "  "+row.Verb+": "+how(row)+"\n") {
			t.Errorf("bare help does not say how to call %s %s", row.Tool, row.Verb)
		}
		if out, err := ask(row.Tool, ""); err != nil || out == "" {
			t.Errorf("help %s: %v", row.Tool, err)
		}
		if out, err := ask(row.Tool, row.Verb); err != nil || out == "" {
			t.Errorf("help %s %s: %v", row.Tool, row.Verb, err)
		}
	}
	if out, _ := ask("sprint", ""); !strings.Contains(out, `nexus_sprint {"action":"help"}`) || !strings.Contains(out, "take: nexus_sprint take") {
		t.Errorf("help sprint does not say where its manual is or list its verbs:\n%s", out)
	}
	if _, err := ask("nope", ""); err == nil || !strings.Contains(err.Error(), "bus, cairn, config, fleet") || !strings.Contains(err.Error(), "sprint") {
		t.Errorf("an unknown family is not refused with the families: %v", err)
	}
	if _, err := ask("reserve", "nope"); err == nil || !strings.Contains(err.Error(), "help, run, set, status") {
		t.Errorf("an unknown verb is not refused with its family's topics: %v", err)
	}
	if out, err := ask("", "rented"); err != nil || !strings.Contains(out, "fleet rented: nexus_fleet rented") {
		t.Errorf("a verb alone: %q %v", out, err)
	}
}

// Every family the nexus_tools tool offers an AI (its tool enum, in drivers/rpc/nexus_rpc/tools.json, the one
// definition both drivers serve) has a help answer, and so does help with no family: an AI that picks any value the
// schema allows gets the manual, never "unknown upstream help topic" (Emma, 2026-12-01: help with tool sprint, and bare
// help, both failed).
func TestHelpAnswersEveryValueTheToolOffers(t *testing.T) {
	const file = "../../drivers/rpc/nexus_rpc/tools.json"
	raw, err := os.ReadFile(file)
	if err != nil {
		t.Fatal(err)
	}
	var served map[string]struct {
		InputSchema struct {
			Properties struct {
				Tool struct {
					Enum []string `json:"enum"`
				} `json:"tool"`
			} `json:"properties"`
		} `json:"inputSchema"`
	}
	if err := json.Unmarshal(raw, &served); err != nil {
		t.Fatal(err)
	}
	values := served["nexus_tools"].InputSchema.Properties.Tool.Enum
	if len(values) == 0 {
		t.Fatalf("%s: nexus_tools has no tool enum", file)
	}
	for _, v := range append([]string{""}, values...) {
		raw, _ := json.Marshal(map[string]string{"action": "help", "tool": v})
		if out, err := call(raw); err != nil || out == "" {
			t.Errorf("%s: help tool=%q: %v", file, v, err)
		}
	}
}

// A refused call names every operation, schema's tool among them (Emma, 2026-12-02: schema without tool="config" got a
// bare "unsupported toolkit operation"); and every help line closes the parentheses it opens (the inventory line was
// cut at a ";" inside them).
func TestRefusalsNameTheOperationsAndHelpLinesAreWhole(t *testing.T) {
	for _, req := range []map[string]string{{"action": "schema"}, {}} {
		raw, _ := json.Marshal(req)
		_, err := call(raw)
		if err == nil || !strings.Contains(err.Error(), "schema with tool config") || !strings.Contains(err.Error(), "help [tool] [name]") {
			t.Errorf("%v: %v", req, err)
		}
	}
	raw, _ := json.Marshal(map[string]string{"action": "help"})
	out, err := call(raw)
	if err != nil {
		t.Fatal(err)
	}
	for _, line := range strings.Split(out, "\n") {
		if strings.Count(line, "(") != strings.Count(line, ")") {
			t.Errorf("unbalanced: %q", line)
		}
	}
	if !strings.Contains(out, `schema: nexus_tools schema with tool config`) {
		t.Errorf("schema's help line does not name its tool")
	}
}

// help names nexus's own families beside the nova-* ones: an AI finds nexus_agent's fleet walk and child agents cold,
// from bare help and from help tool agent, with the round trip from the walk to a command on a machine by its name
// (Glenn, 2026-12-09: "Make sure that all AIs can easily walk the fleet, get the name of each machine etc." and "And
// then ssh to that machine by name").
func TestHelpFindsTheAgentFamily(t *testing.T) {
	ask := func(tool, name string) (string, error) {
		raw, _ := json.Marshal(map[string]string{"action": "help", "tool": tool, "name": name})
		return call(raw)
	}
	bare, err := ask("", "")
	if err != nil || !strings.Contains(bare, "and nexus's own: agent") || !strings.Contains(bare, "nexus_agent hosts (walk the fleet)") {
		t.Fatalf("bare help does not name the agent family: %v\n%s", err, bare)
	}
	for _, name := range []string{"", "hosts", "spawn"} {
		manual, err := ask("agent", name)
		if err != nil {
			t.Fatalf("help agent %q: %v", name, err)
		}
		for _, want := range []string{`nexus_agent {"action":"hosts"}`, `nexus_agent {"action":"host","host":"amd-1"}`,
			`nexus_ssh {"action":"run","host":"amd-1","command":"uname -a"}`, "NEVER WORK", `"action":"spawn"`,
			`"action":"status"`, `"action":"result"`, `"action":"cancel"`, `"action":"list"`, "refresh token"} {
			if !strings.Contains(manual, want) {
				t.Errorf("help agent %q lacks %q", name, want)
			}
		}
	}
	if _, err := ask("nope", ""); err == nil || !strings.Contains(err.Error(), "agent") {
		t.Errorf("an unknown family's refusal does not name agent: %v", err)
	}
}
