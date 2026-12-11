// nexus-nova runs a nova-tools command for a Nexus MCP tool: nexus_fleet (nova-fleet), nexus_sandbox (nova-sandbox,
// the build packaged beside the server as nexus-sandbox) and nexus_go_cache_clean (nova-go-cache-clean).
//
//	nexus-nova mcp-call <tool> [<nexus-sandbox path>]
//
// The tool's arguments are a JSON object on standard input. The command's standard output and standard error go to
// this program's standard output as they come, so the driver can stream a long play back to the AI, and this program
// exits with the command's own exit status: the nova-* command's messages and exit codes pass through unchanged. A
// request this program cannot run (bad arguments, no such command on this host) is one line beginning "nexus-nova:"
// and exit 2, nova-tools' status for a malformed invocation.
package main

import (
	"context"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"

	"nexus.local/capabilities"
)

// The environment a nova-* command gets: what it needs to find its tools, the login's ssh agent and the fleet's
// secrets store (NOVA_*), never anything else the driver happens to hold.
func commandEnv(from []string, extra []string) []string {
	keep := map[string]bool{"HOME": true, "USER": true, "LOGNAME": true, "PATH": true, "LANG": true, "LC_ALL": true,
		"TMPDIR": true, "SSH_AUTH_SOCK": true, "TERM": true}
	standIns := ""
	for _, kv := range from {
		if name, value, _ := strings.Cut(kv, "="); name == "NEXUS_NOVA_STAND_INS" {
			standIns = value
		}
	}
	var env []string
	for _, kv := range from {
		name, value, _ := strings.Cut(kv, "=")
		if name == "PATH" && standIns != "" {
			// A play runs nova-config and the other nova-* commands itself: the real ones, never a Nexus stand-in.
			var kept []string
			for _, d := range filepath.SplitList(value) {
				if d != standIns {
					kept = append(kept, d)
				}
			}
			kv = "PATH=" + strings.Join(kept, string(filepath.ListSeparator))
		}
		if keep[name] || strings.HasPrefix(name, "NOVA_") {
			env = append(env, kv)
		}
	}
	return append(env, extra...)
}

// sandboxEnv is the environment nova-sandbox gets: commandEnv's without the login's ssh agent and the fleet's NOVA_*
// settings, which only nova-fleet needs. nova-sandbox passes on only what --env names, so nothing an AI could name
// reaches the agent's socket or the secrets store.
func sandboxEnv(env []string) []string {
	var out []string
	for _, kv := range env {
		if name, _, _ := strings.Cut(kv, "="); name != "SSH_AUTH_SOCK" && !strings.HasPrefix(name, "NOVA_") {
			out = append(out, kv)
		}
	}
	return out
}

// Where a nova-* command is found: a pinned build staged beside this helper (docs/builds.md), else the login's
// installed nova-tools (~/.local/bin, where nova-fleet install puts them), else the PATH, never the Nexus stand-ins
// (policy/nova_steer.py), which only name the tool that called here.
func resolve(program string, self string, env []string) (string, error) {
	get := func(name string) string {
		for _, kv := range env {
			if k, v, ok := strings.Cut(kv, "="); ok && k == name {
				return v
			}
		}
		return ""
	}
	executable := func(p string) bool {
		info, err := os.Stat(p)
		return err == nil && info.Mode().IsRegular() && info.Mode()&0o111 != 0
	}
	var dirs []string
	if self != "" {
		dirs = append(dirs, filepath.Dir(self))
	}
	if home := get("HOME"); filepath.IsAbs(home) {
		dirs = append(dirs, filepath.Join(home, ".local/bin"))
	}
	standIns := get("NEXUS_NOVA_STAND_INS")
	for _, d := range filepath.SplitList(get("PATH")) {
		if filepath.IsAbs(d) && d != standIns {
			dirs = append(dirs, d)
		}
	}
	for _, d := range dirs {
		if p := filepath.Join(d, program); executable(p) {
			return p, nil
		}
	}
	return "", fmt.Errorf("no %s on this host (looked beside nexus-nova, in ~/.local/bin and on the PATH)", program)
}

// runner starts one command, its output to out, and returns its exit status. Tests give a fake.
type runner func(ctx context.Context, path, dir string, args, env []string, out io.Writer) (int, error)

