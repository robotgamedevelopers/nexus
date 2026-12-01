package toolkit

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
