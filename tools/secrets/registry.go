package main

// nexus_registry: nova-config for an AI inside Nexus, against the fleet's registry (PostgreSQL). It is nexus_secrets
// exec of one command: nova-config with the arguments the AI gives, the registry's address in NOVA_PG_DSN, its password
// from the server login's store in NOVA_PG_PASSWORD, and the AI as the actor every write is recorded under. Exit codes
// and messages are nova-config's own.

import (
	"cmp"
	"encoding/json"
	"errors"
	"fmt"
	"path/filepath"
	"regexp"
	"slices"
	"strings"

	"nexus.local/capabilities"
)

// novaCommand is the one place a nexus tool names a nova-* command it runs: today the installed program on the
// server login's PATH (serverHost); when the Nexus executable carries the verb, its argv instead.
func novaCommand(name string) []string { return []string{name} }

// registryConfig is where the registry is (tools/capabilities Registry, which nexus_fleet reads the same way).
type registryConfig = capabilities.Registry

var defaultRegistry = capabilities.DefaultRegistry

func readRegistry(serverDir string) (registryConfig, error) {
	return capabilities.ReadRegistry(serverDir)
}

// registry runs nova-config args for ai and returns its output (values redacted) and exit status.
func registry(h storeExecHost, c registryConfig, ai string, args []string, project string, seconds int) (string, int) {
	if len(args) == 0 {
		return "nova-config: give its arguments in args, e.g. [\"machine\", \"list\"]\n", 2
	}
	h.environ = append(append([]string{}, h.environ...), "NOVA_PG_DSN="+c.DSN, "NOVA_ACTOR="+ai)
	argv := append([]string{"/bin/sh", "-c", c.PasswordScript(), "sh"}, novaCommand("nova-config")...)
	shape := inventoryShape(args)
	if shape != nil {
		args = []string{"inventory", "--list"}
	}
	text, status := storeExec(h, storeExecRequest{Only: []string{c.PasswordSecret}, Command: append(argv, args...),
		Cwd: cmp.Or(project, "/"), TimeoutSeconds: seconds}, project)
	// Only nova-config's own words: not the exec's start and exit lines around them.
	lines := strings.SplitAfter(text, "\n")
	if len(lines) > 0 && strings.HasPrefix(lines[0], "SECRETS EXEC STARTING ") {
		lines = lines[1:]
	}
	if n := len(lines); n > 0 && lines[n-1] == "" {
		lines = lines[:n-1]
	}
	if n := len(lines); n > 0 && strings.HasPrefix(lines[n-1], "SECRETS EXEC EXIT ") {
		lines = lines[:n-1]
	}
	text = strings.Join(lines, "")
	// A hint to run a nova-* command names the nexus_* call that runs it (capabilities.NexusHints).
	text = string(capabilities.NexusHints([]byte(text)))
	if shape != nil && status == 0 {
		shaped, err := shape(text)
		if err != nil {
			return err.Error() + "\n", 1
		}
		text = shaped
	}
	return text, status
}

// registryPermit is who a nexus_registry call runs for: ais.json's admin (adminAI, as the server decides it) runs
// nova-config with its arguments as given, as before; any other AI runs the calls that only read, and a write only
// with the server's tool-grants line for it (granted, tools/capabilities).
type registryPermit struct {
	admin   bool
	granted func(capability string) bool
	refuse  func(capability string) error // the refusal for one it lacks, naming who grants it (capabilities.Refusal)
}

// The global flags only the server sets: the registry's address (NOVA_PG_DSN), the actor a write is recorded under
// (NOVA_ACTOR), and friend watch's file. Go's flag package takes one dash or two, with or without "=".
var serverFlag = regexp.MustCompile(`^--?(pg|actor|output)(=|$)`)

