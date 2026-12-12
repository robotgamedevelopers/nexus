// Command nova-sandbox runs one command inside a wall the kernel enforces: the
// directories you name are readable or writable and everything else on disk is denied
// (sandbox-exec on macOS, Landlock and a seccomp filter on Linux).
package main

import (
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"slices"
	"strings"
)

const runFlags = `  --read <dir>          readable and executable, recursively. Repeatable.
  --write <dir>         readable, writable and executable, recursively. Repeatable.
                        macOS: a unix socket inside it is reachable, unless the
                        environment names an outer wall (NEXUS_WALL_READ and
                        NEXUS_WALL_WRITE, which every grant must then resolve inside):
                        then no unix socket is, as on Linux.
  --deny <dir>          never readable, writable or executable, even inside a --read
                        or --write; a --read or --write inside it is refused. It need
                        not exist. macOS: denied in the profile. Linux cannot take a
                        directory out of a grant, so a --deny inside any grant or
                        system root refuses the start (exit 125). Repeatable.
  --deny-write <dir>    never writable, even inside a --write (keeps read access where
                        granted). It need not exist. macOS: denied file-write* in the
                        profile. Linux cannot take a directory out of a --write grant
                        (refuses exit 125). Repeatable.
  --deny-sockets <dir>  no unix socket inside it is reachable, even inside a --write;
                        its files keep their grant. For a directory others share, such
                        as /tmp, where tmux's and the ssh agent's sockets are. It need
                        not exist. Linux reaches no unix socket anyway: nothing to add.
                        Repeatable.
  --net-deny            the network is closed, or the wall refuses to start. Linux: no
                        socket but netlink-route (no TCP, UDP or raw); DNS works only
                        from /etc/hosts. macOS: no outbound IP and no DNS socket.
                        Without it nothing is promised about the network. Linux closes
                        unix sockets with or without it: only a connected stream pair
                        (socketpair) can be made, so /dev/log, NSS sockets, agents and
                        local daemons fail.
  --net-allow <h:port>  under --net-deny, reopen TCP connect to one loopback pair. The host
                        is localhost (both), 127.0.0.1 or [::1]; the port 1-65535. A
                        wildcard, a range, a list, port 0 or any other host is refused.
                        Linux: the command runs in a network namespace of its own, lo
                        alone, and nova-sandbox relays each named pair to the same
                        address and port outside; nothing else leaves, and listen, accept
                        and TCP Fast Open stay refused. A kernel that refuses this program
                        a user namespace (Ubuntu's AppArmor restriction, with no profile
                        allowing it userns) refuses --net-allow, exit 125; check says
                        which. macOS: that port on the loopback address and on the
                        machine's own addresses of that family (sandbox-exec's localhost
                        is every local address, never a remote one). UDP stays closed.
                        Repeatable.
  --gpu                 macOS: open the Metal and IOSurface IOKit clients and the
                        MTLCompiler, CoreMedia videoencoder and videodecoder services.
  --env <name>          pass NAME from the environment, never as an argument. Repeatable. PATH, HOME, LANG, TERM pass without it; unset is refused.
  --exec <file>         Linux: only these files run, and the ELF interpreter each names;
                        the system roots, --read and --write are read without execute. The
                        command must be one of them. Repeatable.
  --net-tcp <port>      Linux: TCP connects only to this port, on any host (the kernel
                        filters TCP by port only); no TCP bind, listen or accept, and no
                        TCP Fast Open. UDP stays open, so the resolver works. Not with
                        --net-deny. Repeatable.
  --dial-fd <n>         Linux: keep the caller's unix stream socket n open, as the
                        command's descriptor 3. Inside the wall, nova-sandbox dial reaches
                        the caller through it (nova-sandbox help dial).
`

