// nexus-nova runs a nova-tools command for a Nexus MCP tool: nexus_fleet (nova-fleet), nexus_sandbox (nova-sandbox,
// the build packaged beside the server as nexus-sandbox) and nexus_go_cache_clean (nova-go-cache-clean).
//
//	nexus-nova mcp-call <tool> [<nexus-sandbox path> [<the AI's work directory>]]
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
// (policy/nova_steer.py), which only name the tool that called here. nova-fleet is never a copy beside this helper:
// its plays change the fleet, so it is the one the fleet installed (~/.local/bin, else the PATH), the same plays every
// other caller of nova-fleet runs. A pinned build there lagged nova-tools main and a run would have taken the runner
// sandbox off every runner unit (2026-12-04, hetzner1 and intel).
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
	if self != "" && program != "nova-fleet" {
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

// secretsCapability is what an AI other than the admin needs as well, to hand a play secrets: the grant nexus_secrets
// exec takes (tools/secrets mcp.go execGrant), since the play is then a command run with them.
const secretsCapability = "secrets.exec"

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
		// A play handed secrets runs a command with them, as nexus_secrets exec does: that grant too.
		if len(cmd.Secrets) > 0 && !capabilities.Granted(filepath.Dir(context[0]), context[1], secretsCapability) {
			return errors.New("secrets: a play handed secrets " +
				capabilities.Refusal(filepath.Dir(context[0]), context[1], secretsCapability).Error())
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
		// The sandbox the server packaged (tools/sandbox, nova-sandbox's code), the one its project walls use, then the
		// AI's work directory, which the driver gives (never the AI).
		if len(context) < 1 || len(context) > 2 || !filepath.IsAbs(context[0]) {
			return refuse(errors.New("this server has no packaged nexus-sandbox"))
		}
		path = context[0]
		// A run that names no directory runs cold in the AI's work directory, read only (t-fa-sandbox-probe, Aurora):
		// uname, ls or a one-line python need no grant to be known first. The grant is checked against the wall as
		// any other, so the default reaches nothing a named read could not.
		if cmd.Run && len(cmd.Reads) == 0 && len(cmd.Writes) == 0 {
			if len(context) != 2 || !filepath.IsAbs(context[1]) {
				return refuse(errors.New(`run needs a directory to run in: give "read": ["<a directory inside your ` +
					`wall, such as your work directory>"]`))
			}
			cmd.Reads = []string{context[1]}
			cmd.Args = append([]string{"--read", context[1]}, cmd.Args...)
		}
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
	} else if tool == "go-cache-clean" {
		if err := cacheWallHolds(cmd.Reads, cmd.Writes, env); err != nil {
			return refuse(err)
		}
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
	if tool == "fleet" {
		server, ai, bound := fleetServer(context)
		wrapped := false
		if readsRecord(cmd) && bound {
			// The record is the fleet's registry: reached as nexus_registry reaches it (tools/capabilities Registry),
			// its password from the server login's store by the packaged nova-secrets exec, never from the AI.
			if path, cmd.Args, cmdEnv, err = withRegistry(server, ai, self, path, cmd.Args, cmdEnv, cmd.Secrets); err != nil {
				return refuse(err)
			}
			wrapped = true
		} else if len(cmd.Secrets) > 0 {
			if path, cmd.Args, err = withSecrets(self, cmd.Secrets, nil, path, cmd.Args); err != nil {
				return refuse(err)
			}
			wrapped = true
		}
		if wrapped {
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
	if len(os.Args) >= 2 && os.Args[1] == maskRunVerb {
		os.Exit(maskRun(context.Background(), os.Args[2:], os.Environ(), execRunner, os.Stdout))
	}
	if len(os.Args) < 3 || os.Args[1] != "mcp-call" {
		fmt.Fprintln(os.Stderr, "usage: nexus-nova mcp-call <fleet|sandbox|go-cache-clean> [<nexus-sandbox> [<work dir>]] < arguments.json")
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
