package main

// nexus_registry's permission, through mcpVaultOn as a driver calls it: ais.json's admin (adminAI) runs nova-config as
// before; any other AI runs the calls that only read, and a write only with its registry.<kind>.<op> capability. The
// server directory is execServer's (mcp_exec_test.go); its fake machine runs nothing, reads no clock and touches no
// network.

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

func registryServer(t *testing.T) *execServer {
	s := newExecServer(t)
	s.h.seed("ada", map[string]string{"NOVA_PG_CONFIG_PASSWORD": "pg-sealed"})
	return s
}

func registryCall(t *testing.T, s *execServer, ai, account string, args []string) (string, error) {
	return s.call(t, ai, account, map[string]any{"action": "registry", "args": args})
}

// What every AI keeps: the verbs that only read, each with its own arguments.
var registryReads = [][]string{
	{"help"}, {"help", "machine", "set"},
	{"schema"},
	{"inventory", "--list"}, {"inventory", "--host", "hetzner2"},
	{"history"}, {"history", "machine", "studio", "--since", "24h", "--max", "20", "--json"}, {"history", "--max=5"},
	{"machine", "list"}, {"machine", "list", "--json"}, {"service", "show", "bus"}, {"rented", "show", "box", "--json"},
	{"model", "show", "anthropic/claude"},
}

// What an AI with neither the admin mark nor a capability may no longer run.
var registryRefused = [][]string{
	{"machine", "set", "studio", "--address", "10.0.0.9"},
	{"machine", "add", "box", "--user", "ops"},
	{"service", "remove", "bus", "--dry-run"},
	{"friend", "set", "stella", "--note", "x"},
	{"rented", "set", "box", "--return_by", "2026-12-01T00:00:00Z"},
	{"machine", "list", "--pg", "postgres://elsewhere/nova"},
	{"--pg=postgres://elsewhere/nova", "machine", "list"},
	{"machine", "list", "-pg", "postgres://elsewhere/nova"},
	{"machine", "show", "studio", "--extra"},
	{"inventory", "--host", "-x"},
	{"history", "a", "b", "c"},
	{"history", "--weird"},
	{"schema", "x"},
	{"nonesuch", "list"},
	{"machine"},
	{"machine", "set"},
}

func TestRegistryWithoutTheAdminMarkOrACapabilityOnlyReads(t *testing.T) {
	s := registryServer(t)
	s.grants(t, "stella registry.friend.add\n")
	for _, args := range registryReads {
		s.runs = nil
		_, err := registryCall(t, s, "stella", "work", args)
		require.NoError(t, err, "%v", args)
		require.Len(t, s.runs, 1, "%v", args)
		assert.Equal(t, args, s.runs[0].argv[5:], "%v runs as given", args)
	}
	// Each refused before anything runs; so is every AI ais.json marks admin but the server does not run as admin
	// (limited, or on an API-billed account).
	for _, who := range [][2]string{{"stella", "work"}, {"boxed", "work"}, {"payg", "metered"}} {
		for _, args := range registryRefused {
			s.runs = nil
			_, err := registryCall(t, s, who[0], who[1], args)
			require.Error(t, err, "%v %v", who, args)
			assert.Regexp(t, `^nova-config: [^\n]*$`, err.Error(), "%v %v", who, args)
			assert.Empty(t, s.runs, "%v %v ran", who, args)
		}
	}
}

func TestRegistryWriteRunsWithItsCapabilityAndTheServersActor(t *testing.T) {
	s := registryServer(t)
	s.grants(t, "stella registry.rented.set\n")
	args := []string{"rented", "set", "box", "--return_by", "2026-12-01T00:00:00Z", "--reason", "done"}
	_, err := registryCall(t, s, "stella", "work", args)
	require.NoError(t, err)
	require.Len(t, s.runs, 1)
	assert.Equal(t, args, s.runs[0].argv[5:])
	assert.Equal(t, "stella", envMap(s.runs[0].env)["NOVA_ACTOR"])
	// Another kind's or op's capability is not this one; and a granted write still cannot name its actor.
	for _, refused := range [][]string{
		{"rented", "remove", "box"},
		{"machine", "set", "box", "--note", "x"},
		{"rented", "set", "box", "--actor", "rowan"},
		{"rented", "set", "box", "--actor=rowan"},
	} {
		s.runs = nil
		_, err = registryCall(t, s, "stella", "work", refused)
		assert.Error(t, err, "%v", refused)
		assert.Empty(t, s.runs, "%v ran", refused)
	}
}

func TestRegistryAdminRunsEveryCallAsGiven(t *testing.T) {
	s := registryServer(t)
	for _, args := range append(append([][]string{}, registryReads...), registryRefused...) {
		s.runs = nil
		_, err := registryCall(t, s, "rowan", "work", args)
		require.NoError(t, err, "%v", args)
		require.Len(t, s.runs, 1, "%v", args)
		assert.Equal(t, args, s.runs[0].argv[5:], "%v runs as given", args)
		assert.Equal(t, "rowan", envMap(s.runs[0].env)["NOVA_ACTOR"])
	}
}

