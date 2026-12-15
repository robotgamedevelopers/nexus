package main

import (
	"debug/elf"
	"os"
	"path/filepath"
	"slices"
	"strconv"
)

// The three Linux-only flags a program that must run whole inside the wall needs (nexus runs Grok and Antigravity so,
// docs/policy.md "The process wall"), each the Linux form of what their macOS profiles say:
//
//   - --exec <file>: only the named files run (and the ELF interpreter each names); the system roots, every --read and
//     every --write are read without execute. macOS: process-exec of the program's own literal only.
//   - --net-tcp <port>: TCP connects to these ports only, on any host, and no TCP bind or listen; UDP stays open, so
//     the resolver works. macOS: (remote tcp "*:443"). Landlock filters TCP by port only, so no host can be named.
//     --net-tcp ephemeral adds a listener of the program's own on an ephemeral port (bind to port 0, listen, accept)
//     and connects to the kernel's ephemeral range: Antigravity's language server listens on 127.0.0.1:0 and the
//     program connects to it. macOS: (local tcp "localhost:*") and (remote tcp "localhost:*"). The range is reachable
//     on any host too, which macOS does not allow; ports below it (ssh, databases, local servers) are not.
//   - --dial-fd <n>: the caller's unix stream socket n is kept, as the command's descriptor 3, and `nova-sandbox dial`
//     inside the wall reaches the caller through it: it sends the caller one end of a fresh socketpair and relays its
//     stdin and stdout over the other. Linux closes every unix socket, so this is the one way to the caller's service.
//     macOS: (allow network-outbound (literal SOCKET)).
//
// On macOS each is refused: the caller's own profile says the same.

// dialChildFd is where the command has the --dial-fd socket.
const dialChildFd = 3

func buildLinuxOnly(s spec, goos string, w *wall) (bad []refusal) {
	only := func(flag string) refusal {
		return refuse("bad_"+flag[2:], "%s is Linux only; on macOS the caller's sandbox-exec profile names the same", flag)
	}
	if goos == "darwin" {
		if len(s.execs) > 0 {
			bad = append(bad, only("--exec"))
		}
		if len(s.netTCP) > 0 {
			bad = append(bad, refuse("bad_net", "--net-tcp is Linux only; on macOS the caller's sandbox-exec profile names the same"))
		}
		if s.dialFd != "" {
			bad = append(bad, refuse("bad_dial", "--dial-fd is Linux only; on macOS a unix socket inside a --write is reachable"))
		}
		return bad
	}
	for _, raw := range s.execs {
		got, interp, rf := resolveExec(raw)
		if rf != nil {
			bad = append(bad, *rf)
			continue
		}
		for _, f := range []string{got, interp} {
			if f != "" && !slices.Contains(w.execs, f) {
				w.execs = append(w.execs, f)
			}
		}
	}
	if len(s.netTCP) > 0 && s.netDeny {
		bad = append(bad, refuse("bad_net", "--net-tcp opens TCP ports on any host and --net-deny closes the network; name one"))
	}
	for _, p := range s.netTCP {
		if p == "ephemeral" {
			w.netEphemeral = true
			continue
		}
		n, err := strconv.ParseUint(p, 10, 16)
		if err != nil || n == 0 {
			bad = append(bad, refuse("bad_net", "--net-tcp wants a port from 1 to 65535, or ephemeral, and got %s", p))
			continue
		}
		if !slices.Contains(w.netTCP, uint16(n)) {
			w.netTCP = append(w.netTCP, uint16(n))
		}
	}
	if s.dialFd != "" {
		n, err := strconv.Atoi(s.dialFd)
		if err != nil || n <= 2 {
			bad = append(bad, refuse("bad_dial", "--dial-fd wants a descriptor number above 2 and got %s", s.dialFd))
		} else {
			w.dialFd = n
		}
	}
	return bad
}

// resolveExec checks one --exec: an absolute path to an existing executable regular file. It returns the file
// symlink-free and the ELF interpreter it names, symlink-free ("" for a static program or a script).
func resolveExec(raw string) (file, interp string, _ *refusal) {
	fail := func(format string, a ...any) (string, string, *refusal) {
		r := refuse("bad_exec", "--exec "+format, a...)
		return "", "", &r
	}
	if !filepath.IsAbs(raw) {
		return fail("%q is not an absolute path", raw)
	}
	got, err := filepath.EvalSymlinks(raw)
	if err != nil {
		return fail("%s does not exist", raw)
	}
	fi, err := os.Stat(got)
	if err != nil || !fi.Mode().IsRegular() || fi.Mode().Perm()&0o111 == 0 {
		return fail("%s is not an executable file", got)
	}
	if m := badPath("", got); m != "" {
		return fail("%s %s", got, m)
	}
	interp, err = elfInterpreter(got)
	if err != nil {
		return fail("%s names an interpreter that cannot be read: %v", got, err)
	}
	return got, interp, nil
}

// elfInterpreter is the PT_INTERP a dynamic ELF program names, resolved ("" for a static program or a file that is not
// ELF). The kernel opens it for execute when the program runs, so it must be granted beside the program.
func elfInterpreter(path string) (string, error) {
	f, err := elf.Open(path)
	if err != nil {
		return "", nil // not ELF: a script's #! interpreter is the caller's to name
	}
	defer f.Close()
	for _, p := range f.Progs {
		if p.Type != elf.PT_INTERP {
			continue
		}
		b := make([]byte, p.Filesz)
		if _, err := p.ReadAt(b, 0); err != nil {
			return "", err
		}
		if i := slices.Index(b, 0); i >= 0 {
			b = b[:i]
		}
		return filepath.EvalSymlinks(string(b))
	}
	return "", nil
}

// withDialFd is args with --dial-fd's value replaced by n: the descriptor the child has it as.
func withDialFd(args []string, n int) []string {
	out := slices.Clone(args)
	for i := 0; i+1 < len(out) && out[i] != "--"; i++ {
		if out[i] == "--dial-fd" {
			out[i+1] = strconv.Itoa(n)
			break
		}
	}
	return out
}