func execRunner(ctx context.Context, path, dir string, args, env []string, out io.Writer) (int, error) {
	cmd := exec.CommandContext(ctx, path, args...)
	cmd.Dir = dir
	cmd.Args[0] = filepath.Base(path)
	cmd.Env = env
	cmd.Stdin = nil
	cmd.Stdout = out
	cmd.Stderr = out
	err := cmd.Run()
	var exit *exec.ExitError
	if errors.As(err, &exit) {
		if code := exit.ExitCode(); code >= 0 {
			return code, nil
		}
		return 128 + signalOf(exit), nil
	}
	if err != nil {
		return 0, err
	}
	return 0, nil
}

// fleetCapability is what an AI other than the admin needs in the server's tool-grants (tools/capabilities) to run a
// play, up, commit-guard or any arguments beyond the read-only shapes (readOnlyFleet).
const fleetCapability = "fleet.run"

// fleetAllowed decides a nexus_fleet call from what the driver (never the AI) put in the helper's context:
//
//	[--admin] [<server's fleet-config directory> <the AI's name>]
//
// --admin is ais.json's admin mark, which the server gives the driver as --no-sandbox; the directory and name are the
// server's own fleetStore and toolPrincipal, whose parent holds tool-grants. A read-only call needs neither.
func fleetAllowed(cmd command, context []string) error {
	admin := len(context) > 0 && context[0] == "--admin"
	if admin {
		context = context[1:]
	}
	switch {
	case len(context) == 0:
	case len(context) == 2 && filepath.IsAbs(context[0]) && filepath.Base(context[0]) == "fleet-config" && context[1] != "":
	default:
		return errors.New("context: [--admin] [<fleet-config directory> <AI>]")
	}
	if cmd.ReadOnly || admin {
		return nil
	}
	if len(context) == 2 && capabilities.Granted(filepath.Dir(context[0]), context[1], fleetCapability) {
		if why := grantedPlayShape(cmd.Args); why != "" {
			return errors.New("fleet.run runs a play with --check, --diff and, after --, only -l/--limit, -t/--tags, " +
				"--skip-tags, --list-hosts, --list-tasks and -v; " + why + " needs ais.json's admin mark (only the admin " +
				"AI administers the fleet)")
		}
		return nil
	}
	grants, principal := "<server-dir>", ""
	if len(context) == 2 {
		grants, principal = filepath.Dir(context[0]), context[1]
	}
	return errors.New("only plays, show, check, rented and help, with their own arguments, run without the admin " +
		"mark; this call " + capabilities.Refusal(grants, principal, fleetCapability).Error())
}

// A host pattern or tag list for ansible-playbook's -l, -t and --skip-tags: words, commas, globs and the pattern
// operators, never "@" (a file ansible reads) or anything a shell or a Jinja template would take.
var playSelector = regexp.MustCompile(`^[A-Za-z0-9][A-Za-z0-9._,:*!&-]{0,255}$`)

// grantedPlayShape says why a play's arguments are beyond what the fleet.run capability runs, or "" when they are within
// it. fleet.run runs the fleet's own plays on the fleet's own hosts; it never names an inventory script (--inventory
// runs it as the server's login), ansible's -e (any variable, ansible_ssh_common_args or ansible_become_exe among
// them, is a command), a connection, a module path or a vault file, and never runs up or commit-guard. Each of those
// runs code the AI chose, unwalled, as the login that holds the ssh agent and the record's password: the admin's.
func grantedPlayShape(args []string) string {
	if len(args) == 0 {
		return "no verb"
	}
	switch verb := args[0]; verb {
	case "up", "commit-guard":
		return verb
	}
	rest := args[1:]
	for len(rest) > 0 && rest[0] != "--" {
		if rest[0] != "--check" && rest[0] != "--diff" {
			return "the argument " + strconv.Quote(rest[0])
		}
		rest = rest[1:]
	}
	if len(rest) == 0 {
		return ""
	}
	rest = rest[1:]
	for i := 0; i < len(rest); i++ {
		a := rest[i]
		switch {
		case a == "--check" || a == "--diff" || a == "--list-hosts" || a == "--list-tasks":
		case a == "-v" || a == "-vv" || a == "-vvv" || a == "-vvvv":
		case a == "-l" || a == "--limit" || a == "-t" || a == "--tags" || a == "--skip-tags":
			if i+1 >= len(rest) || !playSelector.MatchString(rest[i+1]) {
				return "the argument " + strconv.Quote(a) + " without a plain host pattern or tag list"
			}
			i++
		default:
			name, value, ok := strings.Cut(a, "=")
			if ok && (name == "--limit" || name == "--tags" || name == "--skip-tags") && playSelector.MatchString(value) {
				continue
			}
			return "the ansible-playbook argument " + strconv.Quote(a)
		}
	}
	return ""
}