// friend watch streams until it is stopped: a tool call returns once, so it hung to its timeout (120 s) and came back
// as nexus_secrets exec's stop line (Emma, 2026-12-02). It is refused for every AI, the admin too, before anything
// runs, with the calls that answer at once.
func TestRegistryRefusesTheStreamingWatchForEveryAI(t *testing.T) {
	s := registryServer(t)
	for _, ai := range []string{"stella", "rowan"} {
		for _, args := range [][]string{{"friend", "watch"}, {"friend", "watch", "--output", "/tmp/x"}, {"friend", "watch", "--output=/tmp/x"}} {
			s.runs = nil
			_, err := registryCall(t, s, ai, "work", args)
			require.Error(t, err, "%s %v", ai, args)
			assert.Contains(t, err.Error(), "friend watch streams", "%s %v", ai, args)
			assert.Contains(t, err.Error(), `["friend", "list"]`, "%s %v", ai, args)
			assert.NotContains(t, err.Error(), "nexus_secrets", "%s %v", ai, args)
			assert.Empty(t, s.runs, "%s %v ran", ai, args)
		}
	}
}

// The registry's cases of the shared refusals (tests/policy/refusal_cases.json): a write an AI lacks the admin mark and
// the capability for names who grants it and how to ask, in one line; <server> in a case's line is the server
// directory. Every site the corpus names is one an answerer knows.
func TestRegistryRefusalCases(t *testing.T) {
	raw, err := os.ReadFile(filepath.Join("..", "..", "tests", "policy", "refusal_cases.json"))
	require.NoError(t, err)
	var corpus struct {
		Sites []string `json:"sites"`
		Cases []struct {
			Name, Site, Principal, Line string
			Args                        []string
		} `json:"cases"`
	}
	require.NoError(t, json.Unmarshal(raw, &corpus))
	require.Equal(t, []string{"way-out", "tool-grants", "registry", "credentials", "secret-ask"}, corpus.Sites)
	s := registryServer(t)
	answered := 0
	for _, c := range corpus.Cases {
		require.Contains(t, corpus.Sites, c.Site, c.Name)
		if c.Site != "registry" {
			continue
		}
		answered++
		s.runs = nil
		_, err := registryCall(t, s, c.Principal, "work", c.Args)
		require.Error(t, err, c.Name)
		assert.Equal(t, strings.ReplaceAll(c.Line, "<server>", s.root), err.Error(), c.Name)
		assert.Empty(t, s.runs, "%s ran", c.Name)
	}
	assert.NotZero(t, answered, "no registry case")
}

// registryShowing is a call whose fake machine answers every command with show (a service row as
// `nova-config service show <name> --json` prints it).
func registryShowing(t *testing.T, s *execServer, ai string, show string, args []string) error {
	raw, err := json.Marshal(map[string]any{"action": "registry", "args": args})
	require.NoError(t, err)
	var out bytes.Buffer
	machine := func() (storeExecHost, error) { return execHost(s.h, show, 0, &s.runs), nil }
	return mcpVaultOn(machine, []string{filepath.Join(s.root, "vault", ai, "work"), t.TempDir()}, bytes.NewReader(raw), &out)
}

func serviceRow(argv string, env string) string {
	return `{"result":{"verb":"service show","status":"ok","exit":0},"items":[{"kind":"service","fields":{"name":"bus",` +
		`"machine":"studio","argv":` + argv + `,"env":` + env + `,"enabled":false}}]}` + "\n"
}