// registryGrant is what nova-config args need from an AI that is not the admin: "" for a call that only reads
// (help, schema, inventory, history, <kind> list, <kind> show, each with its own arguments; friend watch is refused
// before this, errWatchStreams), the
// capability registry.<kind>.<op> for an add, set or remove, or an error for anything else.
func registryGrant(args []string) (string, error) {
	refused := errors.New("nova-config: without the admin mark an AI runs help, schema, inventory [--list | --host <name> | --group <name> | --hosts <a,b>], " +
		"history [<kind> [<name>]] [--since <t>] [--max <n>] [--json], <kind> list [--json], <kind> show <name> [--json], " +
		"and with its capability registry.<kind>.<op> <kind> add|set|remove <name> [--<field> <value>]... [--reason <line>] [--dry-run] " +
		"(a service row only by its own registry.service.set.<name> or registry.service.remove.<name>, and machine rows and service add never); " +
		capabilities.WayOut("adding the line \"<your AI name> registry.<kind>.<op>\" to the server's tool-grants", "the capability"))
	plain := func(v string) bool { return v != "" && !strings.HasPrefix(v, "-") }
	for _, a := range args {
		if serverFlag.MatchString(a) {
			return "", errors.New("nova-config: --pg, --actor and --output are set by nexus, never by an AI")
		}
	}
	if len(args) == 0 {
		return "", refused
	}
	rest := args[1:]
	switch args[0] {
	case "help":
		if len(rest) <= 2 && !slices.ContainsFunc(rest, func(v string) bool { return !plain(v) }) {
			return "", nil
		}
		return "", refused
	case "schema":
		if len(rest) == 0 {
			return "", nil
		}
		return "", refused
	case "inventory":
		if len(rest) == 0 || slices.Equal(rest, []string{"--list"}) ||
			len(rest) == 2 && (rest[0] == "--host" || rest[0] == "--group" || rest[0] == "--hosts") && plain(rest[1]) {
			return "", nil
		}
		return "", refused
	case "history":
		words := 0
		for i := 0; i < len(rest); i++ {
			switch a := rest[i]; {
			case a == "--json":
			case (a == "--since" || a == "--max") && i+1 < len(rest) && plain(rest[i+1]):
				i++
			case strings.HasPrefix(a, "--since=") || strings.HasPrefix(a, "--max="):
			case plain(a) && words < 2:
				words++
			default:
				return "", refused
			}
		}
		return "", nil
	}
	if !registryKinds[args[0]] || len(rest) == 0 {
		return "", refused
	}
	switch op, more := rest[0], rest[1:]; op {
	case "list":
		if len(more) == 0 || slices.Equal(more, []string{"--json"}) {
			return "", nil
		}
	case "show":
		if len(more) == 1 && plain(more[0]) || len(more) == 2 && plain(more[0]) && more[1] == "--json" {
			return "", nil
		}
	case "watch":
		if args[0] == "friend" && len(more) == 0 {
			return "", nil
		}
	case "add", "set", "remove":
		if len(more) > 0 && plain(more[0]) {
			return registryWriteGrant(args[0], op, more[0], more[1:])
		}
	}
	return "", refused
}

// adminOnlyWrite is the refusal of a write only the admin makes, whatever an AI is granted: what makes it so, and how
// to ask.
func adminOnlyWrite(what, why string) error {
	return errors.New("nova-config: " + what + " " + why + ", so only the AI marked admin in ais.json writes it and " +
		"no capability grants it; ask the admin AI with nexus_bus_send, naming the row, the change and what you need it for")
}

// serviceName is a service row's name as a capability can name it (tools/capabilities' grant identifier, less the
// prefix registry.service.<op>.).
var serviceName = regexp.MustCompile(`^[a-zA-Z0-9][a-zA-Z0-9._-]{0,99}$`)

// serviceSetFields are the fields an AI without the admin mark may set on a service row its capability names: whether
// and when the admin's command runs, never what it runs (argv, env), where (machine), as which seat (seat), with which
// secrets (keys) or where it writes (log). A service runs outside every wall as the fleet login, which is root on the
// fleet's machines (ai-root audits 2026-12-11, C3 and path 3).
var serviceSetFields = map[string]bool{"enabled": true, "every": true, "keepalive": true}

// providerAdminFields are a provider row's fields that say where its key goes (url, models_url, balance_url) and which
// secret is sent (key): the admin's alone, so no grant sends a secret of the store to an address an AI chose.
var providerAdminFields = map[string]bool{"url": true, "models_url": true, "balance_url": true, "key": true}

