package main

// up runs without database credentials. nova-sprint 2.0.68 refuses an up that has them ("up is the one verb run
// without database credentials (each phase gets its own from nova-secrets): env -u NOVA_PG_ADMIN_PASSWORD -u
// NOVA_SPRINT_PG_PASSWORD nova-sprint up --as <ai>"), and every other verb runs under the sprint service's nova-secrets
// exec prefix, whose --only hands NOVA_SPRINT_PG_PASSWORD over. So for up the two names leave both the prefix's --only
// and the environment, and the environment gets the seat's whole nova-secrets configuration, NOVA_SECRETS_STORE, _SEAT,
// _KEY and _PINS, so each phase of up can draw its own credentials from that seat: nova-sprint refuses an incomplete
// one ("control-seat secrets configuration is incomplete"). Each is the service environment's own, else the prefix's
// flag (--store, --as, --key, --pins), else nova-secrets' documented default (nova-secrets --help), which is what the
// prefix's nova-secrets used for a flag it was not given. The Studio's sprint-run passes no --pins (2026-12-11).
// Every other verb's command and environment are unchanged.

import (
	"errors"
	"os"
	"path/filepath"
	"slices"
	"strings"
)

// dbCredentials are the database credentials up must not have.
var dbCredentials = []string{"NOVA_PG_ADMIN_PASSWORD", "NOVA_SPRINT_PG_PASSWORD"}

// hostname and userHome are the seams the unit tests replace: the seat's default and HOME's when the service has none.
var (
	hostname = os.Hostname
	userHome = os.UserHomeDir
)

// withoutDBCredentials is argv and env for up: the database credentials gone from the prefix's --only and from env,
// and the seat's nova-secrets configuration complete in env. The prefix is dropped when --only names nothing else
// (nova-secrets refuses an empty --only). argv is the launcher's l.argv for up. A prefix with more than one --only is
// refused: which one nova-secrets takes is its own business, and dropping names from the wrong one would hand up more.
func (l launcher) withoutDBCredentials(argv, env []string) ([]string, []string, error) {
	out := make([]string, 0, len(env)+4)
	for _, kv := range env {
		name, _, _ := strings.Cut(kv, "=")
		if !slices.Contains(dbCredentials, name) {
			out = append(out, kv)
		}
	}
	prefix := slices.Clone(l.Prefix)
	end := slices.Index(prefix, "--")
	if end < 0 {
		end = len(prefix)
	}
	flags := prefix[:end]

	home, ok := envValue(out, "HOME")
	if !ok {
		h, err := userHome()
		if err != nil {
			return nil, nil, errors.New("up: the sprint service names no HOME and this login has none, so the seat's nova-secrets configuration has no default")
		}
		home = h
	}
	config := filepath.Join(home, ".config", "nova-secrets")
	seat, err := setting(out, flags, "NOVA_SECRETS_SEAT", "--as", func() (string, error) {
		h, err := hostname()
		if err != nil || h == "" {
			return "", errors.New("up: the sprint service names no nova-secrets seat and the host has no name to default it from")
		}
		short, _, _ := strings.Cut(h, ".")
		return short, nil
	})
	if err != nil {
		return nil, nil, err
	}
	for _, s := range []struct {
		env, flag, def string
	}{
		{"NOVA_SECRETS_STORE", "--store", filepath.Join(config, "store")},
		{"NOVA_SECRETS_KEY", "--key", filepath.Join(config, seat+".key")},
		{"NOVA_SECRETS_PINS", "--pins", filepath.Join(config, "pins")},
	} {
		v, _ := setting(out, flags, s.env, s.flag, func() (string, error) { return s.def, nil })
		if !hasVar(out, s.env) {
			out = append(out, s.env+"="+v)
		}
	}
	if !hasVar(out, "NOVA_SECRETS_SEAT") {
		out = append(out, "NOVA_SECRETS_SEAT="+seat)
	}

	only := -1
	for i, a := range flags {
		if a == "--only" || strings.HasPrefix(a, "--only=") {
			if only >= 0 {
				return nil, nil, errors.New("up: the sprint service's nova-secrets prefix has more than one --only")
			}
			only = i
		}
	}
	if only >= 0 {
		at, names := only, ""
		if v, ok := strings.CutPrefix(flags[only], "--only="); ok {
			names = v
		} else if only+1 < end {
			at, names = only+1, flags[only+1]
		}
		kept := slices.DeleteFunc(strings.Split(names, ","), func(n string) bool { return slices.Contains(dbCredentials, n) || n == "" })
		if len(kept) == 0 {
			return append([]string(nil), argv[len(l.Prefix):]...), out, nil
		}
		if at == only {
			prefix[at] = "--only=" + strings.Join(kept, ",")
		} else {
			prefix[at] = strings.Join(kept, ",")
		}
	}
	return append(prefix, argv[len(l.Prefix):]...), out, nil
}

// setting is a nova-secrets setting: env's name, else the prefix flag's value, else def.
func setting(env, flags []string, name, flag string, def func() (string, error)) (string, error) {
	if v, ok := envValue(env, name); ok {
		return v, nil
	}
	if v, ok := flagValue(flags, flag); ok {
		return v, nil
	}
	return def()
}

// flagValue is flag's value in args, as "--flag value" or "--flag=value".
func flagValue(args []string, flag string) (string, bool) {
	for i, a := range args {
		if a == flag && i+1 < len(args) {
			return args[i+1], true
		}
		if v, ok := strings.CutPrefix(a, flag+"="); ok {
			return v, true
		}
	}
	return "", false
}

// envValue is name's value in env.
func envValue(env []string, name string) (string, bool) {
	for _, kv := range env {
		if v, ok := strings.CutPrefix(kv, name+"="); ok {
			return v, true
		}
	}
	return "", false
}

// hasVar is whether env sets name.
func hasVar(env []string, name string) bool {
	_, ok := envValue(env, name)
	return ok
}
