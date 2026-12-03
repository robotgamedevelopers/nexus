package main

// nexus_registry: nova-config for an AI inside Nexus, against the fleet's registry (PostgreSQL). It is nexus_secrets
// exec of one command: nova-config with the arguments the AI gives, the registry's address in NOVA_PG_DSN, its password
// from the server login's store in NOVA_PG_PASSWORD, and the AI as the actor every write is recorded under. Exit codes
// and messages are nova-config's own.

import (
	"cmp"
	"errors"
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
		"and with its capability registry.<kind>.<op> <kind> add|set|remove <name> [--<field> <value>]... [--reason <line>] [--dry-run]; " +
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
			return "registry." + args[0] + "." + op, nil
		}
	}
	return "", refused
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
