package main

// nexus_registry's permission, through mcpVaultOn as a driver calls it: ais.json's admin (adminAI) runs nova-config as
// before; any other AI runs the calls that only read, and a write only with its registry.<kind>.<op> capability. The
// server directory is execServer's (mcp_exec_test.go); its fake machine runs nothing, reads no clock and touches no
// network.

import (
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
