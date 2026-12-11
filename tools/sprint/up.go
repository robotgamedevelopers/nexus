package main

// up runs without database credentials. nova-sprint 2.0.68 refuses an up that has them ("up is the one verb run
// without database credentials (each phase gets its own from nova-secrets): env -u NOVA_PG_ADMIN_PASSWORD -u
// NOVA_SPRINT_PG_PASSWORD nova-sprint up --as <ai>"), and every other verb runs under the sprint service's nova-secrets
// exec prefix, whose --only hands NOVA_SPRINT_PG_PASSWORD over. So for up the two names leave both the prefix's --only
// and the environment, and the seat's nova-secrets configuration the prefix names (--store, --key, --as, --pins) goes
// into the environment as NOVA_SECRETS_STORE, _KEY, _SEAT and _PINS, so each phase of up can draw its own credentials
// from that seat. Every other verb's command and environment are unchanged.

import (
	"slices"
	"strings"
)

// dbCredentials are the database credentials up must not have.
var dbCredentials = []string{"NOVA_PG_ADMIN_PASSWORD", "NOVA_SPRINT_PG_PASSWORD"}

// seatFlags are the nova-secrets exec flags that name the seat's configuration, and the variable each defaults from.
var seatFlags = []struct{ flag, env string }{
	{"--store", "NOVA_SECRETS_STORE"},
	{"--key", "NOVA_SECRETS_KEY"},
	{"--as", "NOVA_SECRETS_SEAT"},
	{"--pins", "NOVA_SECRETS_PINS"},
}

// withoutDBCredentials is argv and env for up: the database credentials gone from the prefix's --only and from env,
// the seat's configuration added to env where env does not name it already. The prefix is dropped when --only names
// nothing else (nova-secrets refuses an empty --only). argv is the launcher's l.argv for up.
func (l launcher) withoutDBCredentials(argv, env []string) ([]string, []string) {
	out := make([]string, 0, len(env)+len(seatFlags))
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
	for _, s := range seatFlags {
		if v, ok := flagValue(prefix[:end], s.flag); ok && !hasVar(out, s.env) {
			out = append(out, s.env+"="+v)
		}
	}
	empty := false
	for i := 0; i < end; i++ {
		var names string
		switch {
		case prefix[i] == "--only" && i+1 < end:
			i++
			names = prefix[i]
		case strings.HasPrefix(prefix[i], "--only="):
			names = strings.TrimPrefix(prefix[i], "--only=")
		default:
			continue
		}
		kept := slices.DeleteFunc(strings.Split(names, ","), func(n string) bool { return slices.Contains(dbCredentials, n) })
		empty = len(kept) == 0
		if strings.HasPrefix(prefix[i], "--only=") {
			prefix[i] = "--only=" + strings.Join(kept, ",")
		} else {
			prefix[i] = strings.Join(kept, ",")
		}
	}
	if empty {
		prefix = nil
	}
	return append(prefix, argv[len(l.Prefix):]...), out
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

// hasVar is whether env sets name.
func hasVar(env []string, name string) bool {
	return slices.ContainsFunc(env, func(kv string) bool { return strings.HasPrefix(kv, name+"=") })
}
