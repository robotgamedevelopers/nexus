// nexus-sprint runs nova-sprint's own verbs for a Nexus AI, as that AI, from the host side.
//
// The AI's shell cannot run nova-sprint: every verb but help, show and queue needs the acting name on the bus and the
// sprint store's credentials, and neither is (or may be) in the AI's sandbox. This helper runs on the host, outside the
// sandbox, with exactly the environment the server's own sprint service has: it reads the service record that runs
// `nova-sprint run` from ~/.nexus/server/services.json (its nova-secrets exec prefix, its environment and its
// directory) and runs `nova-sprint <verb> <args> --as <caller>` the same way. No value from that record reaches the AI;
// only nova-sprint's own output does.
//
//	nexus-sprint mcp-call [--admin] <ai> <services.json> [<dir>]    the MCP request ({"action": the verb, "args",
//	                                                                 "stdin"}) on standard input
//
// The context is the driver's, never the AI's: --admin for ais.json's admin (a driver started with --no-sandbox), the
// calling AI's name and the server's services.json, and the AI's own directory (its --cwd). A host path an argument
// names must be inside that directory, unless the caller is the admin (confine).
//
// It is a thin wrapper: nova-sprint's output is returned as it printed it, and its exit status is this helper's. It
// runs the one verb the AI asked for and never acts as the AI without the AI asking (models/SprintHook.tla): no hook,
// no seat, no role. The hook the AI made is kept across a new bus hook by the server's own mode, rehook (rehook.go).
// When the AI unhooked, or its new bus hook has not yet claimed its name, nova-sprint refuses an acting verb with "hook
// in first"; the refusal goes back with the call that fixes it (hookFix), for the AI to make.
// A coordinator's verb from a worker's row is refused in words that name no worker's hook (whoRuns), and identity with
// no flags is read from show's snapshot. show and queue return a summary unless the request says full (shape.go).
package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"nexus.local/capabilities"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"slices"
	"strings"
	"syscall"
	"time"
)

// verb is the shape of a nova-sprint verb: one to three lowercase words (take, "stream add", "work add"). Any verb
// nova-sprint documents passes, so one it adds needs no change here; it refuses a verb it does not know itself.
var verb = regexp.MustCompile(`^[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$`)

// services are the verbs the server's own services run (nova-sprint run, worker and dash), never an AI's call.
var serviceVerbs = []string{"run", "worker", "dash"}

// actingName is every spelling of nova-sprint's acting-name flag: the helper adds the one --as, the caller's.
var actingName = regexp.MustCompile(`(?i)^-+as(=|$)`)

// cold verbs take no acting name (help and version run anywhere, before the bus).
var cold = []string{"help", "version"}

// kDeadline is under the driver's MCP timeout (11 minutes), so a verb that runs long is ended here, and says so.
const kDeadline = 10 * time.Minute

// kMaxOutput bounds what is returned to the driver: the most of one answer a driver keeps in its spill file (64 MiB,
// server_limits tool_spill_file_bytes's default; drivers/claude/src/result-cap.ts, drivers/rpc/nexus_rpc/result_cap.py).
// The driver gives the AI the head of anything past its answer limit and the whole in a file in the AI's work dir, so
// nothing is cut here below what the driver keeps.
const kMaxOutput = 64 << 20

// kMaxRequest bounds a request: the drivers send at most 1 MiB (tool-helper.ts, tool_helper.py).
const kMaxRequest = 1 << 20

// kNarrowing is the drivers' hint for nexus_sprint, word for word.
const kNarrowing = `Name one record: action show with args [<name>]; for the queue, action queue with args ["--state", <state>] or ["--json"] (nova-sprint help show, help queue).`

// capOutput is out unchanged when it fits kMaxOutput; otherwise its start, cut between UTF-8 characters, and a notice
// naming the full size and how to ask for less, kMaxOutput bytes in all.
func capOutput(out []byte) []byte {
	if len(out) <= kMaxOutput {
		return out
	}
	notice := fmt.Sprintf("\n\n[Result truncated: the full result is %d bytes; only its start is kept, %d MiB with this note. %s]", len(out), kMaxOutput>>20, kNarrowing)
	cut := max(0, kMaxOutput-len(notice))
	for cut > 0 && out[cut]&0xC0 == 0x80 { // out[cut] continues a character: back to its first byte
		cut--
	}
	return append(slices.Clip(out[:cut]), notice...)
}

