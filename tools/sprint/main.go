// nexus-sprint runs nova-sprint's own verbs for a Nexus AI, as that AI, from the host side.
//
// The AI's shell cannot run nova-sprint: every verb but help, show and queue needs the acting name on the bus and the
// sprint store's credentials, and neither is (or may be) in the AI's sandbox. This helper runs on the host, outside the
// sandbox, with exactly the environment the server's own sprint service has: it reads the service record that runs
// `nova-sprint run` from ~/.nexus/server/services.json (its nova-secrets exec prefix, its environment and its
// directory) and runs `nova-sprint <verb> <args> --as <caller>` the same way. No value from that record reaches the AI;
// only nova-sprint's own output does.
//
//	nexus-sprint mcp-call <ai>    the MCP request ({"verb", "args", "stdin"}) on standard input
//
// It is a thin wrapper: nova-sprint's output is returned as it printed it, and its exit status is this helper's. The
// one thing it adds is the bus presence of an AI that lives in Nexus: the server keeps the AI's nova-bus hook, and when
// that hook has been started again nova-sprint refuses with "hook in first"; the helper then runs the hook verb it
// names for the caller (its role as nova-sprint named it) and the verb once more, and says so in the output.
package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"os/user"
	"path/filepath"
	"regexp"
	"slices"
	"strings"
	"time"
)

// verbs are the nova-sprint verbs an AI runs as a worker or coordinator (nova-sprint help). The three service verbs,
// run, worker and dash, are not here: the server's services run them, never an AI's call.
var verbs = []string{
	"next", "check", "up", "hook", "wake", "unhook", "help", "version",
	"take", "finish", "read", "report", "release", "beat", "show", "queue",
	"stream add", "stream set", "stream remove", "add", "judge", "land", "hold", "unhold", "retire", "priority",
	"drop", "relink", "replace", "policy set", "policy activate", "policy show", "policy check",
	"stop", "start", "stats reset", "identity", "backup", "restore", "clear",
}

// cold verbs take no acting name (help and version run anywhere, before the bus).
var cold = []string{"help", "version"}

// kDeadline is under the driver's MCP timeout (11 minutes), so a verb that runs long is ended here, and says so.
const kDeadline = 10 * time.Minute

// kMaxOutput bounds what is returned to the AI.
const kMaxOutput = 1 << 20

var aiName = regexp.MustCompile(`^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$`)

type request struct {
	Verb  string   `json:"verb"`
	Args  []string `json:"args"`
	Stdin *string  `json:"stdin"`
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
	if !slices.Contains(verbs, r.Verb) {
		return fmt.Errorf("unknown nova-sprint verb %q; the verbs are: %s (run, worker and dash are the server's services)", r.Verb, strings.Join(verbs, ", "))
	}
	for _, a := range r.Args {
		if a == "--as" || strings.HasPrefix(a, "--as=") {
			return errors.New("--as is the calling AI, set by Nexus; leave it out")
		}
		if strings.HasPrefix(a, "--internal") {
			return fmt.Errorf("%s is nova-sprint's own internal mode, not a verb", a)
		}
		if strings.ContainsRune(a, 0) {
			return errors.New("an argument holds a NUL byte")
		}
	}
	if r.Stdin != nil && r.Verb != "wake" && r.Verb != "add" && r.Verb != "policy set" && r.Verb != "policy check" {
		return fmt.Errorf("stdin is only for wake, add, policy set and policy check, not %s", r.Verb)
	}
	return nil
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
	return launcher{}, errors.New("no enabled service in ~/.nexus/server/services.json runs `nova-sprint run`, so this host has no sprint for the tool to act in")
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
func call(ctx context.Context, ai string, in io.Reader, l launcher, run runner) (result, error) {
	if !aiName.MatchString(ai) {
		return result{}, errors.New("the calling AI's name is not a nova-bus name")
	}
	body, err := io.ReadAll(io.LimitReader(in, kMaxOutput+1))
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
	var stdin []byte
	if r.Stdin != nil {
		stdin = []byte(*r.Stdin)
	}
	env := l.Env
	if !slices.Contains(cold, r.Verb) {
		env = append(slices.Clone(env), "NOVA_SPRINT_AS="+ai)
	}
	first, err := run(ctx, l.argv(ai, r.Verb, r.Args), env, l.Dir, stdin)
	if err != nil || first.Code != 1 || r.Verb == "hook" {
		return first, err
	}
	role := hookIn(first.Output, ai)
	if role == "" {
		return first, nil
	}
	hooked, err := run(ctx, l.argv(ai, "hook", []string{"--role", role}), env, l.Dir, nil)
	if err != nil {
		return first, err
	}
	if hooked.Code != 0 {
		return result{Output: append(append(first.Output, "\nnexus: the hook it names was run for you, and refused:\n"...), hooked.Output...), Code: hooked.Code}, nil
	}
	again, err := run(ctx, l.argv(ai, r.Verb, r.Args), env, l.Dir, stdin)
	if err != nil {
		return again, err
	}
	note := fmt.Sprintf("nexus: your Nexus session's bus hook had started again, so nova-sprint hook --as %s --role %s was run first:\n", ai, role)
	again.Output = append(append([]byte(note), hooked.Output...), append([]byte("\n"), again.Output...)...)
	return again, nil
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
	var exit *exec.ExitError
	if errors.As(err, &exit) {
		return result{Output: out.Bytes(), Code: exit.ExitCode()}, nil
	}
	if err != nil {
		return result{}, fmt.Errorf("nova-sprint could not be run: %v", err)
	}
	return result{Output: out.Bytes()}, nil
}

func servicesFile() (string, error) {
	u, err := user.Current()
	if err != nil {
		return "", err
	}
	return filepath.Join(u.HomeDir, ".nexus", "server", "services.json"), nil
}

func main() {
	if len(os.Args) != 3 || os.Args[1] != "mcp-call" {
		fmt.Fprintln(os.Stderr, "expected mcp-call and the calling AI's name")
		os.Exit(2)
	}
	path, err := servicesFile()
	var data []byte
	if err == nil {
		data, err = os.ReadFile(path)
	}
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
	r, err := call(ctx, os.Args[2], os.Stdin, l, execRun)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
	out := r.Output
	if len(out) > kMaxOutput {
		out = append(out[:kMaxOutput:kMaxOutput], "\n(nova-sprint's output was cut at 1 MiB)\n"...)
	}
	if r.Code != 0 {
		os.Stderr.Write(out)
		fmt.Fprintf(os.Stderr, "\nnova-sprint exited %d\n", r.Code)
		os.Exit(r.Code)
	}
	os.Stdout.Write(out)
}
