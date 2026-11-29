package main

import (
	"encoding/json"
	"strings"
	"testing"
)

func TestToolkitDiscovery(t *testing.T) {
	for _, c := range []struct{ action, tool, name, want string }{
		{"catalog", "reserve", "set", "reserve.set"},
		{"catalog", "fleet", "up", "nexus_config fleet apply"},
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

func TestKitRefusesUnsupportedOperations(t *testing.T) {
	for _, c := range []map[string]string{
		{"action": "show", "tool": "fleet", "name": "../schema.sql"},
		{"action": "up", "tool": "fleet"},
		{"action": "grant", "tool": "secrets"},
		{"action": "check", "tool": "sandbox", "name": "/bin/sh"},
		{"action": "probe", "tool": "sandbox", "path": "/bin/sh"},
	} {
		raw, _ := json.Marshal(c)
		if _, err := call(raw); err == nil {
			t.Errorf("accepted %v", c)
		}
	}
}