var aiName = regexp.MustCompile(`^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$`)

type request struct {
	Verb  string   `json:"action"`
	Args  []string `json:"args"`
	Stdin *string  `json:"stdin"`
	// Full returns show's and queue's output whole; without it they come back as a summary under kSummaryCap
	// (shape.go). Every other verb's output is whole either way.
	Full bool `json:"full"`
}

// launcher is how the server's sprint service runs nova-sprint: the argv before nova-sprint's own path (the
// nova-secrets exec prefix, ending "--"), that path, the environment and the directory.
type launcher struct {
	Prefix []string
	Sprint string
	Env    []string
	Dir    string
}

// result is one nova-sprint run: its output (standard output and error, in the order written) and exit status.
type result struct {
	Output []byte
	Code   int
}

// runner runs argv and is the seam the unit tests replace.
type runner func(ctx context.Context, argv, env []string, dir string, stdin []byte) (result, error)

// argv is the command line for verb and args as ai.
func (l launcher) argv(ai, verb string, args []string) []string {
	out := append(slices.Clone(l.Prefix), l.Sprint)
	out = append(out, strings.Fields(verb)...)
	out = append(out, args...)
	if !slices.Contains(cold, verb) {
		out = append(out, "--as", ai)
	}
	return out
}

// check refuses what is not a verb call as the caller: an unknown verb, an acting name of the AI's choosing, and
// nova-sprint's internal modes.
func (r request) check() error {
	if !verb.MatchString(r.Verb) {
		return fmt.Errorf("%q is not a nova-sprint verb: one to three lowercase words, as nova-sprint help lists them", r.Verb)
	}
	if slices.Contains(serviceVerbs, strings.Fields(r.Verb)[0]) {
		return fmt.Errorf("%s is the server's own service, never a call (run, worker and dash)", r.Verb)
	}
	for _, a := range r.Args {
		if actingName.MatchString(a) {
			return errors.New("--as is the calling AI, set by nexus; leave it out")
		}
		if a == "--" {
			return errors.New("-- is refused: nova-sprint's flags go anywhere in the arguments")
		}
		if strings.HasPrefix(strings.TrimLeft(a, "-"), "internal") && strings.HasPrefix(a, "-") {
			return fmt.Errorf("%s is nova-sprint's own internal mode, not a verb", a)
		}
		if strings.ContainsRune(a, 0) {
			return errors.New("an argument holds a NUL byte")
		}
	}
	if r.Stdin != nil && r.Verb != "wake" {
		return fmt.Errorf("stdin is only for wake (the bus message it reads), not %s", r.Verb)
	}
	return nil
}

// caller is who the call is for, from the driver's context: the AI's name, its own directory and ais.json's admin mark.
type caller struct {
	Name    string
	Project string
	Admin   bool
	// Grants is the server's directory, whose tool-grants the operator's capabilities are read from (the directory of
	// the services.json the driver names); "" grants none.
	Grants string
}

// coordinatorCapability lets an AI that is not the admin take the coordinator's role, by its line in tool-grants.
const coordinatorCapability = "sprint.coordinator"

// parseContext reads the context after mcp-call: [--admin] <ai> <services.json> [<dir>].
func parseContext(args []string) (caller, string, error) {
	var c caller
	if len(args) > 0 && args[0] == "--admin" {
		c.Admin, args = true, args[1:]
	}
	if len(args) < 2 || len(args) > 3 || !filepath.IsAbs(args[1]) || len(args) == 3 && !filepath.IsAbs(args[2]) {
		return caller{}, "", errors.New("expected mcp-call, [--admin], the calling AI's name, the server's services.json and the AI's directory")
	}
	c.Name = args[0]
	if len(args) == 3 {
		c.Project = args[2]
	}
	return c, args[1], nil
}

