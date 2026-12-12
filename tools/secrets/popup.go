package main

import (
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"regexp"
	"slices"
	"strings"
	"syscall"
)

var slotName = regexp.MustCompile("^[a-zA-Z0-9_][a-zA-Z0-9_.-]{0,63}$")

// The caller has already checked the session with the live server. Scope is
// represented by two path components so that similarly named pairs never alias.
func popup(args []string, input io.Reader, output io.Writer) error {
	noCore() // before the value set reads or show decrypts
	invalid := errors.New("invalid vault operation")
	if len(args) < 4 || len(args) > 5 || !filepath.IsAbs(args[0]) || !slotName.MatchString(args[1]) || !slotName.MatchString(args[2]) {
		return invalid
	}
	action := args[3]
	if action == "names" {
		if len(args) != 4 {
			return invalid
		}
	} else if (action != "show" && action != "set") || len(args) != 5 || !envName.MatchString(args[4]) || len(args[4]) > 128 {
		return invalid
	}
	err := lockedSlot(args[0], args[1], args[2], action == "set", input, func(t tool) error {
		return popupAction(t, args, output)
	})
	if action == "names" && errors.Is(err, os.ErrNotExist) {
		_, err = io.WriteString(output, "NEXUS-VAULT 0\n")
	}
	return err
}

func lockedSlot(root, ai, account string, write bool, input io.Reader, fn func(tool) error) error {
	if !filepath.IsAbs(root) || !slotName.MatchString(ai) || !slotName.MatchString(account) {
		return errors.New("invalid vault binding")
	}
	bin, err := os.Executable()
	if err != nil {
		return err
	}
	bin, err = filepath.EvalSymlinks(bin)
	if err != nil {
		return err
	}
	bin = filepath.Dir(bin)
	dir := root
	for _, part := range []string{"vault", ai, account} {
		dir = filepath.Join(dir, part)
		if write {
			if err = os.Mkdir(dir, 0700); err != nil && !os.IsExist(err) {
				return err
			}
		}
		info, err := os.Lstat(dir)
		if os.IsNotExist(err) {
			return os.ErrNotExist
		}
		if err != nil || !info.IsDir() || info.Mode().Perm()&0077 != 0 || info.Sys().(*syscall.Stat_t).Uid != uint32(os.Geteuid()) {
			return errors.New("invalid vault directory")
		}
	}
	// Directory locks also cover a slot's first initialization.
	lock, err := os.Open(dir)
	if err != nil {
		return err
	}
	defer lock.Close()
	flag := syscall.LOCK_SH
	if write {
		flag = syscall.LOCK_EX
	}
	if err = syscall.Flock(int(lock.Fd()), flag); err != nil {
		return err
	}
	fixed := func(name string) (string, error) {
		switch name {
		case "git":
			return "/usr/bin/git", nil
		case "sops", "age-keygen":
			return filepath.Join(bin, "nexus-"+name), nil
		}
		return "", errors.New("unknown vault dependency")
	}
	t := tool{stdin: input, stdout: io.Discard, stderr: io.Discard, lookPath: fixed, rename: renameSynced,
		environ: []string{"HOME=" + dir, "PATH=/usr/bin:/bin", "NOVA_SECRETS_SEAT=owner",
			"GIT_AUTHOR_NAME=Nexus", "GIT_AUTHOR_EMAIL=nexus@localhost", "GIT_COMMITTER_NAME=Nexus", "GIT_COMMITTER_EMAIL=nexus@localhost",
			"GIT_CONFIG_GLOBAL=/dev/null", "GIT_CONFIG_NOSYSTEM=1", "GIT_TERMINAL_PROMPT=0",
			"GIT_CONFIG_COUNT=1", "GIT_CONFIG_KEY_0=core.hooksPath", "GIT_CONFIG_VALUE_0=/dev/null"}}
	t.run = func(in io.Reader, env []string, cwd, program string, argv ...string) ([]byte, error) {
		path, err := fixed(program)
		if err != nil {
			return nil, err
		}
		return runProgram(in, env, cwd, path, argv...)
	}
	return fn(t)
}

func popupAction(t tool, args []string, output io.Writer) error {
	action := args[3]
	invalid := errors.New("invalid vault content")
	var payload string
	switch action {
	case "set":
		if err := t.set([]string{args[4]}); err != nil {
			return err
		}
	case "show":
		opts, _, err := t.parse("exec", []string{"--only", args[4]}, 0, true)
		if err != nil {
			return err
		}
		values, err := t.decrypt(opts, opts.as)
		if err != nil {
			return err
		}
		payload = values[args[4]]
		if payload == "" || len(payload) > maxValue {
			return invalid
		}
	case "names":
		if _, err := os.Lstat(filepath.Join(t.configDir(), "store")); os.IsNotExist(err) {
			break
		}
		opts, _, err := t.parse("names", nil, 0, false)
		if err != nil {
			return err
		}
		seen := map[string]bool{}
		var names []string
		for _, file := range []string{opts.as + ".yaml", opts.as + ".grants.yaml"} {
			top, found, err := plainTop(opts, file)
			if err != nil {
				return err
			}
			if !found {
				continue
			}
			for i := 0; i+1 < len(top.Content); i += 2 {
				name := top.Content[i].Value
				if name == "sops" || !envName.MatchString(name) {
					continue
				}
				if seen[name] {
					return invalid
				}
				seen[name] = true
				names = append(names, name)
			}
		}
		slices.Sort(names)
		payload = strings.Join(names, "\n")
		if len(payload) > maxValue {
			return invalid
		}
	}
	if _, err := fmt.Fprintf(output, "NEXUS-VAULT %d\n", len(payload)); err != nil {
		return err
	}
	_, err := io.WriteString(output, payload)
	return err
}
