package main

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"slices"
	"strings"

	"nexus.local/capabilities"
)

// readsRecord is whether a nova-fleet call reads the fleet's record (nova-config, in the registry's PostgreSQL): rented
// lists its rented rows, and up and every play run an inventory script that execs nova-config inventory. plays, show,
// help and commit-guard read only what nova-fleet carries, and check says what the control node lacks, the store's
// password among it, so it runs as it is.
func readsRecord(cmd command) bool {
	if cmd.Program != "nova-fleet" || len(cmd.Args) == 0 {
		return false
	}
	switch cmd.Args[0] {
	case "plays", "show", "help", "commit-guard", "check":
		return false
	}
	return true
}

// fleetServer is the server's directory and the AI's name from nexus_fleet's context ([--admin] <fleet-config> <AI>),
// which the driver gives from the server's binding; ok is false when the session has no fleet binding.
func fleetServer(context []string) (server, ai string, ok bool) {
	if len(context) > 0 && context[0] == "--admin" {
		context = context[1:]
	}
	if len(context) != 2 || !filepath.IsAbs(context[0]) || filepath.Base(context[0]) != "fleet-config" || context[1] == "" {
		return "", "", false
	}
	return filepath.Dir(context[0]), context[1], true
}

// withRegistry is nova-fleet's command line run through the packaged nova-secrets exec (nexus-secrets beside this
// helper) with the registry's address in NOVA_PG_DSN, its password from the server login's store handed over as
// NOVA_PG_PASSWORD, and the AI as the actor a write is recorded under: as nexus_registry runs nova-config
// (tools/secrets registry.go). secrets are the names the call asked for besides (withSecrets).
func withRegistry(server, ai, self, fleet string, args, env, secrets []string) (string, []string, []string, error) {
	reg, err := capabilities.ReadRegistry(server)
	if err != nil {
		return "", nil, nil, err
	}
	path, argv, err := withSecrets(self, secrets, []string{reg.PasswordSecret},
		"/bin/sh", append([]string{"-c", reg.PasswordScript(), "sh", fleet}, args...))
	if err != nil {
		return "", nil, nil, err
	}
	env = append(append([]string(nil), env...), "NOVA_PG_DSN="+reg.DSN, "NOVA_ACTOR="+ai)
	return path, argv, env, nil
}

// withSecrets is program run through the packaged nova-secrets exec (nexus-secrets beside this helper) with the server
// login's store handing it secrets and own: secrets are the AI's names, whose values a play reads from its environment
// and which come back in its output as <NAME> (maskRun, as nexus_secrets exec redacts them); own are nexus's (the
// registry's password), which no play prints. With no secrets the command is exec'd as it was, unmasked.
func withSecrets(self string, secrets, own []string, program string, args []string) (string, []string, error) {
	if self == "" {
		return "", nil, errors.New("the record and a play's secrets need the server's packaged nexus-secrets, and this helper's own path is unknown")
	}
	dir := filepath.Dir(self)
	path := filepath.Join(dir, "nexus-secrets")
	if !executableFile(path) {
		return "", nil, errors.New("the record and a play's secrets need the server's packaged nexus-secrets beside nexus-nova, and there is none")
	}
	names := append([]string(nil), own...)
	for _, n := range secrets {
		if !slices.Contains(names, n) {
			names = append(names, n)
		}
	}
	argv := []string{"exec", "--only", strings.Join(names, ",")}
	if sops := filepath.Join(dir, "nexus-sops"); executableFile(sops) {
		argv = append(argv, "--sops", sops)
	}
	argv = append(argv, "--")
	if len(secrets) > 0 {
		argv = append(argv, self, maskRunVerb, strings.Join(secrets, ","), "--")
	}
	return path, append(append(argv, program), args...), nil
}

// maskRunVerb is nexus-nova's own step between nova-secrets exec and a play handed secrets:
//
//	nexus-nova mask-run <NAME,...> -- <program> [args...]
//
// It runs the program with its environment as it is and passes its output on a line at a time with each named value
// replaced by <NAME>, the longest first (one value can hold another), and exits with the program's status.
const maskRunVerb = "mask-run"

