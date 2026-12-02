package main

// nexus_registry inventory answers small by default (registry_inventory.go). The fake machine prints a fixed
// `nova-config inventory --list` and runs nothing: no network, no registry, no clock.

import (
	"bytes"
	"encoding/json"
	"fmt"
	"path/filepath"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// bigInventory is nova-config's inventory shape (tools/config/inventory.go) for a fleet of hosts with fat variables.
func bigInventory(hosts int) string {
	names := make([]string, hosts)
	vars := map[string]any{}
	for i := range names {
		names[i] = fmt.Sprintf("host%02d", i)
		vars[names[i]] = map[string]any{"ansible_host": "10.0.0." + fmt.Sprint(i), "nova_services": strings.Repeat("x", 4000)}
	}
	doc := map[string]any{
		"_meta":    map[string]any{"hostvars": vars},
		"all":      map[string]any{"hosts": names},
		"bench":    map[string]any{"hosts": names[:3]},
		"runner":   map[string]any{"hosts": names[2:4]},
		"services": map[string]any{"hosts": []string{}},
	}
	b, _ := json.MarshalIndent(doc, "", "  ")
	return string(b) + "\n"
}

func inventoryRun(t *testing.T, ai string, args []string) (string, error, []ran) {
	s := registryServer(t)
	out, err := s.callWith(t, ai, "work", map[string]any{"action": "registry", "args": args}, bigInventory(30))
	return out, err, s.runs
}

func TestBareInventoryIsASummaryNotTheFullDump(t *testing.T) {
	full := bigInventory(30)
	require.Greater(t, len(full), 100_000)
	for _, ai := range []string{"stella", "rowan"} {
		out, err, runs := inventoryRun(t, ai, []string{"inventory"})
		require.NoError(t, err)
		require.Len(t, runs, 1)
		assert.Equal(t, []string{"inventory", "--list"}, runs[0].argv[5:], "Nexus asks nova-config for the whole and shapes it")
		assert.Less(t, len(out), 2000, "%s: the default answer is small", ai)
		assert.Contains(t, out, "30 hosts in 4 groups")
		assert.Contains(t, out, "bench (3): host00, host01, host02")
		assert.Contains(t, out, `["inventory", "--list"]`, "the summary says how to get everything")
		assert.NotContains(t, out, "nova_services")
	}
}

func TestInventoryListAndHostAreNovaConfigsOwnAnswer(t *testing.T) {
	for _, args := range [][]string{{"inventory", "--list"}, {"inventory", "--host", "host01"}} {
		out, err, runs := inventoryRun(t, "stella", args)
		require.NoError(t, err)
		assert.Equal(t, args, runs[0].argv[5:])
		assert.True(t, bigInventory(30) == out, "%v is passed through whole (%d vs %d)", args, len(bigInventory(30)), len(out))
	}
}

func TestInventoryGroupAndHostsAnswerWithOnlyThoseHosts(t *testing.T) {
	out, err, _ := inventoryRun(t, "stella", []string{"inventory", "--group", "runner"})
	require.NoError(t, err)
	var got struct {
		Meta   struct{ Hostvars map[string]any } `json:"_meta"`
		Runner struct{ Hosts []string }          `json:"runner"`
	}
	require.NoError(t, json.Unmarshal([]byte(out), &got), out)
	assert.Equal(t, []string{"host02", "host03"}, got.Runner.Hosts)
	assert.Len(t, got.Meta.Hostvars, 2)
	assert.Less(t, len(out), 10_000)

	out, err, _ = inventoryRun(t, "stella", []string{"inventory", "--hosts", "host00,host03"})
	require.NoError(t, err)
	var two map[string]json.RawMessage
	require.NoError(t, json.Unmarshal([]byte(out), &two), out)
	assert.Contains(t, two, "all")
	assert.Contains(t, two, "bench", "host00 is in bench")
	assert.Contains(t, two, "runner", "host03 is in runner")
	assert.NotContains(t, two, "services", "a group with none of the hosts is left out")
	assert.Contains(t, out, "host00")
	assert.Contains(t, out, "host03")
	assert.NotContains(t, out, "host01")
	assert.Less(t, len(out), 10_000, "two hosts, not the fleet")
}

func TestInventoryNamesNothingItDoesNotHaveAndSaysWhatItHas(t *testing.T) {
	_, err, _ := inventoryRun(t, "stella", []string{"inventory", "--group", "nonesuch"})
	require.Error(t, err)
	assert.Contains(t, err.Error(), `no group "nonesuch"`)
	assert.Contains(t, err.Error(), "all, bench, runner, services")
	_, err, _ = inventoryRun(t, "stella", []string{"inventory", "--hosts", "host00,ghost"})
	require.Error(t, err)
	assert.Contains(t, err.Error(), `no host "ghost"`)
}

func TestInventoryGroupAndHostsAreReadsForEveryAI(t *testing.T) {
	for _, args := range [][]string{{"inventory", "--group", "bench"}, {"inventory", "--hosts", "a,b"}} {
		grant, err := registryGrant(args)
		assert.NoError(t, err, "%v", args)
		assert.Empty(t, grant)
	}
	for _, args := range [][]string{{"inventory", "--group"}, {"inventory", "--group", "-x"}, {"inventory", "--hosts", "a", "b"}, {"inventory", "--group", "a", "--list"}} {
		_, err := registryGrant(args)
		assert.Error(t, err, "%v", args)
	}
}

// callWith is execServer.call with the fake command printing print.
func (s *execServer) callWith(t *testing.T, ai, account string, request map[string]any, print string) (string, error) {
	raw, err := json.Marshal(request)
	require.NoError(t, err)
	var out bytes.Buffer
	machine := func() (storeExecHost, error) { return execHost(s.h, print, 0, &s.runs), nil }
	err = mcpVaultOn(machine, []string{filepath.Join(s.root, "vault", ai, account), t.TempDir()}, bytes.NewReader(raw), &out)
	return out.String(), err
}