// roleFlag is every spelling of --role (one dash or two, with or without "=").
var roleFlag = regexp.MustCompile(`(?i)^-+role(=(.*))?$`)

// coordinatorRole is whether args ask for the coordinator's role (hook --role coordinator, in any spelling).
func coordinatorRole(args []string) bool {
	for i, a := range args {
		m := roleFlag.FindStringSubmatch(a)
		if m == nil {
			continue
		}
		value := m[2]
		if m[1] == "" && i+1 < len(args) {
			value = args[i+1]
		}
		if strings.EqualFold(strings.TrimSpace(value), "coordinator") {
			return true
		}
	}
	return false
}

// takeOver is every spelling of up's --take-over, which takes the coordinator's seat from the one recorded.
var takeOver = regexp.MustCompile(`(?i)^-+take-over(=|$)`)

// adminOnly refuses, for any AI but ais.json's admin, what runs plays and starts services as the server's login
// outside the wall: up (its steps run nova-fleet's runner-packages, netwatch and services plays on every bench and
// start the sprint's services), which nexus_fleet gives no AI but the admin (tools/nova fleetAllowed), and up's
// --take-over, which takes the coordinator's seat (2026-12-11: "No other AIs should be able to get root."). The
// coordinator's role (hook --role coordinator), whose land merges with no CI gate of its own, needs the admin mark or
// the operator's sprint.coordinator line in tool-grants for the AI.
func adminOnly(c caller, verb string, args []string) error {
	if c.Admin {
		return nil
	}
	if verb == "up" {
		return errors.New("up runs nova-fleet's plays on every bench and starts the sprint's services as the server's " +
			"login, outside the wall, so only the AI marked admin in ais.json runs it and no capability grants it; ask " +
			"the admin AI with nexus_bus_send, naming what the sprint lacks (check names it: nexus_sprint {\"action\":\"check\"})")
	}
	if coordinatorRole(args) && !(c.Grants != "" && capabilities.Granted(c.Grants, c.Name, coordinatorCapability)) {
		dir := c.Grants
		if dir == "" {
			dir = "<server-dir>"
		}
		return fmt.Errorf("the coordinator's seat lands cards (land merges with no CI gate of its own) and deals the "+
			"sprint, so --role coordinator %v", capabilities.Refusal(dir, c.Name, coordinatorCapability))
	}
	if slices.ContainsFunc(args, takeOver.MatchString) {
		return errors.New("--take-over takes the coordinator's seat, which only the AI marked admin in ais.json does; ask " +
			"the admin AI with nexus_bus_send, naming why the seat should change")
	}
	return nil
}

// Which arguments name a host file. nova-sprint reads or writes these on the host, outside the AI's sandbox.
var (
	// pathFlags take a path, and every plain argument after them up to the next flag is one too (--brief-file a b).
	pathFlags = []string{"--brief-file", "--out", "--file"}
	// textFlags take non-path flag values that are never read as host paths: reasons, gate commands, epoch IDs, etc.
	textFlags = []string{
		"--reason", "--gate", "--note", "--result", "--on", "--epoch",
		"--stream", "--state", "--head", "--role", "--width", "--tiers",
		"--base", "--mode", "--forge", "--land", "--sentinel", "--needs",
		"--usage", "--cost",
	}
	// pathVerbs take a path as their plain argument; policy check's may be a version ("default" or ASCII digits) instead.
	pathVerbs = []string{"policy set", "policy check", "restore"}
)

func isPolicyVersion(s string) bool {
	if s == "default" || s == "" {
		return s == "default"
	}
	for i := 0; i < len(s); i++ {
		if s[i] < '0' || s[i] > '9' {
			return false
		}
	}
	return true
}

func normalizeFlag(name string) string {
	trimmed := strings.TrimLeft(name, "-")
	if trimmed == "" {
		return name
	}
	return "--" + trimmed
}

// local is whether a --repo value is a path or file URL on this host, not <org>/<repo> or a remote URL.
func local(v string) bool {
	return strings.HasPrefix(v, "/") || strings.HasPrefix(v, ".") || strings.HasPrefix(v, "~") || strings.HasPrefix(v, "file:")
}