func maskRun(ctx context.Context, args, env []string, run runner, out io.Writer) int {
	if len(args) < 3 || args[1] != "--" {
		fmt.Fprintln(out, "nexus-nova: mask-run <NAME,...> -- <program> [args...]")
		return 2
	}
	values := map[string]string{}
	for _, name := range strings.Split(args[0], ",") {
		for _, kv := range env {
			if k, v, _ := strings.Cut(kv, "="); k == name && v != "" {
				values[name] = v
			}
		}
	}
	m := &maskFilter{to: out, values: values}
	code, err := run(ctx, args[2], "", args[3:], env, m)
	m.flush()
	if err != nil {
		fmt.Fprintf(out, "nexus-nova: mask-run: could not run %s: %v\n", filepath.Base(args[2]), err)
		return 2
	}
	return code
}

// maskFilter passes output on a line at a time, each named value in it replaced by <NAME>; a line longer than
// hintLine goes on masked as it stands.
type maskFilter struct {
	to     io.Writer
	values map[string]string
	line   []byte
}

func (f *maskFilter) mask(b []byte) []byte {
	names := make([]string, 0, len(f.values))
	for n := range f.values {
		names = append(names, n)
	}
	slices.SortFunc(names, func(a, b string) int { return len(f.values[b]) - len(f.values[a]) })
	text := string(b)
	for _, n := range names {
		text = strings.ReplaceAll(text, f.values[n], "<"+n+">")
	}
	return []byte(text)
}

func (f *maskFilter) Write(p []byte) (int, error) {
	f.line = append(f.line, p...)
	for {
		i := bytes.IndexByte(f.line, '\n')
		if i < 0 {
			break
		}
		if _, err := f.to.Write(f.mask(f.line[:i+1])); err != nil {
			return len(p), err
		}
		f.line = f.line[i+1:]
	}
	if len(f.line) > hintLine {
		_, err := f.to.Write(f.mask(f.line))
		f.line = nil
		return len(p), err
	}
	return len(p), nil
}

func (f *maskFilter) flush() {
	if len(f.line) > 0 {
		_, _ = f.to.Write(f.mask(f.line))
		f.line = nil
	}
}

func executableFile(p string) bool {
	info, err := os.Stat(p)
	return err == nil && info.Mode().IsRegular() && info.Mode()&0o111 != 0
}

// kStarted begins the line nova-secrets exec prints before it becomes the command (its seat, key count and command,
// never a value): the server's business, not the AI's.
const kStarted = "SECRETS EXEC STARTING "

// startedFilter passes everything on but a first line that is nova-secrets exec's own; flush passes on what it held
// when the output ended inside that line's first bytes.
type startedFilter struct {
	to      io.Writer
	head    []byte
	decided bool
}

func (f *startedFilter) Write(p []byte) (int, error) {
	if f.decided {
		return f.to.Write(p)
	}
	f.head = append(f.head, p...)
	n := min(len(f.head), len(kStarted))
	if !bytes.Equal(f.head[:n], []byte(kStarted[:n])) {
		f.decided = true
		_, err := f.to.Write(f.head)
		f.head = nil
		return len(p), err
	}
	i := bytes.IndexByte(f.head, '\n')
	if i < 0 {
		return len(p), nil
	}
	f.decided = true
	_, err := f.to.Write(f.head[i+1:])
	f.head = nil
	return len(p), err
}

func (f *startedFilter) flush() error {
	if f.decided || len(f.head) == 0 {
		return nil
	}
	f.decided = true
	_, err := f.to.Write(f.head)
	f.head = nil
	return err
}

// hintFilter passes the command's output on a line at a time, each with its nova-* hints as nexus_* calls
// (capabilities.NexusHints), so a long play still streams line by line; flush passes on a last line with no newline.
// A line longer than hintLine goes on as it is.
type hintFilter struct {
	to   io.Writer
	line []byte
}

const hintLine = 64 << 10

func (f *hintFilter) Write(p []byte) (int, error) {
	f.line = append(f.line, p...)
	for {
		i := bytes.IndexByte(f.line, '\n')
		if i < 0 {
			break
		}
		if _, err := f.to.Write(capabilities.NexusHints(f.line[:i+1])); err != nil {
			return len(p), err
		}
		f.line = f.line[i+1:]
	}
	if len(f.line) > hintLine {
		_, err := f.to.Write(f.line)
		f.line = nil
		return len(p), err
	}
	return len(p), nil
}

func (f *hintFilter) flush() {
	if len(f.line) > 0 {
		_, _ = f.to.Write(capabilities.NexusHints(f.line))
		f.line = nil
	}
}
