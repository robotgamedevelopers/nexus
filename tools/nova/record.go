package main

import (
	"bytes"
	"errors"
	"io"
	"os"
	"path/filepath"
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
// (tools/secrets registry.go).
func withRegistry(server, ai, self, fleet string, args, env []string) (string, []string, []string, error) {
	reg, err := capabilities.ReadRegistry(server)
	if err != nil {
		return "", nil, nil, err
	}
	if self == "" {
		return "", nil, nil, errors.New("the record needs the server's packaged nexus-secrets, and this helper's own path is unknown")
	}
	dir := filepath.Dir(self)
	secrets := filepath.Join(dir, "nexus-secrets")
	if info, err := os.Stat(secrets); err != nil || !info.Mode().IsRegular() || info.Mode()&0o111 == 0 {
		return "", nil, nil, errors.New("the record needs the server's packaged nexus-secrets beside nexus-nova, and there is none")
	}
	argv := []string{"exec", "--only", reg.PasswordSecret}
	if sops := filepath.Join(dir, "nexus-sops"); executableFile(sops) {
		argv = append(argv, "--sops", sops)
	}
	argv = append(append(argv, "--", "/bin/sh", "-c", reg.PasswordScript(), "sh", fleet), args...)
	env = append(append([]string(nil), env...), "NOVA_PG_DSN="+reg.DSN, "NOVA_ACTOR="+ai)
	return secrets, argv, env, nil
}

// registryExec is how a server service reaches the fleet's registry: `nexus-nova registry-exec <server directory> --
// <command> [<args>...]` becomes the packaged nexus-secrets exec of command, with the registry's address in NOVA_PG_DSN
// and its password, from the server login's store, as NOVA_PG_PASSWORD (withRegistry, as nexus_fleet and
// nexus_registry reach it). It is the friend directory's way in (`nova-config friend watch`, docs/policy.md): a
// connection that carries a password, so the registry's PostgreSQL needs no trust line, which would let any process
// on the machine, a walled AI's among them, in as any role. The password is in no file and no environment an AI reads.
// It returns the program to exec, its argv (argv[0] its name) and environment.
func registryExec(args []string, self string, env []string) (string, []string, []string, error) {
	if len(args) < 3 || !filepath.IsAbs(args[0]) || args[1] != "--" || !filepath.IsAbs(args[2]) {
		return "", nil, nil, errors.New("usage: nexus-nova registry-exec <server directory> -- <absolute path of the command> [<args>...]")
	}
	var kept []string
	for _, kv := range env {
		if name, _, _ := strings.Cut(kv, "="); name != "NOVA_PG_DSN" && name != "NOVA_PG_PASSWORD" {
			kept = append(kept, kv)
		}
	}
	path, argv, env, err := withRegistry(filepath.Clean(args[0]), "nexus-server", self, args[2], args[3:], kept)
	if err != nil {
		return "", nil, nil, err
	}
	return path, append([]string{filepath.Base(path)}, argv...), env, nil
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