// confine returns args with every host path in them resolved and checked to be inside the caller's directory, so an
// AI's call reads and writes only its own files: the files the verbs name (pathFlags, pathVerbs, a local --repo),
// and any other argument that starts with / or ~ or file:, for a verb added later. A relative path is taken from the
// caller's directory. The admin's arguments go as given, and so do the work board's, which take no file.
func confine(c caller, verb string, args []string) ([]string, error) {
	if c.Admin || workBoard(verb) {
		return args, nil
	}
	out := slices.Clone(args)
	isPathVerb := slices.Contains(pathVerbs, verb)
	inPath, expectRepo := false, false
	for i := 0; i < len(out); i++ {
		a := out[i]
		name, value, eq := strings.Cut(a, "=")
		isFlag := strings.HasPrefix(a, "-") && strings.TrimLeft(name, "-") != ""
		canon := ""
		if isFlag {
			canon = normalizeFlag(name)
		}
		isPath := false
		switch {
		case isFlag && slices.Contains(textFlags, canon):
			if !eq && i+1 < len(out) {
				i++
			}
			inPath, expectRepo = false, false
			continue
		case isFlag && (slices.Contains(pathFlags, canon) || canon == "--repo"):
			inPath = slices.Contains(pathFlags, canon)
			expectRepo = canon == "--repo" && !eq
			if !eq {
				continue
			}
			if canon == "--repo" && !local(value) {
				continue
			}
			p, err := own(c, value)
			if err != nil {
				return nil, err
			}
			out[i] = name + "=" + p
			continue
		case isFlag:
			inPath, expectRepo = false, false
			continue
		case expectRepo:
			expectRepo = false
			isPath = local(a)
		case inPath:
			isPath = true
		case isPathVerb:
			isPath = verb != "policy check" || !isPolicyVersion(a)
		default:
			isPath = strings.HasPrefix(a, "/") || strings.HasPrefix(a, "~") || strings.HasPrefix(a, "file:")
		}
		if isPath {
			p, err := own(c, a)
			if err != nil {
				return nil, err
			}
			out[i] = p
		}
	}
	return out, nil
}

// own is path p, taken from the caller's directory when relative and its links resolved, if it is inside that
// directory; a file: URL stays one.
func own(c caller, p string) (string, error) {
	url := strings.HasPrefix(p, "file:")
	if url {
		p = strings.TrimPrefix(strings.TrimPrefix(p, "file:"), "//")
	}
	if c.Project == "" {
		return "", fmt.Errorf("%s names a host file, and only a file in your own directory may be named; no directory of yours is known to this call", p)
	}
	if strings.HasPrefix(p, "~") {
		return "", fmt.Errorf("%s: give the path from your own directory, %s, without ~", p, c.Project)
	}
	if !filepath.IsAbs(p) {
		p = filepath.Join(c.Project, p)
	}
	root, err := filepath.EvalSymlinks(c.Project)
	if err != nil {
		return "", fmt.Errorf("your directory %s cannot be read: %v", c.Project, err)
	}
	real := resolved(filepath.Clean(p))
	if rel, err := filepath.Rel(root, real); err != nil || rel == ".." || strings.HasPrefix(rel, "../") {
		return "", fmt.Errorf("%s is outside your directory, %s: nova-sprint reads and writes only files of yours", p, c.Project)
	}
	if url {
		return "file://" + real, nil
	}
	return real, nil
}

// resolved is p with the links in its longest existing part resolved (a file still to be written keeps its name).
func resolved(p string) string {
	if real, err := filepath.EvalSymlinks(p); err == nil {
		return real
	}
	dir, base := filepath.Split(p)
	if dir == "" || dir == p {
		return p
	}
	return filepath.Join(resolved(filepath.Clean(dir)), base)
}

type service struct {
	Name    string            `json:"name"`
	Enabled *bool             `json:"enabled"`
	Argv    []string          `json:"argv"`
	Env     map[string]string `json:"env"`
	Cwd     string            `json:"cwd"`
}

