package main

import (
	"fmt"
	"net"
	"slices"
	"strconv"
	"strings"
)

// --net-allow reopens, under --net-deny, TCP connect to one loopback host:port pair.
// The pair is what the command named, and the wall grants nothing wider than the
// kernel can tell apart:
//
//   - macOS: sandbox-exec names the family and the port, and as a host takes only "*"
//     or "localhost". 127.0.0.1:P is (remote tcp4 "localhost:P"), [::1]:P is (remote
//     tcp6 "localhost:P"), localhost:P is (remote tcp "localhost:P"). Its localhost is
//     every address of this machine, so the port also opens on the machine's own
//     addresses of that family (measured on macOS 27: 127.0.0.1:P reached P on the
//     LAN and tailnet addresses, not on ::1, and not on 127.0.0.2). That is macOS's
//     one widening, and it never reaches another machine. Another port, the other
//     family, another loopback address (127.0.0.2), UDP: refused.
//   - Linux: Landlock checks a TCP connect by port alone, so on its own an allowed port
//     would open on every address, remote hosts included. The command therefore runs in
//     a network namespace of its own, lo alone, where nova-sandbox listens on each named
//     pair and relays it to the same address and port outside (netns.go); Landlock still
//     names the ports, and UDP, listen, accept and TCP Fast Open stay refused by seccomp
//     (bpf.go). A kernel that will not make the namespace refuses --net-allow.
//
// So a host is one of localhost, 127.0.0.1 or [::1]: the only loopback names both
// kernels can hold to. A wildcard, a range or a list is refused, as is port 0, which
// names no port.

// loopFamily is which loopback addresses a pair names.
type loopFamily uint8

const (
	loopV4   loopFamily        = 1 << iota // 127.0.0.1
	loopV6                                 // ::1
	loopBoth = loopV4 | loopV6             // localhost
)

// loopbackPort is one --net-allow pair as parsed.
type loopbackPort struct {
	family loopFamily
	port   uint16
}

const netAllowHosts = "the host is one of localhost, 127.0.0.1 or [::1]"

// parseNetAllow reads one --net-allow value, or says why it is refused.
func parseNetAllow(hp string) (loopbackPort, error) {
	bad := func(format string, a ...any) (loopbackPort, error) {
		return loopbackPort{}, fmt.Errorf("--net-allow %s: "+format, append([]any{quoteCapped(hp)}, a...)...)
	}
	i := strings.LastIndexByte(hp, ':')
	if i < 0 {
		return bad("wants host:port; %s", netAllowHosts)
	}
	host, port := hp[:i], hp[i+1:]
	switch {
	case strings.HasPrefix(host, "[") && strings.HasSuffix(host, "]"):
		host = host[1 : len(host)-1]
		if strings.ContainsAny(host, "[]") {
			return bad("wants host:port; %s", netAllowHosts)
		}
		// Brackets hold an IPv6 address and nothing else: [localhost] and [127.0.0.1] are not spellings of a host.
		if !strings.Contains(host, ":") {
			return bad("brackets hold an IPv6 address only, as [::1]:port; %s", netAllowHosts)
		}
	case strings.ContainsAny(host, "[]"):
		return bad("wants host:port; %s", netAllowHosts)
	case strings.Contains(host, ":"):
		if ip := net.ParseIP(host); ip != nil && ip.To4() == nil {
			return bad("write an IPv6 host in brackets, as [::1]:port")
		}
		return bad("wants host:port with one port; %s", netAllowHosts)
	}
	var fam loopFamily
	switch {
	case host == "":
		return bad("names no host; %s", netAllowHosts)
	case strings.Contains(host, "*"):
		return bad("a wildcard host is refused; %s", netAllowHosts)
	case asciiLower(host) == "localhost": // ASCII only: Unicode folding would take U+017F for s
		fam = loopBoth
	default:
		ip := net.ParseIP(host)
		switch {
		case ip == nil || !ip.IsLoopback():
			return bad("%s is not loopback; %s", quoteCapped(host), netAllowHosts)
		case strings.Contains(host, ":") && ip.Equal(net.IPv6loopback):
			fam = loopV6
		case !strings.Contains(host, ":") && ip.Equal(net.IPv4(127, 0, 0, 1)):
			fam = loopV4
		default:
			return bad("%s is loopback, but only 127.0.0.1 and ::1 can be named (macOS's wall names no other loopback address); %s", host, netAllowHosts)
		}
	}
	n, err := parsePort(port)
	if err != "" {
		return bad("%s", err)
	}
	return loopbackPort{fam, n}, nil
}

