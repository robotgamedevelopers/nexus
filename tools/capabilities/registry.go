package capabilities

import (
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"regexp"
)

// Registry is where the fleet's registry (nova-config's PostgreSQL) is, for every helper that reads the record:
// nexus_registry (tools/secrets) and nexus_fleet's verbs that read it (tools/nova), so both reach it the same way.
// It is ~/.nexus/server/nova-registry.json when the server has one, else the fleet's control node on this machine.
type Registry struct {
	DSN string `json:"dsn"`
	// PasswordSecret is the name, in the server login's nova-secrets store, of the registry's password; a command
	// gets it as NOVA_PG_PASSWORD.
	PasswordSecret string `json:"passwordSecret"`
}

// DefaultRegistry is the registry when the server has no nova-registry.json.
var DefaultRegistry = Registry{"postgres://nova_config@127.0.0.1:5432/nova?sslmode=disable", "NOVA_PG_CONFIG_PASSWORD"}

var secretName = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_]*$`)

// ReadRegistry reads serverDir's nova-registry.json (ReadOwned), or DefaultRegistry when there is none.
func ReadRegistry(serverDir string) (Registry, error) {
	c := DefaultRegistry
	raw, err := ReadOwned(filepath.Join(serverDir, "nova-registry.json"), 64<<10)
	if errors.Is(err, os.ErrNotExist) {
		return c, nil
	}
	if err != nil {
		return c, errors.New("CONFIG REFUSED: nova-registry.json in the server directory must be this login's, writable by no one else: " + err.Error())
	}
	if json.Unmarshal(raw, &c) != nil || c.DSN == "" || !secretName.MatchString(c.PasswordSecret) {
		return c, errors.New("CONFIG REFUSED: nova-registry.json in the server directory is not {\"dsn\": ..., \"passwordSecret\": NAME}")
	}
	return c, nil
}

// PasswordScript is the shell program that hands the registry's password to a command as NOVA_PG_PASSWORD, from the
// secret nova-secrets exec put in its environment, which it then unsets: run it as
// sh -c <script> sh <command> <args>....
func (r Registry) PasswordScript() string {
	return `NOVA_PG_PASSWORD="$` + r.PasswordSecret + `"; unset ` + r.PasswordSecret + `; export NOVA_PG_PASSWORD; exec "$@"`
}