// sprintLauncher finds, in services.json's text, the enabled service that runs `nova-sprint run`, and reads how it
// runs nova-sprint.
func sprintLauncher(data []byte) (launcher, error) {
	var file struct {
		Services []service `json:"services"`
	}
	if err := json.Unmarshal(data, &file); err != nil {
		return launcher{}, fmt.Errorf("services.json does not read: %v", err)
	}
	for _, s := range file.Services {
		if s.Enabled != nil && !*s.Enabled {
			continue
		}
		for i := 0; i+1 < len(s.Argv); i++ {
			if filepath.Base(s.Argv[i]) != "nova-sprint" || s.Argv[i+1] != "run" {
				continue
			}
			if !filepath.IsAbs(s.Argv[i]) {
				return launcher{}, fmt.Errorf("service %s runs nova-sprint by a relative path, %s", s.Name, s.Argv[i])
			}
			env := make([]string, 0, len(s.Env))
			for k, v := range s.Env {
				if k == "NOVA_SPRINT_AS" {
					continue
				}
				env = append(env, k+"="+v)
			}
			slices.Sort(env)
			return launcher{Prefix: slices.Clone(s.Argv[:i]), Sprint: s.Argv[i], Env: env, Dir: s.Cwd}, nil
		}
	}
	return launcher{}, errors.New("no enabled service in the server's services.json runs `nova-sprint run`, so this host has no sprint for the tool to act in")
}

// hookIn is the role nova-sprint names in a "hook in first" refusal for ai, or "".
func hookIn(output []byte, ai string) string {
	m := regexp.MustCompile(`hook in first: nova-sprint hook --as (\S+) --role (worker|coordinator)\b`).FindSubmatch(output)
	if m == nil || string(m[1]) != ai {
		return ""
	}
	return string(m[2])
}

// call runs one request for ai. Its output is nova-sprint's; a non-zero status is nova-sprint's.
func call(ctx context.Context, c caller, in io.Reader, l launcher, run runner) (result, error) {
	ai, run := c.Name, inNexusRun(run)
	if !aiName.MatchString(ai) {
		return result{}, errors.New("the calling AI's name is not a nova-bus name")
	}
	body, err := io.ReadAll(io.LimitReader(in, kMaxRequest+1))
	if err != nil {
		return result{}, err
	}
	var r request
	dec := json.NewDecoder(bytes.NewReader(body))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&r); err != nil {
		return result{}, fmt.Errorf("the request does not read: %v", err)
	}
	if err := r.check(); err != nil {
		return result{}, err
	}
	if err := adminOnly(c, r.Verb, r.Args); err != nil {
		return result{}, err
	}
	args, err := confine(c, r.Verb, r.Args)
	if err != nil {
		return result{}, err
	}
	var stdin []byte
	if r.Stdin != nil {
		stdin = []byte(*r.Stdin)
	}
	env := l.Env
	if !slices.Contains(cold, r.Verb) {
		env = actingEnv(l, ai)
	}
	first, err := run(ctx, l.argv(ai, r.Verb, args), env, l.Dir, stdin)
	if err != nil {
		return first, err
	}
	if first.Code == 0 && !r.Full {
		first.Output = shaped(r.Verb, args, first.Output)
	}
	// Nexus never acts as the AI without the AI asking (models/SprintHook.tla, OnlyTheAIHooks): it runs the one verb
	// asked, and a "hook in first" refusal goes back with the call that fixes it, for the AI to make or not. Its sprint
	// hook, its seat and its role are the AI's own: a hook run here took a coordinator's seat back mid-handover, by a
	// read, after the AI had unhooked (Rowan and Emma, 2026-12-01).
	if first.Code != 1 || r.Verb == "hook" || r.Verb == "unhook" {
		return first, nil
	}
	role := hookIn(first.Output, ai)
	if role == "" || workBoard(r.Verb) {
		return first, nil
	}
	if r.Verb == "identity" && len(args) == 0 {
		// Reading the identity is a read, on any row: it is in the snapshot show prints, which needs no hook.
		return identityFromShow(ctx, l, ai, env, run, first)
	}
	if role == "worker" && slices.Equal(whoRuns(ctx, l, r.Verb, run), []string{"coordinator"}) {
		// A coordinator's verb from a worker's row: nova-sprint names the row's role, and hooking in as a worker would
		// not let the AI run it, so the refusal names no hook.
		return result{Output: []byte(fmt.Sprintf("SPRINT REFUSED %s: %s is the coordinator's verb (nova-sprint help %s: "+
			"who: coordinator) and your sprint row is a worker's, so hooking in as a worker would not let you run it. "+
			"Ask the coordinator, or read the record with nexus_sprint show.\n", r.Verb, r.Verb, r.Verb)), Code: 1}, nil
	}
	return result{Output: append(first.Output, hookFix(r.Verb, role)...), Code: first.Code}, nil
}