// parsePort reads a port as written: decimal digits, 1-65535, no sign or leading zero.
func parsePort(p string) (uint16, string) {
	switch {
	case p == "":
		return 0, "names no port; give one port, 1-65535"
	case p[0] == '+' || p[0] == '-':
		return 0, "a port takes no sign; give one port, 1-65535"
	case strings.Contains(p, "*"):
		return 0, "a wildcard port is refused; name each port, 1-65535"
	case strings.Contains(p, "-"):
		return 0, "a port range is refused; name each port, 1-65535, with its own --net-allow"
	case strings.Contains(p, ","):
		return 0, "names one port; give each its own --net-allow"
	case strings.Trim(p, "0123456789") != "":
		return 0, fmt.Sprintf("port %s is not a decimal number, 1-65535", quoteCapped(p))
	case p == "0" || strings.Trim(p, "0") == "":
		return 0, "port 0 names no port (the kernel would pick one); give one port, 1-65535"
	case p[0] == '0':
		return 0, fmt.Sprintf("port %s has a leading zero; write it as the number alone, 1-65535", quoteCapped(p))
	}
	n, err := strconv.ParseUint(p, 10, 16)
	if err != nil {
		return 0, fmt.Sprintf("port %s is out of range 1-65535", quoteCapped(p))
	}
	return uint16(n), ""
}

// asciiLower lowers A-Z and leaves every other byte as it is.
func asciiLower(s string) string {
	b := []byte(s)
	for i, c := range b {
		if 'A' <= c && c <= 'Z' {
			b[i] = c + 'a' - 'A'
		}
	}
	return string(b)
}

// quoteCapped quotes s for a refusal, cut to its first 64 bytes with its length said: a
// refusal is one line, never an echo of a 100 KB argument.
func quoteCapped(s string) string {
	const limit = 64
	if len(s) <= limit {
		return strconv.Quote(s)
	}
	return fmt.Sprintf("%s... (%d bytes)", strconv.Quote(s[:limit]), len(s))
}

// addLoopback adds a pair to the wall's list: a port already named gains the family,
// so a repeat adds nothing and 127.0.0.1:P with [::1]:P is localhost:P.
func addLoopback(list []loopbackPort, lp loopbackPort) []loopbackPort {
	for i := range list {
		if list[i].port == lp.port {
			list[i].family |= lp.family
			return list
		}
	}
	return append(list, lp)
}

// linuxConnectPorts is what Landlock is given: each named port, once, in order.
func linuxConnectPorts(list []loopbackPort) []uint16 {
	var out []uint16
	for _, lp := range list {
		if !slices.Contains(out, lp.port) {
			out = append(out, lp.port)
		}
	}
	return out
}

// darwinNetAllow is the profile's rule for each pair: TCP to that loopback family and
// port. sandbox-exec takes only "*" or "localhost" as a host; the filter's family
// (tcp4, tcp6, tcp) is what tells 127.0.0.1 from ::1.
func darwinNetAllow(list []loopbackPort) []string {
	var out []string
	for _, lp := range list {
		filter := map[loopFamily]string{loopV4: "tcp4", loopV6: "tcp6", loopBoth: "tcp"}[lp.family]
		out = append(out, fmt.Sprintf(`(allow network-outbound (remote %s "localhost:%d"))`, filter, lp.port))
	}
	return out
}