// registryWriteGrant is the capability a write needs from an AI that is not the admin, or the refusal of a write no
// capability allows:
//
//   - machine add, set and remove, friend add, set and remove, and service add: refused. A friend row is what an AI
//     is started with (its home, wall directories, git alias: policy/ai_identity.py). A machine row is a host the fleet's plays log into as
//     the fleet login and the runners it registers; a new service row is a new command run as that login.
//   - service set and remove: registry.service.<op>.<name>, the one row by name (the bare registry.service.<op> grants
//     no row), and set takes only --enabled true|false, --every, --keepalive, --reason and --dry-run (serviceSetFields).
//   - provider add and set: registry.provider.<op>, with no --url, --models_url, --balance_url or --key.
//   - every other kind: registry.<kind>.<op>, as before.
func registryWriteGrant(kind, op, name string, flags []string) (string, error) {
	switch {
	case kind == "machine":
		return "", adminOnlyWrite("machine "+op, "writes a host the fleet's plays log into as the fleet login (root) and the runners it registers")
	case kind == "friend":
		return "", adminOnlyWrite("friend "+op, "says what an AI is started with (its home, repository, wall's writable and readable "+
			"directories, git ssh alias and admin mark), which decides what it reaches outside its wall")
	case kind == "service" && op == "add":
		return "", adminOnlyWrite("service add", "makes a new command that the fleet login (root) runs outside every wall")
	case kind == "service":
		if !serviceName.MatchString(name) {
			return "", fmt.Errorf("nova-config: service %s %q: a capability names a service by letters, digits and . _ -, so this row is the admin's alone", op, name)
		}
		if op == "set" {
			if err := registryFlags("service set "+name, flags, serviceSetFields,
				"a service's command, machine, seat, secrets (keys), environment and log choose what runs as the fleet login (root)"); err != nil {
				return "", err
			}
		}
		return "registry.service." + op + "." + name, nil
	case kind == "provider" && op != "remove":
		for i := 0; i < len(flags); i++ {
			field, _, _ := strings.Cut(strings.TrimLeft(flags[i], "-"), "=")
			if strings.HasPrefix(flags[i], "-") && providerAdminFields[field] {
				return "", adminOnlyWrite("provider "+op+" --"+field, "says where a provider's secret key is sent")
			}
		}
	}
	return "registry." + kind + "." + op, nil
}

// registryFlags refuses flags, a write's command line after the row's name, unless each is one of fields (with its
// value), --reason <line> or --dry-run; --enabled takes true or false. Go's flag package reads one dash or two, with
// or without "=", and so does this.
func registryFlags(what string, flags []string, fields map[string]bool, why string) error {
	for i := 0; i < len(flags); i++ {
		a := flags[i]
		field, value, eq := strings.Cut(strings.TrimLeft(a, "-"), "=")
		switch {
		case !strings.HasPrefix(a, "-"):
			return fmt.Errorf("nova-config: %s: %q is no flag; the row's name comes once, before its flags", what, a)
		case field == "dry-run":
			if eq && value != "true" && value != "false" {
				return fmt.Errorf("nova-config: %s: --dry-run takes no value", what)
			}
			continue
		case field != "reason" && !fields[field]:
			return adminOnlyWrite(what+" --"+field, "is a field an AI without the admin mark does not set ("+why+
				"; it may set "+strings.Join(sortedKeys(fields), ", ")+")")
		}
		if !eq {
			if i+1 >= len(flags) {
				return fmt.Errorf("nova-config: %s: --%s wants a value", what, field)
			}
			i++
			value = flags[i]
		}
		if field == "enabled" && value != "true" && value != "false" {
			return fmt.Errorf("nova-config: %s: --enabled takes true or false", what)
		}
	}
	return nil
}

func sortedKeys(m map[string]bool) []string {
	keys := make([]string, 0, len(m))
	for k := range m {
		keys = append(keys, k)
	}
	slices.Sort(keys)
	return keys
}

