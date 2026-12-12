package main

import (
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

func testWall() *wall {
	return &wall{reads: []string{"/r/one"}, writes: []string{"/w/job", "/w/data"}}
}

func find(rs *ruleset, path string) (rule, bool) {
	for _, r := range rs.rules {
		if r.path == path {
			return r, true
		}
	}
	return rule{}, false
}

func TestRulesetGrants(t *testing.T) {
	t.Parallel()
	rs := buildRuleset(testWall(), 6, "")
	assert.Equal(t, handledFS(6), rs.fs)

	r, ok := find(rs, "/usr")
	require.True(t, ok)
	assert.EqualValues(t, readMask, r.mask)
	assert.False(t, r.must, "a system root is skipped if absent")

	r, _ = find(rs, "/r/one")
	assert.EqualValues(t, readMask, r.mask)
	assert.True(t, r.must, "a caller path that cannot be added is a refusal")

	r, _ = find(rs, "/w/data")
	assert.Equal(t, rs.fs, r.mask, "a write gets every handled right, removal included")
	assert.True(t, r.must)

	r, _ = find(rs, "/dev/null")
	assert.Equal(t, fileMask(6), r.mask)
	assert.Zero(t, r.mask&fsReadDir, "a file rule carries no directory-only right")

	r, ok = find(rs, "/dev/urandom")
	require.True(t, ok)
	assert.EqualValues(t, fsReadFile, r.mask, "a device read is a file rule")

	r, ok = find(rs, "/dev/shm")
	require.True(t, ok)
	assert.Equal(t, rs.fs&^(fsReadDir|fsExecute), r.mask, "/dev/shm is writable by name without execute")
	assert.Zero(t, r.mask&fsReadDir, "and never listed, so another process's objects cannot be found")
	assert.False(t, r.must, "but skipped if absent")
}

// TestRulesetLeavesOutOptAndTheWholeOfDev: /opt and /dev are never granted whole, nor anything beneath them but the
// named devices and /dev/shm.
func TestRulesetLeavesOutOptAndTheWholeOfDev(t *testing.T) {
	t.Parallel()
	named := append(append(append([]string{}, linuxReadFiles...), linuxWriteFiles...), linuxWriteDirs...)
	for _, r := range buildRuleset(testWall(), 6, "").rules {
		assert.NotEqual(t, "/opt", r.path)
		assert.False(t, strings.HasPrefix(r.path, "/opt/"), r.path)
		assert.NotEqual(t, "/dev", r.path)
		if strings.HasPrefix(r.path, "/dev/") {
			assert.Contains(t, named, r.path)
		}
	}
}

// TestPlanRefusesBelowABI6: below abi 6 a walled command could signal every process of the login, so no wall is
// planned; at 6 and above it is, with signals and abstract unix sockets scoped.
func TestPlanRefusesBelowABI6(t *testing.T) {
	t.Parallel()
	for abi := 1; abi < 6; abi++ {
		p, bad := planLinux(testWall(), linuxHost{landlock: true, abi: abi, seccomp: true})
		assert.Nil(t, p, "abi %d", abi)
		assert.Contains(t, reasons(bad), "abi_too_old", "abi %d", abi)
	}
	for _, abi := range []int{6, 7} {
		p, bad := planLinux(testWall(), linuxHost{landlock: true, abi: abi, seccomp: true})
		require.Empty(t, bad, "abi %d", abi)
		assert.EqualValues(t, scopeAbstractUnix|scopeSignal, p.rs.scope)
		assert.Equal(t, 6, p.abi, "a newer kernel takes the abi 6 ruleset")
	}
}

func TestRulesetOutsideTheSpecIsNotGranted(t *testing.T) {
	t.Parallel()
	rs := buildRuleset(testWall(), 6, "")
	for _, d := range []string{"/home", "/root", "/tmp", "/var", "/mnt", "/w"} {
		_, ok := find(rs, d)
		assert.False(t, ok, d)
	}
	assert.Len(t, rs.rules, len(linuxReadRoots)+len(linuxReadFiles)+len(linuxWriteFiles)+len(linuxWriteDirs)+3)
}

func TestRulesetResolverDirectory(t *testing.T) {
	t.Parallel()
	r, ok := find(buildRuleset(testWall(), 6, "/mnt/wsl/resolv.conf"), "/mnt/wsl/resolv.conf")
	require.True(t, ok)
	assert.EqualValues(t, fsReadFile, r.mask)
	_, hasDir := find(buildRuleset(testWall(), 6, "/mnt/wsl/resolv.conf"), "/mnt/wsl")
	assert.False(t, hasDir)
}

func TestRulesetByABI(t *testing.T) {
	t.Parallel()
	assert.Zero(t, handledFS(1)&(fsRefer|fsTruncate|fsIoctlDev))
	assert.NotZero(t, handledFS(2)&fsRefer)
	assert.Zero(t, handledFS(2)&fsTruncate)
	assert.NotZero(t, handledFS(3)&fsTruncate)
	assert.NotZero(t, handledFS(5)&fsIoctlDev)

	w := testWall()
	rs := buildRuleset(w, 6, "")
	assert.Zero(t, rs.net, "without --net-deny the network is not handled")
	assert.EqualValues(t, scopeAbstractUnix|scopeSignal, rs.scope)
	w.netDeny = true
	rs = buildRuleset(w, 6, "")
	assert.EqualValues(t, netBindTCP|netConnectTCP, rs.net, "handling with no rule is how the denial works")
	rs = buildRuleset(w, 3, "")
	assert.Zero(t, rs.net, "below abi 4 there is no net right; execWall refuses before this")
	assert.Zero(t, rs.scope)
}

func TestRulesetNetAllowPorts(t *testing.T) {
	t.Parallel()
	w := testWall()
	w.netDeny, w.netPorts = true, []uint16{11434}
	assert.Equal(t, []uint16{11434}, buildRuleset(w, 6, "").connectPorts)
	assert.Empty(t, buildRuleset(w, 3, "").connectPorts)
}

// TestRulesetExec: under --exec only the named files carry execute; every directory grant is read or written without.
func TestRulesetExec(t *testing.T) {
	t.Parallel()
	w := testWall()
	w.execs = []string{"/opt/grok/grok", "/usr/lib/ld-linux.so.2"}
	rs := buildRuleset(w, 6, "")
	for _, p := range []string{"/usr", "/etc", "/r/one", "/w/job", "/dev/shm"} {
		r, ok := find(rs, p)
		require.True(t, ok, p)
		assert.Zero(t, r.mask&fsExecute, "%s is not run from", p)
	}
	r, _ := find(rs, "/w/job")
	assert.Equal(t, rs.fs&^fsExecute, r.mask, "a write keeps every other right")
	for _, f := range w.execs {
		r, ok := find(rs, f)
		require.True(t, ok, f)
		assert.EqualValues(t, fsExecute|fsReadFile, r.mask)
		assert.True(t, r.must)
	}
	r, _ = find(buildRuleset(testWall(), 6, ""), "/usr")
	assert.NotZero(t, r.mask&fsExecute, "without --exec the roots run as before")
}

// TestRulesetNetTCP: --net-tcp handles TCP bind and connect and grants its ports to connect; ephemeral grants a bind to
// port 0 and a connect to the host's range.
func TestRulesetNetTCP(t *testing.T) {
	t.Parallel()
	w := testWall()
	w.netTCP = []uint16{443}
	rs := buildRuleset(w, 6, "")
	assert.EqualValues(t, netBindTCP|netConnectTCP, rs.net)
	assert.Equal(t, []uint16{443}, rs.connectPorts)
	assert.Empty(t, rs.bindPorts, "no TCP bind")
	w.netEphemeral, w.ephemeralLow, w.ephemeralHigh = true, 40000, 40002
	rs = buildRuleset(w, 6, "")
	assert.Equal(t, []uint16{443, 40000, 40001, 40002}, rs.connectPorts)
	assert.Equal(t, []uint16{0}, rs.bindPorts)
	assert.Zero(t, buildRuleset(w, 3, "").net, "below abi 4 there is no net right; planLinux refuses")
	_, bad := planLinux(w, linuxHost{landlock: true, abi: 6, seccomp: true})
	assert.Equal(t, []string{"net_unenforceable"}, reasons(bad), "ephemeral with no range read is refused")
	p, bad := planLinux(w, linuxHost{landlock: true, abi: 6, seccomp: true, ephemeralLow: 50000, ephemeralHigh: 50001})
	require.Empty(t, bad)
	assert.Equal(t, []uint16{443, 50000, 50001}, p.rs.connectPorts, "the host's range, not the wall's")
	_, bad = planLinux(&wall{netTCP: []uint16{443}}, linuxHost{landlock: true, abi: 6, seccomp: true})
	assert.Empty(t, bad)
}

// TestRulesetShmNoExecute: /dev/shm must never receive fsExecute (in addition to no fsReadDir).
func TestRulesetShmNoExecute(t *testing.T) {
	t.Parallel()
	rs := buildRuleset(testWall(), 6, "")
	r, ok := find(rs, "/dev/shm")
	require.True(t, ok)
	assert.Equal(t, rs.fs&^(fsReadDir|fsExecute), r.mask, "/dev/shm must be non-executable and non-listable")
	assert.Zero(t, r.mask&fsExecute, "/dev/shm must not grant fsExecute")
}

// TestRulesetResolverFileNarrowedAndNetDeny: a resolved /etc/resolv.conf path (e.g. /run/resolv.conf)
// must grant fsReadFile on the file alone (never readMask on /run), and be omitted under --net-deny.
func TestRulesetResolverFileNarrowedAndNetDeny(t *testing.T) {
	t.Parallel()
	rs := buildRuleset(testWall(), 6, "/run/resolv.conf")
	_, hasRun := find(rs, "/run")
	assert.False(t, hasRun, "must never grant parent directory /run")
	r, ok := find(rs, "/run/resolv.conf")
	require.True(t, ok)
	assert.EqualValues(t, fsReadFile, r.mask, "resolver config must be fsReadFile only")

	w := testWall()
	w.netDeny = true
	rsDenied := buildRuleset(w, 6, "/run/resolv.conf")
	_, ok = find(rsDenied, "/run/resolv.conf")
	assert.False(t, ok, "resolver config must be omitted under --net-deny")
}