const usage = `nova-sandbox: run one command inside a kernel-enforced wall.

  nova-sandbox [--read <dir>]... [--write <dir>]... [--deny <dir>]... [--deny-sockets <dir>]... [--net-deny [--net-allow <host:port>]... | --net-tcp <port>...] [--exec <file>]... [--dial-fd <n>] [--gpu] [--env <name>]... -- <cmd> <args...>
  nova-sandbox check
  nova-sandbox probe
  nova-sandbox dial
  nova-sandbox help [<verb>]

` + runFlags + `
Beyond the system roots, only what you name is reachable. Every path must be absolute,
exist and be a directory. A missing --write names mkdir -p of that path. The command
must lie under a system root, a --read or a --write; it runs with argv[0] exactly as you
give it. cd into a directory the wall grants. A working directory outside the system roots
and every grant is refused (exit 125, not 2): cd <granted dir> or add --read <cwd>.
Before the command starts, and when that directory is refused, stderr gets one line:
WALL grants=none net=open, or WALL with the read and write paths and net=open or net=denied.
If a signal kills the command, nova-sandbox prints command killed by signal N and exits 128+N.
Point HOME and TMPDIR inside a --write. Pass TMPDIR with --env; PATH, HOME, LANG and TERM
are kept, and an unset --env name is refused.
Linux needs Landlock abi 6 (kernel 6.12) or newer, which keeps signals inside the wall;
below it every run is refused. /opt is not a system root there (--read what you need in
it), /dev gives only null, tty, zero, full, random and urandom, and /dev/shm is writable
by name but never listed.

check   says which backend this machine has and whether it works.
probe   proves the wall on this machine by running it.
Run nova-sandbox <verb> -h for a verb's own usage.

Exit: the command's own status; 2 the invocation is malformed (one line on stderr);
125 the wall refused to start on this machine (SANDBOX REFUSED lines on stderr say
why); 126 the command is not executable; 127 it is on no PATH entry.
`

const checkUsage = `nova-sandbox check: say which backend this machine has and whether it works.

  nova-sandbox check

On stdout: CHECK OK backend=<b> abi=<n> net=enforceable|unavailable note=<text> and a line
next: nova-sandbox probe, or CHECK FAILED backend=<b> abi=<n> reason=<text>. It applies nothing to a command.
net=unavailable means --net-deny will be refused here.

Exit: 0 CHECK OK; 1 CHECK FAILED; 2 the invocation is malformed.
`

const probeUsage = `nova-sandbox probe: prove the wall on this machine by running it.

  nova-sandbox probe

It walls children of this binary in a scratch directory and prints one line per step,
PROBE STEP name=<step> expect=allow|deny got=<what happened>, then PROBE OK or
PROBE FAILED. The steps are listed in the Reference section of cmd/nova-sandbox/README.md.

Exit: 0 PROBE OK; 1 PROBE FAILED; 2 the invocation is malformed.
`

const dialUsage = `nova-sandbox dial: reach the caller of the wall this runs in, over --dial-fd.

  nova-sandbox dial

Run inside a wall started with --dial-fd: it makes a unix socketpair, sends one end to
the caller over descriptor 3 (one byte carrying it), and relays its stdin to the other
end and that end to its stdout, until both are done. Each dial is a connection of its
own. A stdio MCP server's command, for a program the wall holds.

Exit: 0 both directions ended; 1 descriptor 3 is not a unix stream socket, or the send
failed; 2 the invocation is malformed.
`

var verbUsage = map[string]string{"check": checkUsage, "probe": probeUsage, "dial": dialUsage}

func main() {
	os.Exit(run(os.Args[1:], os.Stdout, os.Stderr, os.Environ()))
}

func isHelp(a string) bool { return a == "-h" || a == "--help" }

// malformed prints the one refusal line for a malformed invocation of verb
// ("" is the run form) and returns 2.
func malformed(stderr io.Writer, verb string, what ...string) int {
	tool := "nova-sandbox"
	if verb != "" {
		tool += " " + verb
	}
	fmt.Fprintf(stderr, "%s: %s; run: %s -h\n", tool, strings.ReplaceAll(strings.Join(what, ". "), "\n", " "), tool)
	return 2
}