// enabledService is the service row a write by an AI without the admin mark turns on (service set <name> ...
// --enabled true), or "" when it turns none on. Such a row's command is read before the write runs
// (aiWritableCommand), since it then runs as the fleet login.
func enabledService(args []string) string {
	if len(args) < 3 || args[0] != "service" || args[1] != "set" {
		return ""
	}
	for i, a := range args[3:] {
		field, value, eq := strings.Cut(strings.TrimLeft(a, "-"), "=")
		if field != "enabled" || !strings.HasPrefix(a, "-") {
			continue
		}
		if !eq && 3+i+1 < len(args) {
			value = args[3+i+1]
		}
		if value == "true" {
			return args[2]
		}
	}
	return ""
}

// sharedTempRoots are the directories every login, and so every AI, may write on a Mac or a Linux host.
var sharedTempRoots = []string{"/tmp", "/private/tmp", "/var/tmp", "/private/var/tmp", "/var/folders", "/private/var/folders", "/dev/shm"}

// aiWritablePath is whether p, an absolute path a service's command or environment names, is in a directory an AI may
// write: a temporary directory, an AI's nexus memory (…/.nexus/server/ais/<ai>/), or one of roots (the caller's own
// directory and its wall's writes).
func aiWritablePath(p string, roots []string) bool {
	p = filepath.Clean(p)
	if strings.Contains(p+"/", "/.nexus/server/ais/") {
		return true
	}
	for _, r := range append(slices.Clone(sharedTempRoots), roots...) {
		if r != "" && r != "/" && (p == r || strings.HasPrefix(p, strings.TrimSuffix(r, "/")+"/")) {
			return true
		}
	}
	return false
}

// aiWritableCommand reads `nova-config service show <name> --json` and names the first word of the row's command, or
// value of its environment, that is a path in a directory an AI may write (aiWritablePath): such a row, turned on,
// runs that AI's code as the fleet login. "" when there is none; an error when the row does not read.
func aiWritableCommand(show string, roots []string) (string, error) {
	var row struct {
		Items []struct {
			Fields struct {
				Argv []string          `json:"argv"`
				Env  map[string]string `json:"env"`
			} `json:"fields"`
		} `json:"items"`
	}
	if err := json.Unmarshal([]byte(show), &row); err != nil || len(row.Items) != 1 {
		return "", errors.New("nova-config: service show did not answer one row, so the command a write would turn on " +
			"is unknown and the write does not run; check the row with nexus_registry [\"service\", \"show\", <name>]")
	}
	f := row.Items[0].Fields
	words := slices.Clone(f.Argv)
	for _, v := range f.Env {
		words = append(words, v)
	}
	for _, w := range words {
		for _, part := range strings.FieldsFunc(w, func(r rune) bool { return r == '=' || r == ':' || r == ' ' || r == ',' }) {
			if filepath.IsAbs(part) && aiWritablePath(part, roots) {
				return part, nil
			}
		}
	}
	return "", nil
}

// The kinds of row nova-config keeps (its manual, tools/toolkit/assets/help.json).
var registryKinds = map[string]bool{"machine": true, "service": true, "friend": true, "harness": true, "provider": true,
	"model": true, "rented": true}

// allows is nil when who may run nova-config with args (registryPermit, registryGrant), else the one-line refusal.
func (who registryPermit) allows(args []string) error {
	if len(args) >= 2 && args[0] == "friend" && args[1] == "watch" {
		return errWatchStreams
	}
	if who.admin {
		return nil
	}
	grant, err := registryGrant(args)
	if err != nil {
		return err
	}
	if grant != "" && (who.granted == nil || !who.granted(grant)) {
		return errors.New("nova-config: " + strings.Join(args[:2], " ") + " " + who.refuse(grant).Error())
	}
	return nil
}

// errWatchStreams refuses nova-config friend watch for every AI: it streams until it is stopped, and a tool call
// returns once, so it ran to its timeout and came back as nexus_secrets exec's stop line, holding the calls made beside
// it (Emma, 2026-12-02). The calls that answer at once are named instead.
var errWatchStreams = errors.New(`nova-config: friend watch streams until it is stopped, and a tool call answers once, ` +
	`so nexus_registry refuses it. Read the AIs now with nexus_registry ["friend", "list"] (or ["friend", "show", <name>]), again when you need to see a change`)
