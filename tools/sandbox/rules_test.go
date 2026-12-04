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
	assert.Equal(t, rs.fs&^fsReadDir, r.mask, "/dev/shm is writable by name")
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
	r, ok := find(buildRuleset(testWall(), 6, "/mnt/wsl"), "/mnt/wsl")
	require.True(t, ok)
	assert.EqualValues(t, readMask, r.mask)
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

// TestRulesetNoSSH: on an open network --no-ssh handles connect alone and grants back every port but 22; bind stays
// unhandled. Under --net-deny nothing changes (port 22 is closed with the rest), and planLinux refuses an abi with
// no net rules rather than run with port 22 open.
func TestRulesetNoSSH(t *testing.T) {
	t.Parallel()
	w := testWall()
	w.noSSH = true
	rs := buildRuleset(w, 6, "")
	assert.EqualValues(t, netConnectTCP, rs.net, "connect handled, bind not")
	assert.Len(t, rs.connectPorts, 65534)
	assert.NotContains(t, rs.connectPorts, uint16(22))
	assert.NotContains(t, rs.connectPorts, uint16(0))
	assert.Contains(t, rs.connectPorts, uint16(21))
	assert.Contains(t, rs.connectPorts, uint16(23))
	assert.Contains(t, rs.connectPorts, uint16(65535))
	w.netDeny = true
	rs = buildRuleset(w, 6, "")
	assert.EqualValues(t, netBindTCP|netConnectTCP, rs.net)
	assert.Empty(t, rs.connectPorts)
	w.netDeny = false
	_, bad := planLinux(w, linuxHost{landlock: true, abi: 3, seccomp: true})
	assert.Contains(t, reasons(bad), "ssh_unenforceable")
	_, bad = planLinux(w, linuxHost{landlock: true, abi: 6, seccomp: false})
	assert.Contains(t, reasons(bad), "ssh_unenforceable")
	p, bad := planLinux(w, linuxHost{landlock: true, abi: 6, seccomp: true})
	require.Empty(t, bad)
	assert.Equal(t, filterOpts{noSSH: true}, p.filter)
}