// mcpCall runs one tool call: its arguments decoded, its command found and run. The exit status is the command's,
// or 2 with one "nexus-nova:" line when the call cannot be run.
func mcpCall(ctx context.Context, tool string, context []string, raw []byte, self string, env []string, run runner, out io.Writer) int {
	refuse := func(err error) int {
		fmt.Fprintf(out, "nexus-nova: %s: %v\n", tool, err)
		return 2
	}
	build, ok := tools[tool]
	if !ok {
		return refuse(errors.New("unknown tool (fleet, sandbox, go-cache-clean)"))
	}
	cmd, err := build(raw)
	if err != nil {
		return refuse(err)
	}
	var path string
	if tool == "sandbox" {
		// The sandbox the server packaged (tools/sandbox, nova-sandbox's code), the one its project walls use.
		if len(context) != 1 || !filepath.IsAbs(context[0]) {
			return refuse(errors.New("this server has no packaged nexus-sandbox"))
		}
		path = context[0]
		if err := wallHolds(cmd.Reads, cmd.Writes, env); err != nil {
			return refuse(err)
		}
		// nova-sandbox gets each grant as it was checked (resolved), and the wall itself, which it checks again on its
		// own final resolution: a link swapped in after this check is refused there, never granted.
		cmd.Args = withDenies(resolvedGrants(cmd.Args), env)
		cmd.Env = append(cmd.Env, wallEnv(env)...)
		// The command runs in the first directory it is granted, writable first: the driver's own working directory is the
		// server's (~/.nexus/server for a service), which no grant may name, so nova-sandbox would refuse every run there.
		cmd.Dir = grantedDir(cmd.Args)
		// The root rule (roots.go): a command that acts on /, ~, /Users, /Volumes, /Library, /System or a directory
		// above the one it runs in is refused before it runs.
		if why := argvRefusal(runArgv(cmd.Args), runDir(cmd.Dir), runDir(cmd.Dir), homeOf(env), diskRealpath); why != "" {
			return refuse(errors.New(why))
		}
	} else if tool == "fleet" {
		if err := fleetAllowed(cmd, context); err != nil {
			return refuse(err)
		}
	} else if len(context) != 0 {
		return refuse(errors.New("takes no context"))
	}
	if path == "" {
		if path, err = resolve(cmd.Program, self, env); err != nil {
			return refuse(err)
		}
	}
	// Every time a nova-* command prints is UTC, as the bus's are (Emma, 2026-12-02: nova-go-cache-clean's -0500 beside the
	// bus's Z made her do the zone arithmetic to line up a delay).
	// nova-sandbox prints no time, and passes on only the names its --env gives: it gets the environment as before.
	cmdEnv := commandEnv(env, cmd.Env)
	if tool != "sandbox" {
		cmdEnv = append(cmdEnv, "TZ=UTC")
	}
	// Its "next:" hints name the nexus_* call, never a nova-* stand-in that refuses (capabilities.NexusHints).
	hints := &hintFilter{to: out}
	defer hints.flush()
	out = hints
	if tool == "sandbox" {
		cmdEnv = sandboxEnv(cmdEnv)
	}
	if tool == "fleet" && readsRecord(cmd) {
		if server, ai, ok := fleetServer(context); ok {
			// The record is the fleet's registry: reached as nexus_registry reaches it (tools/capabilities Registry),
			// its password from the server login's store by the packaged nova-secrets exec, never from the AI.
			if path, cmd.Args, cmdEnv, err = withRegistry(server, ai, self, path, cmd.Args, cmdEnv); err != nil {
				return refuse(err)
			}
			filter := &startedFilter{to: out}
			defer filter.flush()
			out = filter
		}
	}
	code, err := run(ctx, path, cmd.Dir, cmd.Args, cmdEnv, out)
	if err != nil {
		return refuse(fmt.Errorf("could not run %s: %v", cmd.Program, err))
	}
	return code
}

func main() {
	if len(os.Args) < 3 || os.Args[1] != "mcp-call" {
		fmt.Fprintln(os.Stderr, "usage: nexus-nova mcp-call <fleet|sandbox|go-cache-clean> [<nexus-sandbox>] < arguments.json")
		os.Exit(2)
	}
	raw, err := io.ReadAll(io.LimitReader(os.Stdin, 1<<20+1))
	if err != nil || len(raw) > 1<<20 {
		fmt.Println("nexus-nova: the arguments could not be read or exceed 1 MiB")
		os.Exit(2)
	}
	self, _ := os.Executable()
	os.Exit(mcpCall(context.Background(), os.Args[2], os.Args[3:], raw, self, os.Environ(), execRunner, os.Stdout))
}