// hookFix is what a "hook in first" refusal of verb gets beside it: that Nexus ran no hook, why the verb needs one, and
// the call the AI makes itself if it means to act in the sprint, with the role nova-sprint has for its row.
func hookFix(verb, role string) string {
	return fmt.Sprintf("nexus: nexus did not hook you in: it never hooks you in, takes a seat or picks a role for you; it "+
		"only keeps a hook you made when your bus hook starts again. nova-sprint %s needs your sprint hook, and yours is "+
		"not current (you unhooked, or your nexus bus hook started again and has not yet claimed your name, or keeping "+
		"your hook was refused). If you mean to act in the sprint, hook in yourself, in the role you mean to "+
		"hold (nova-sprint has %s for your row): nexus_sprint {\"action\":\"hook\",\"args\":[\"--role\",\"%s\"]}, then "+
		"%s again. show, queue, check and next need no hook.\n", verb, role, role, verb)
}

// execRun is the real runner: argv with exactly env, in dir, standard output and error in one stream.
func execRun(ctx context.Context, argv, env []string, dir string, stdin []byte) (result, error) {
	cmd := exec.CommandContext(ctx, argv[0], argv[1:]...)
	cmd.Env, cmd.Dir = env, dir
	cmd.Stdin = bytes.NewReader(stdin)
	var out bytes.Buffer
	cmd.Stdout, cmd.Stderr = &out, &out
	cmd.WaitDelay = 5 * time.Second
	err := cmd.Run()
	if ctx.Err() != nil {
		return result{}, fmt.Errorf("nova-sprint did not finish within %s and was ended", kDeadline)
	}
	rest, line := withoutStarted(out.Bytes())
	if line != nil {
		_, _ = startedLog.Write(line)
	}
	var exit *exec.ExitError
	if errors.As(err, &exit) {
		return result{Output: rest, Code: exit.ExitCode()}, nil
	}
	if err != nil {
		return result{}, fmt.Errorf("nova-sprint could not be run: %v", err)
	}
	return result{Output: rest}, nil
}

// readServices reads the server's services.json, which names the program this helper starts: a regular file, not a
// link, owned by this login and writable by no one else (as tools/capabilities ReadOwned), so what another login or an
// AI could write never chooses it.
func readServices(name string) ([]byte, error) {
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
	if !info.Mode().IsRegular() || info.Mode().Perm()&0022 != 0 || !ok || st.Uid != uint32(os.Geteuid()) {
		return nil, errors.New(name + " is not a file of this login's that only it can write")
	}
	return io.ReadAll(io.LimitReader(f, 4<<20))
}

