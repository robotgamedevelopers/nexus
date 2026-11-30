package main

// nexus_registry: nova-config for an AI inside Nexus, against the fleet's registry (PostgreSQL). It is nexus_secrets
// exec of one command: nova-config with the arguments the AI gives, the registry's address in NOVA_PG_DSN, its password
// from the server login's store in NOVA_PG_PASSWORD, and the AI as the actor every write is recorded under. Exit codes
// and messages are nova-config's own.

import (
	"cmp"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"strings"
)

// novaCommand is the one place a nexus tool names a nova-* command it runs: today the installed program on the
// server login's PATH (serverHost); when the Nexus executable carries the verb, its argv instead.
func novaCommand(name string) []string { return []string{name} }

// registryConfig is where the registry is: ~/.nexus/server/nova-registry.json when the server has one, else the
// fleet's control node on this machine.
type registryConfig struct {
	DSN            string `json:"dsn"`
	PasswordSecret string `json:"passwordSecret"`
}

var defaultRegistry = registryConfig{"postgres://nova_config@127.0.0.1:5432/nova?sslmode=disable", "NOVA_PG_CONFIG_PASSWORD"}

func readRegistry(serverDir string) (registryConfig, error) {
	c := defaultRegistry
	raw, err := os.ReadFile(filepath.Join(serverDir, "nova-registry.json"))
	if errors.Is(err, os.ErrNotExist) {
		return c, nil
	}
	if err != nil || json.Unmarshal(raw, &c) != nil || c.DSN == "" || !envName.MatchString(c.PasswordSecret) {
		return c, errors.New("CONFIG REFUSED: nova-registry.json in the server directory is not {\"dsn\": ..., \"passwordSecret\": NAME}")
	}
	return c, nil
}

// registry runs nova-config args for ai and returns its output (values redacted) and exit status.
func registry(h storeExecHost, c registryConfig, ai string, args []string, project string, seconds int) (string, int) {
	if len(args) == 0 {
		return "nova-config: give its arguments in args, e.g. [\"machine\", \"list\"]\n", 2
	}
	h.environ = append(append([]string{}, h.environ...), "NOVA_PG_DSN="+c.DSN, "NOVA_ACTOR="+ai)
	argv := append([]string{"/bin/sh", "-c", `NOVA_PG_PASSWORD="$` + c.PasswordSecret + `"; unset ` + c.PasswordSecret +
		`; export NOVA_PG_PASSWORD; exec "$@"`, "sh"}, novaCommand("nova-config")...)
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
	return strings.Join(lines, ""), status
}
