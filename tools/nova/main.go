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
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/url"
	"os"
	"os/exec"
	"path/filepath"
	"slices"
	"strings"
	"syscall"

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
		return nil
	}
	return errors.New("only plays, show, check, rented and help, with their own arguments, run without the admin mark " +
		"or an explicit " + fleetCapability + " capability")
}

// The fleet store's connection, which a play's inventory (nova-config inventory) and check read from the environment:
// its DSN is configuration (postgres://user@host:port/db, no password), its password the one secret, kept in the seat.
const (
	storeDSN      = "NOVA_PG_DSN"
	storePassword = "NOVA_PG_PASSWORD"
)

// serverDSN is the store's DSN from where Nexus keeps it as plain configuration: the environment of the server's
// enabled services in its services.json (the sprint services run with it), beside the fleet-config directory the
// driver names. "" when the server names none; an error when its services disagree, or when one carries a password,
// which belongs in the seat and never in a DSN this helper hands on.
func serverDSN(context []string) (string, error) {
	if len(context) > 0 && context[0] == "--admin" {
		context = context[1:]
	}
	if len(context) != 2 {
		return "", nil
	}
	name := filepath.Join(filepath.Dir(context[0]), "services.json")
	data, err := readOwned(name)
	if errors.Is(err, os.ErrNotExist) {
		return "", nil
	}
	if err != nil {
		return "", err
	}
	var file struct {
		Services []struct {
			Name    string            `json:"name"`
			Enabled *bool             `json:"enabled"`
			Env     map[string]string `json:"env"`
		} `json:"services"`
	}
	if err := json.Unmarshal(data, &file); err != nil {
		return "", fmt.Errorf("%s does not read: %v", name, err)
	}
	dsn, from := "", ""
	for _, s := range file.Services {
		value, ok := s.Env[storeDSN]
		if !ok || value == "" || (s.Enabled != nil && !*s.Enabled) {
			continue
		}
		if u, err := url.Parse(value); err != nil || u.User == nil {
			return "", fmt.Errorf("service %s's %s is not a postgres://user@host:port/db DSN", s.Name, storeDSN)
		} else if _, has := u.User.Password(); has || u.Query().Has("password") {
			return "", fmt.Errorf("service %s's %s carries a password: the password is %s in the seat", s.Name, storeDSN, storePassword)
		}
		if dsn != "" && value != dsn {
			return "", fmt.Errorf("services %s and %s name different %s values in %s", from, s.Name, storeDSN, name)
		}
		dsn, from = value, s.Name
	}
	return dsn, nil
}

// readOwned reads a regular file of this login's that no one else may write, never through a link (as
// tools/capabilities ReadOwned), so nothing an AI or another login wrote chooses the store.
func readOwned(name string) ([]byte, error) {
	f, err := os.OpenFile(name, os.O_RDONLY|syscall.O_NOFOLLOW|syscall.O_NONBLOCK, 0)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil {
		return nil, err
	}
	st, ok := info.Sys().(*syscall.Stat_t)
	if !info.Mode().IsRegular() || info.Mode().Perm()&0o022 != 0 || !ok || st.Uid != uint32(os.Geteuid()) {
		return nil, errors.New(name + " is not a file of this login's that only it can write")
	}
	return io.ReadAll(io.LimitReader(f, 4<<20))
}

// withStore is how nova-fleet runs for a call storeTrusted allows, for a play, up, commit-guard and check (what reads
// the store), never plays, show, rented and help: the DSN, configuration, from the server (serverDSN) into nova-fleet's
// environment, and the password, the one secret, through nova-secrets exec --only NOVA_PG_PASSWORD -- nova-fleet ...,
// as check reads TAILSCALE_API_KEY from the seat itself. nova-secrets puts the password into nova-fleet's environment
// alone: this helper never reads, prints or logs it, and it is in no argument. What the environment names already is
// kept; with no nova-secrets on the host, nova-fleet's own "no store" line says what is missing. The server build's
// nexus-sops, when it is beside this helper, is the sops nova-secrets decrypts with, as nexus_secrets exec's is.
func withStore(cmd command, path string, args []string, self string, env, context []string) (string, []string, []string, error) {
	if cmd.ReadOnly && (len(args) == 0 || args[0] != "check") {
		return path, args, env, nil
	}
	named := func(name string) bool {
		return slices.ContainsFunc(env, func(kv string) bool { return strings.HasPrefix(kv, name+"=") })
	}
	if !named(storeDSN) {
		dsn, err := serverDSN(context)
		if err != nil {
			return "", nil, nil, err
		}
		if dsn != "" {
			env = append(slices.Clone(env), storeDSN+"="+dsn)
		}
	}
	if named(storePassword) {
		return path, args, env, nil
	}
	secrets, err := resolve("nova-secrets", self, env)
	if err != nil {
		return path, args, env, nil
	}
	wrapped := []string{"exec", "--only", storePassword}
	if self != "" {
		if sops := filepath.Join(filepath.Dir(self), "nexus-sops"); executableFile(sops) {
			wrapped = append(wrapped, "--sops", sops)
		}
	}
	return secrets, append(append(wrapped, "--", path), args...), env, nil
}

func executableFile(p string) bool {
	info, err := os.Stat(p)
	return err == nil && info.Mode().IsRegular() && info.Mode()&0o111 != 0
}

// storeTrusted says whether a nexus_fleet call may be handed the store's secrets: the admin's, or an AI's whose server
// grants hold secrets.exec (it can read the seat's values through nexus_secrets exec already). fleet.run alone hands
// nothing: a play's arguments reach ansible-playbook, which could print what its environment holds.
func storeTrusted(context []string) bool {
	if len(context) > 0 && context[0] == "--admin" {
		return true
	}
	return len(context) == 2 && filepath.IsAbs(context[0]) &&
		capabilities.Granted(filepath.Dir(context[0]), context[1], "secrets.exec")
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
	cmdEnv := commandEnv(env, cmd.Env)
	if tool == "sandbox" {
		cmdEnv = sandboxEnv(cmdEnv)
	}
	args := cmd.Args
	if tool == "fleet" && storeTrusted(context) {
		if path, args, cmdEnv, err = withStore(cmd, path, args, self, cmdEnv, context); err != nil {
			return refuse(err)
		}
	}
	code, err := run(ctx, path, cmd.Dir, args, cmdEnv, out)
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
