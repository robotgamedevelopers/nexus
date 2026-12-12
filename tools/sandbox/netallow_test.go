package main

import (
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// --net-allow names loopback host:port pairs and nothing wider. These are unit tests: the
// flags are parsed and the rules generated, and nothing is run, dialled or listened on
// (functional_netallow_test.go runs the wall against real loopback listeners).

// netAllowRefusal builds a --net-deny wall with one --net-allow and returns the one
// bad_net refusal's text, or "" when the entry was taken.
func netAllowRefusal(t *testing.T, goos, entry string) string {
	t.Helper()
	w, bad := build(spec{netDeny: true, netAllow: []string{entry}, argv: []string{"/bin/sh"}}, goos)
	if len(bad) == 0 {
		require.NotNil(t, w)
		return ""
	}
	require.Len(t, bad, 1, entry)
	assert.Equal(t, "bad_net", bad[0].reason, entry)
	return bad[0].text
}

func TestNetAllowRefusesWhatItCannotName(t *testing.T) {
	t.Parallel()
	cases := []struct{ entry, says string }{
		{"example.com:80", "not loopback"},
		{"10.0.0.1:80", "not loopback"},
		{"0.0.0.0:80", "not loopback"},
		{"[::]:80", "not loopback"},
		{"127.0.0.2:80", "127.0.0.1"},          // loopback, but macOS can name only 127.0.0.1 and ::1
		{"[::ffff:127.0.0.1]:80", "127.0.0.1"}, // an IPv4 address in IPv6 form
		{"[::1%lo0]:80", "not loopback"},       // a zone
		{"::1:80", "brackets"},                 // IPv6 without brackets
		{"localhost", "host:port"},             // no port
		{"localhost:", "port"},                 // empty port
		{":80", "no host"},                     // empty host
		{"*:80", "wildcard"},                   // any host
		{"localhost:*", "wildcard"},            // any port
		{"localhost:0", "port 0"},              // port 0 is no port: the kernel picks one
		{"localhost:65536", "1-65535"},         // out of range
		{"localhost:99999999999", "1-65535"},   // far out of range
		{"localhost:8000-8100", "range"},       // a range
		{"localhost:80,81", "one port"},        // a list
		{"localhost:080", "leading zero"},      // read as 80, but not as written
		{"localhost:+80", "decimal"},           // a sign
		{"localhost:http", "decimal"},          // a service name
		{"127.0.0.1:80:81", "host:port"},       // too many colons
		{"", "host:port"},                      // empty
	}
	for _, c := range cases {
		for _, goos := range []string{"linux", "darwin"} {
			got := netAllowRefusal(t, goos, c.entry)
			assert.Contains(t, got, c.says, "%s on %s", c.entry, goos)
			assert.Contains(t, got, "--net-allow", "the refusal names the flag: %s", c.entry)
		}
	}
	for _, ok := range []string{"localhost:80", "LocalHost:80", "127.0.0.1:1", "[::1]:65535", "[0:0:0:0:0:0:0:1]:8080"} {
		assert.Empty(t, netAllowRefusal(t, "linux", ok), ok)
		assert.Empty(t, netAllowRefusal(t, "darwin", ok), ok)
	}
}

// darwinNetLines is the network-outbound allows the macOS profile holds for entries.
func darwinNetLines(t *testing.T, entries ...string) []string {
	t.Helper()
	w, bad := build(spec{netDeny: true, netAllow: entries, argv: []string{"/bin/sh"}}, "darwin")
	require.Empty(t, bad)
	text, _, err := darwinProfile(w)
	require.NoError(t, err)
	var out []string
	for _, l := range lines(text) {
		if strings.Contains(l, "network-outbound") && strings.Contains(l, "remote") {
			out = append(out, l)
		}
	}
	return out
}

// On macOS each pair is its own rule: 127.0.0.1 is IPv4 loopback alone, [::1] IPv6
// loopback alone, localhost both; TCP only, as on Linux, and never another port.
func TestDarwinNetAllowNamesTheFamily(t *testing.T) {
	t.Parallel()
	assert.Equal(t, []string{`(allow network-outbound (remote tcp4 "localhost:5432"))`}, darwinNetLines(t, "127.0.0.1:5432"))
	assert.Equal(t, []string{`(allow network-outbound (remote tcp6 "localhost:5432"))`}, darwinNetLines(t, "[::1]:5432"))
	assert.Equal(t, []string{`(allow network-outbound (remote tcp "localhost:5432"))`}, darwinNetLines(t, "localhost:5432"))
	assert.Equal(t, []string{
		`(allow network-outbound (remote tcp4 "localhost:80"))`,
		`(allow network-outbound (remote tcp6 "localhost:443"))`,
	}, darwinNetLines(t, "127.0.0.1:80", "[::1]:443", "127.0.0.1:80"), "a repeat adds nothing")
	assert.Equal(t, []string{`(allow network-outbound (remote tcp "localhost:80"))`},
		darwinNetLines(t, "127.0.0.1:80", "[::1]:80"), "both families of one port are localhost")
	assert.Empty(t, darwinNetLines(t), "no --net-allow, no outbound rule")
}

// On Linux Landlock names a TCP port and no address: every allowed port, once, and
// nothing else. That the port then opens on every address is the one widening.
func TestLinuxNetAllowPorts(t *testing.T) {
	t.Parallel()
	w, bad := build(spec{netDeny: true, netAllow: []string{"127.0.0.1:80", "[::1]:80", "localhost:443", "[::1]:8443"},
		argv: []string{"/bin/sh"}}, "linux")
	require.Empty(t, bad)
	rs := buildRuleset(w, 6, "")
	assert.Equal(t, []uint16{80, 443, 8443}, rs.connectPorts)
	assert.Empty(t, rs.bindPorts, "an allowed port is connect only, never bind")
	assert.EqualValues(t, netBindTCP|netConnectTCP, rs.net)
	assert.Equal(t, filterOpts{net: netTCPOnly}, filterOptsOf(w), "UDP, listen, accept and Fast Open stay closed")
}

// TestParseNetAllow: what each accepted spelling names, family and port.
func TestParseNetAllow(t *testing.T) {
	t.Parallel()
	for entry, want := range map[string]loopbackPort{
		"localhost:1":            {loopBoth, 1},
		"LOCALHOST:65535":        {loopBoth, 65535},
		"127.0.0.1:5432":         {loopV4, 5432},
		"[::1]:5432":             {loopV6, 5432},
		"[0:0:0:0:0:0:0:1]:8080": {loopV6, 8080},
	} {
		got, err := parseNetAllow(entry)
		require.NoError(t, err, entry)
		assert.Equal(t, want, got, entry)
	}
	var list []loopbackPort
	for _, e := range []loopbackPort{{loopV4, 80}, {loopV4, 80}, {loopV6, 443}, {loopV6, 80}} {
		list = addLoopback(list, e)
	}
	assert.Equal(t, []loopbackPort{{loopBoth, 80}, {loopV6, 443}}, list, "a port named twice is one pair, its families joined")
	assert.Equal(t, []uint16{80, 443}, linuxConnectPorts(list))
	assert.Empty(t, linuxConnectPorts(nil), "no --net-allow, no connect port")
}

// TestNetAllowFollowups: review findings on #1887. Hosts compare as ASCII only (Unicode
// case folding takes U+017F as s); brackets hold an IPv6 address and nothing else; a
// signed port is named a sign; a refusal quotes a bounded part of what it was given.
func TestNetAllowFollowups(t *testing.T) {
	t.Parallel()
	cases := []struct{ entry, says string }{
		{"localhoſt:80", "not loopback"},  // ſ folds to s under Unicode rules
		{"LOCALHOſT:80", "not loopback"},  // and so does its upper-case spelling
		{"Klocalhost:80", "not loopback"}, // the Kelvin sign folds to k
		{"[localhost]:80", "brackets"},    // a name in brackets
		{"[127.0.0.1]:80", "brackets"},    // an IPv4 address in brackets
		{"localhost:-80", "sign"},         // a sign, not a range
		{"localhost:+80", "sign"},         // a sign
	}
	for _, c := range cases {
		for _, goos := range []string{"linux", "darwin"} {
			got := netAllowRefusal(t, goos, c.entry)
			assert.Contains(t, got, c.says, "%q on %s", c.entry, goos)
		}
	}
	for _, long := range []string{
		strings.Repeat("a", 100_000) + ":80",
		"localhost:" + strings.Repeat("9", 100_000),
		"[" + strings.Repeat("1", 100_000) + "]:80",
		"localhost:" + strings.Repeat("x", 100_000),
		strings.Repeat("::", 50_000) + ":80",
	} {
		got := netAllowRefusal(t, "linux", long)
		assert.NotEmpty(t, got)
		assert.Less(t, len(got), 600, "a refusal quotes a bounded part of a %d-byte value", len(long))
		assert.Contains(t, got, "bytes", "a cut value says how long it was")
	}
}
