package main

import (
	"encoding/json"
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
		raw, _ := json.Marshal(request{c.action, c.tool, c.name})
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
		} else if err.Error() != c.want {
			t.Errorf("%v: refused with %q, not %q", c.request, err, c.want)
		}
	}
}

// nova-sprint's verbs are not copied into the catalog (a copy drifted: friend set and policy show --list were
// missing): one row stands for every verb nova-sprint's own help lists, and the server's services keep rows of
// their own.
func TestSprintCatalogIsNovaSprintsOwnList(t *testing.T) {
	for _, name := range []string{"friend set", "policy show", "take", "work add", "stats reset"} {
		raw, _ := json.Marshal(request{"catalog", "sprint", name})
		out, err := call(raw)
		if err != nil || !strings.Contains(out, "nexus_sprint <verb>") || !strings.Contains(out, "nova-sprint help lists") {
			t.Errorf("%s: %q %v", name, out, err)
		}
	}
	raw, _ := json.Marshal(request{"catalog", "sprint", "run"})
	if out, err := call(raw); err != nil || !strings.Contains(out, "sprint run — pending") || strings.Contains(out, "<verb>") {
		t.Errorf("run: %q %v", out, err)
	}
	raw, _ = json.Marshal(request{"catalog", "fleet", "no-such-play"})
	if out, err := call(raw); err == nil {
		t.Errorf("an unknown fleet verb matched: %q", out)
	}
}