func run(args []string, stdout, stderr io.Writer, env []string) int {
	if len(args) == 0 { // a bare run is a request for help, as for every tool
		fmt.Fprint(stdout, usage)
		return 0
	}
	switch v := args[0]; v {
	case "help":
		switch {
		case len(args) == 1 || (len(args) == 2 && isHelp(args[1])):
			fmt.Fprint(stdout, usage)
		case len(args) == 2 && verbUsage[args[1]] != "":
			fmt.Fprint(stdout, verbUsage[args[1]])
		default:
			return malformed(stderr, "help", fmt.Sprintf("no help for %q; the verbs are check probe dial", strings.Join(args[1:], " ")))
		}
		return 0
	case "-h", "--help":
		fmt.Fprint(stdout, usage)
		return 0
	case "check", "probe", "dial":
		if len(args) > 1 {
			if len(args) == 2 && isHelp(args[1]) {
				fmt.Fprint(stdout, verbUsage[v])
				return 0
			}
			return malformed(stderr, v, fmt.Sprintf("%s takes no flags or arguments and got %s", v, args[1]))
		}
		switch v {
		case "check":
			return check(stdout)
		case "dial":
			return dial(os.Stdin, stdout, stderr)
		}
		return probe(stdout, passedEnv(env, nil))
	case clientVerb: // hidden: the probe's act inside the wall
		return probeClient(args[1:])
	case applyVerb: // hidden child: exec in place. The parent waits so a signal can be reported.
		return launch(args[1:], stderr, env, false)
	}
	if !strings.HasPrefix(args[0], "-") {
		return malformed(stderr, "", fmt.Sprintf("unknown verb %s; the verbs are check probe dial help (see nova-sandbox help), or flags then -- <cmd>", args[0]))
	}
	if slices.ContainsFunc(beforeDashes(args), isHelp) {
		fmt.Fprint(stdout, usage)
		return 0
	}
	return launch(args, stderr, env, true)
}

// applyVerb is the hidden child. A parent has to remain so a killed command can be
// reported; the child still execs in place, and it must not wait or it would loop.
const applyVerb = "wall-apply"

// launch checks a run. The parent (wait) prints one WALL line and stays up for the
// command. The child applies the wall and execs. A malformed invocation stays one line
// and does not get a WALL line; a cwd refusal does, so a silent open network is visible.
func launch(args []string, stderr io.Writer, env []string, wait bool) int {
	w, pass, bad := parseAndBuild(args, env)
	bad = append(bad, missingEnv(env, pass)...)
	if w != nil {
		bad = append(bad, cwdRefusal(w)...)
	}
	badUse := malformedUse(bad)
	if wait && w != nil && !badUse {
		fmt.Fprintln(stderr, wallLine(w))
	}
	if len(bad) > 0 {
		return report(stderr, "", bad)
	}
	kept := passedEnv(env, pass)
	if !wait {
		return report(stderr, "", execWall(w, kept))
	}
	// The --dial-fd socket goes to the child as its descriptor 3, and the child is told so.
	var extra []*os.File
	if w.dialFd > 0 {
		f, rf := dialSocket(w.dialFd)
		if rf != nil {
			return report(stderr, "", []refusal{*rf})
		}
		extra, args = []*os.File{f}, withDialFd(args, dialChildFd)
	}
	// --net-allow on Linux: the child goes into a namespace of its own, and this process relays (netns.go).
	hook, rf := relayHookFor(w)
	if rf != nil {
		return report(stderr, "", []refusal{*rf})
	}
	// The child builds the wall again from the same flags and outer wall, and passes only `kept` on to the command.
	return supervise(args, append(kept, outerEnv(env)...), extra, hook, stderr)
}

// cwdRefusal resolves the working directory and refuses one outside the wall.
func cwdRefusal(w *wall) []refusal {
	cwd, err := os.Getwd()
	if err != nil {
		return []refusal{refuse("cwd", "the working directory could not be read: %v", err)}
	}
	if resolved, err := filepath.EvalSymlinks(cwd); err == nil {
		cwd = resolved
	}
	if r, ok := outsideCwd(cwd, w, runtime.GOOS); ok {
		return []refusal{r}
	}
	return nil
}

// signalText is what stderr gets when signal n kills the command. The exit is 128+n.
func signalText(n int) string {
	return fmt.Sprintf("nova-sandbox: command killed by signal %d (exit %d)", n, 128+n)
}

// beforeDashes is args up to the first --: a -h after it belongs to the command.
func beforeDashes(args []string) []string {
	if i := slices.Index(args, "--"); i >= 0 {
		return args[:i]
	}
	return args
}

// usageReasons are the refusals that mean the invocation itself is malformed.
var usageReasons = []string{"bad_flag", "bad_value", "no_command", "bad_read", "bad_write", "bad_net", "bad_gpu", "bad_env", "bad_deny", "bad_deny_write", "bad_exec", "bad_dial"}

// malformedUse reports whether any refusal in bad is one of usageReasons.
func malformedUse(bad []refusal) bool {
	return slices.ContainsFunc(bad, func(r refusal) bool { return slices.Contains(usageReasons, r.reason) })
}