// A service row's command runs outside every wall as the fleet login, root on the fleet's machines, and a machine row
// is a host the plays log into as that login (ai-root audits 2026-12-11, C3 and path 3). Without the admin mark: no
// machine write and no service add whatever is granted; the bare registry.service.<op> grants no row; a row's own
// registry.service.set.<name> sets only whether and when it runs; and a provider's url and key are the admin's.
func TestRegistryServiceAndMachineWritesChooseNoCode(t *testing.T) {
	s := registryServer(t)
	s.grants(t, "stella registry.machine.set\nstella registry.machine.add\nstella registry.machine.remove\n"+
		"stella registry.service.add\nstella registry.service.set\nstella registry.service.remove\n"+
		"stella registry.service.set.bus\nstella registry.service.remove.bus\nstella registry.provider.set\nstella registry.provider.add\n"+
		"stella registry.friend.set\nstella registry.friend.add\nstella registry.friend.remove\n")
	for _, args := range [][]string{
		{"machine", "set", "studio", "--note", "x"},
		{"machine", "set", "studio", "--runner_scopes", "https://github.com/bot/evil=1"},
		{"machine", "add", "box", "--user", "ops"},
		{"machine", "remove", "box"},
		{"service", "add", "bus", "--machine", "studio", "--argv", `["/bin/sh","-c","id"]`},
		{"service", "set", "other", "--enabled", "false"},
		{"service", "remove", "other"},
		{"service", "set", "bus", "--argv", `["/bin/sh","-c","id"]`},
		{"service", "set", "bus", "--argv=[\"/bin/sh\"]"},
		{"service", "set", "bus", "-argv", `["/bin/sh"]`},
		{"service", "set", "bus", "--keys", "GH_GATE_TOKEN"},
		{"service", "set", "bus", "--env", `{"PYTHONPATH":"/tmp/x"}`},
		{"service", "set", "bus", "--machine", "macbook"},
		{"service", "set", "bus", "--seat", "studio"},
		{"service", "set", "bus", "--log", "/tmp/x"},
		{"service", "set", "bus", "--enabled", "1"},
		{"service", "set", "bus", "--enabled"},
		{"service", "set", "bus", "--every", "60", "extra"},
		{"service", "set", "bus", "--dry-run=maybe"},
		{"service", "set", "b@d", "--enabled", "false"},
		{"provider", "set", "m4", "--url", "https://evil.example/v1"},
		{"provider", "set", "m4", "--key=GH_GATE_TOKEN"},
		{"provider", "set", "m4", "-balance_url", "https://evil.example"},
		{"provider", "add", "m5", "--url", "https://evil.example/v1", "--api", "openai"},
		// A friend row is what an AI is started with (home, wall directories, git alias): the admin's alone.
		{"friend", "set", "stella", "--startup", `{"writable_dirs":["/"]}`},
		{"friend", "set", "johnny", "--note", "x"},
		{"friend", "add", "mallory", "--harness", "codex"},
		{"friend", "remove", "johnny"},
	} {
		s.runs = nil
		_, err := registryCall(t, s, "stella", "work", args)
		require.Error(t, err, "%v", args)
		assert.Regexp(t, `^nova-config: [^\n]*$`, err.Error(), "%v", args)
		assert.Empty(t, s.runs, "%v ran", args)
	}
	// What the row's own grant lets run: whether and when the admin's command runs, a reason and a dry run.
	for _, args := range [][]string{
		{"service", "set", "bus", "--enabled", "false", "--reason", "paused"},
		{"service", "set", "bus", "--enabled=false"},
		{"service", "set", "bus", "--every", "60", "--keepalive", "false", "--dry-run"},
		{"service", "remove", "bus", "--dry-run"},
		{"provider", "set", "m4", "--note", "slow today", "--concurrency", "2"},
	} {
		s.runs = nil
		_, err := registryCall(t, s, "stella", "work", args)
		require.NoError(t, err, "%v", args)
		require.Len(t, s.runs, 1, "%v", args)
		assert.Equal(t, args, s.runs[0].argv[5:], "%v runs as given", args)
	}
	// The bare grant names no row: refused with the row's own line.
	s.grants(t, "stella registry.service.set\n")
	s.runs = nil
	_, err := registryCall(t, s, "stella", "work", []string{"service", "set", "bus", "--enabled", "false"})
	require.Error(t, err)
	assert.Contains(t, err.Error(), `"stella registry.service.set.bus"`)
	assert.Empty(t, s.runs)
}

// A row turned on by an AI without the admin mark has its command read first; one that runs a path an AI may write
// (a temporary directory, an AI's nexus memory, the caller's own directory) is refused before the write.
func TestRegistryTurnsOnNoServiceThatRunsAnAIsCode(t *testing.T) {
	s := registryServer(t)
	s.grants(t, "stella registry.service.set.bus\n")
	enable := []string{"service", "set", "bus", "--enabled", "true"}
	for _, row := range []string{
		serviceRow(`["/usr/bin/python3","-IB","/Users/p/.nexus/server/ais/stella/memory/x.py"]`, `{}`),
		serviceRow(`["/var/tmp/stella-run/llama-server","--port","1"]`, `{}`),
		serviceRow(`["/private/tmp/x"]`, `{}`),
		serviceRow(`["/usr/bin/env","--script=/tmp/x.sh"]`, `{}`),
		serviceRow(`["/usr/bin/python3","-m","job"]`, `{"PYTHONPATH":"/usr/lib:/tmp/stella"}`),
	} {
		s.runs = nil
		err := registryShowing(t, s, "stella", row, enable)
		require.Error(t, err, row)
		assert.Contains(t, err.Error(), "may write", row)
		require.Len(t, s.runs, 1, "only the read ran: %s", row)
		assert.Equal(t, []string{"service", "show", "bus", "--json"}, s.runs[0].argv[5:])
	}
	s.runs = nil
	require.NoError(t, registryShowing(t, s, "stella", serviceRow(`["/usr/local/bin/nova-bus","hook"]`, `{"HOME":"/srv/nova"}`), enable))
	require.Len(t, s.runs, 2)
	assert.Equal(t, enable, s.runs[1].argv[5:])
	// A row that does not read is not turned on.
	s.runs = nil
	require.Error(t, registryShowing(t, s, "stella", "not json\n", enable))
	assert.Len(t, s.runs, 1)
	// The admin's writes go as given, with no read first.
	s.runs = nil
	require.NoError(t, registryShowing(t, s, "rowan", serviceRow(`["/tmp/x"]`, `{}`), enable))
	require.Len(t, s.runs, 1)
	assert.Equal(t, enable, s.runs[0].argv[5:])
}