func main() {
	if len(os.Args) == 4 && os.Args[1] == "rehook" {
		mainRehook(os.Args[2], os.Args[3])
		return
	}
	if len(os.Args) < 2 || os.Args[1] != "mcp-call" {
		fmt.Fprintln(os.Stderr, "expected mcp-call, [--admin], the calling AI's name, the server's services.json and the AI's directory; or rehook, the AI's name and the server's services.json")
		os.Exit(2)
	}
	who, servicesFile, err := parseContext(os.Args[2:])
	if err == nil {
		who.Grants = filepath.Dir(servicesFile)
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
	data, err := readServices(servicesFile)
	if err != nil {
		fmt.Fprintf(os.Stderr, "the server's services file cannot be read: %v\n", err)
		os.Exit(2)
	}
	l, err := sprintLauncher(data)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
	ctx, cancel := context.WithTimeout(context.Background(), kDeadline)
	defer cancel()
	r, err := call(ctx, who, os.Stdin, l, execRun)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
	out := capOutput(r.Output)
	if r.Code != 0 {
		os.Stderr.Write(out)
		fmt.Fprintf(os.Stderr, "\nnova-sprint exited %d\n", r.Code)
		os.Exit(r.Code)
	}
	os.Stdout.Write(out)
}

// mainRehook is `nexus-sprint rehook <ai> <services.json>`, the server's own call when its bus hook for ai claims the
// name (rehook.go); never an AI's: the driver runs only mcp-call.
func mainRehook(ai, servicesFile string) {
	if !filepath.IsAbs(servicesFile) {
		fmt.Fprintln(os.Stderr, "expected rehook, the AI's name and the server's services.json (an absolute path)")
		os.Exit(2)
	}
	data, err := readServices(servicesFile)
	if err != nil {
		fmt.Fprintf(os.Stderr, "the server's services file cannot be read: %v\n", err)
		os.Exit(2)
	}
	l, err := sprintLauncher(data)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
	ctx, cancel := context.WithTimeout(context.Background(), kRehookDeadline)
	defer cancel()
	r, err := rehook(ctx, ai, l, execRun)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
	os.Stdout.Write(r.Output)
	os.Exit(r.Code)
}

// whoLine is the line of `nova-sprint help <verb>` that says who runs the verb.
var whoLine = regexp.MustCompile(`(?m)^who: (.*)$`)

// whoRuns is who nova-sprint's own help says runs verb (its "who:" line, as words: worker, coordinator), or nil. nova-sprint
// names the row's recorded role in "hook in first", so a row once hooked as a worker is told --role worker even for a
// coordinator's verb (hold, land, stream add); hooking it in then would enrol it in the worker pool. A verb whose help
// does not say a worker runs it never hooks its caller in as a worker. Asking nova-sprint keeps a verb it adds right
// with no change here.
func whoRuns(ctx context.Context, l launcher, verb string, run runner) []string {
	help, err := run(ctx, append([]string{l.Sprint, "help"}, strings.Fields(verb)...), l.Env, l.Dir, nil)
	if err != nil || help.Code != 0 {
		return nil
	}
	m := whoLine.FindSubmatch(help.Output)
	if m == nil {
		return nil
	}
	var who []string
	for _, w := range strings.Fields(string(m[1])) {
		if w == "worker" || w == "coordinator" {
			who = append(who, w)
		}
	}
	return who
}

// identityFromShow answers identity with no flags from show's snapshot (cold: no sprint hook), as nova-sprint
// identity prints it; when show does not answer with a snapshot, refused is the answer.
func identityFromShow(ctx context.Context, l launcher, ai string, env []string, run runner, refused result) (result, error) {
	shown, err := run(ctx, l.argv(ai, "show", nil), env, l.Dir, nil)
	if err != nil || shown.Code != 0 {
		return refused, nil
	}
	if r, ok := identityOf(shown.Output); ok {
		return r, nil
	}
	return refused, nil
}

// workBoard is whether verb is the work board's (work add, next, done, block, unblock, list, drop, renew): its verbs
// take no file and need no sprint hook, only the caller on the bus, so the helper never hooks anyone in for them.
func workBoard(verb string) bool {
	return strings.HasPrefix(verb, "work ")
}

// kStarted begins the line nova-secrets exec prints on standard error before it becomes nova-sprint.
const kStarted = "SECRETS EXEC STARTING "

// startedLog is where that line goes instead of the AI's output: the helper's standard error, which the driver
// writes to the server's log.
var startedLog io.Writer = os.Stderr

// withoutStarted is out with nova-secrets' own first line taken off, and that line: the AI gets nova-sprint's
// output only.
func withoutStarted(out []byte) (rest, line []byte) {
	if !bytes.HasPrefix(out, []byte(kStarted)) {
		return out, nil
	}
	if i := bytes.IndexByte(out, '\n'); i >= 0 {
		return out[i+1:], out[:i+1]
	}
	return nil, out
}