// report prints the refusals and returns the exit status. A malformed invocation is one
// refusal line naming every problem at once, exit 2. Otherwise each refusal is a
// SANDBOX REFUSED line: 125 when the wall refused to start, and when the only problem
// is the command itself, 126 not executable (shell convention) or 127 on no PATH entry.
func report(stderr io.Writer, verb string, bad []refusal) int {
	if malformedUse(bad) {
		return malformed(stderr, verb, texts(bad)...)
	}
	wallRefused, notExec := false, false
	for _, r := range bad {
		fmt.Fprintf(stderr, "SANDBOX REFUSED reason=%s: %s\n", r.reason, strings.ReplaceAll(r.text, "\n", " "))
		switch r.reason {
		case "not_found":
		case "not_executable":
			notExec = true
		default:
			wallRefused = true
		}
	}
	switch {
	case wallRefused:
		return 125
	case notExec:
		return 126
	default:
		return 127
	}
}

// parseAndBuild parses and checks the flags, and reports every problem in both at
// once: a bad path is named beside a missing --.
func parseAndBuild(args, env []string) (*wall, []string, []refusal) {
	s, bad := parseArgs(args)
	s.outer = outerWallOf(env)
	if len(bad) == 1 && bad[0].reason == "bad_value" {
		return nil, nil, bad // a swallowed value: nothing else is reported
	}
	w, more := build(s, runtime.GOOS)
	return w, s.passEnv, append(bad, more...)
}

// texts is each refusal as "reason: text", for the one malformed-invocation line.
func texts(bad []refusal) []string {
	var what []string
	for _, r := range bad {
		what = append(what, r.reason+": "+r.text)
	}
	return what
}

// parseArgs reads the flags before --, by hand because list flags repeat and the split at
// -- must be exact: everything after it is the command, verbatim.
func parseArgs(args []string) (s spec, bad []refusal) {
	for i := 0; i < len(args); i++ {
		a := args[i]
		if a == "--" {
			s.argv = args[i+1:]
			if len(s.argv) == 0 {
				bad = append(bad, refuse("no_command", "nothing after --"))
			}
			return s, bad
		}
		switch a {
		case "--net-deny":
			s.netDeny = true
			continue
		case "--gpu":
			s.gpu = true
			continue
		}
		var dial []string
		dst := map[string]*[]string{"--read": &s.reads, "--write": &s.writes, "--deny": &s.denies, "--deny-write": &s.denyWrites, "--deny-sockets": &s.denySockets, "--net-allow": &s.netAllow, "--env": &s.passEnv,
			"--exec": &s.execs, "--net-tcp": &s.netTCP, "--dial-fd": &dial}[a]
		switch {
		case dst == nil:
			bad = append(bad, refuse("bad_flag", "unknown flag %s; the flags are --read --write --deny --deny-write --deny-sockets --net-deny --net-allow --net-tcp --exec --dial-fd --gpu --env", a))
		case i+1 >= len(args):
			bad = append(bad, refuse("bad_flag", "%s wants a value", a))
		case strings.HasPrefix(args[i+1], "--"):
			// The flag swallowed the next flag, or the --: every later complaint would be
			// a consequence, so this is the only one.
			want := "an absolute path"
			if w, ok := map[string]string{"--net-allow": "host:port", "--env": "a name", "--net-tcp": "a port", "--dial-fd": "a descriptor number", "--exec": "an absolute file path"}[a]; ok {
				want = w
			}
			return s, []refusal{refuse("bad_value", "%s wants %s, got %q", a, want, args[i+1])}
		case a == "--dial-fd" && s.dialFd != "":
			i++
			bad = append(bad, refuse("bad_dial", "--dial-fd is given once"))
		case a == "--dial-fd":
			i++
			s.dialFd = args[i]
		default:
			i++
			*dst = append(*dst, args[i])
		}
	}
	return s, append(bad, refuse("no_command", "no --; the command comes after it: nova-sandbox --write <dir> -- <cmd> <args...>"))
}

// check says which backend is here and whether it works. Exit 0 if it does.
func check(stdout io.Writer) int {
	abi, netOK, note, err := wallCheck()
	if err != nil {
		fmt.Fprintf(stdout, "CHECK FAILED backend=%s abi=%s reason=%s\n", backendName, abi, strings.ReplaceAll(err.Error(), "\n", " "))
		return 1
	}
	net := "enforceable"
	if !netOK {
		net = "unavailable"
	}
	fmt.Fprintf(stdout, "CHECK OK backend=%s abi=%s net=%s note=%s\nnext: nova-sandbox probe\n", backendName, abi, net, note)
	return 0
}
