package capabilities

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"syscall"
)

var grantIdentifier = regexp.MustCompile("^[a-zA-Z0-9][a-zA-Z0-9._-]{0,127}$")

// The server chooses the principal. Read the operator's ACL at mutation time so
// revocation also applies to drivers already connected.
func Granted(dir, principal, capability string) bool {
	return grantsOf(dir, principal)[capability]
}

// grantsOf is every capability tool-grants in dir gives principal, read once. A file that is missing, not a regular
// file of this login's that only it can read, larger than 64 KiB, or holding any line that is not "<principal>
// <capability>" grants nothing: nil.
func grantsOf(dir, principal string) map[string]bool {
	if !grantIdentifier.MatchString(principal) {
		return nil
	}
	f, err := os.OpenFile(filepath.Join(dir, "tool-grants"), os.O_RDONLY|syscall.O_NOFOLLOW|syscall.O_NONBLOCK, 0)
	if err != nil {
		return nil
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil || !info.Mode().IsRegular() || info.Mode().Perm()&0077 != 0 {
		return nil
	}
	st, ok := info.Sys().(*syscall.Stat_t)
	if !ok || st.Uid != uint32(os.Geteuid()) || st.Nlink != 1 {
		return nil
	}
	raw, err := io.ReadAll(io.LimitReader(f, 65537))
	if err != nil || len(raw) > 65536 {
		return nil
	}
	held := map[string]bool{}
	for _, line := range bytes.Split(raw, []byte("\n")) {
		row := strings.TrimSpace(string(line))
		if row == "" || strings.HasPrefix(row, "#") {
			continue
		}
		fields := strings.Fields(row)
		if len(fields) != 2 || !grantIdentifier.MatchString(fields[0]) || !grantIdentifier.MatchString(fields[1]) {
			return nil
		}
		if fields[0] == principal {
			held[fields[1]] = true
		}
	}
	return held
}

// SecretsExec is the grant that hands an AI other than the admin any secret by name, for a command of its own choosing
// (nexus_secrets exec with only and command, and nexus_fleet's secrets): "stella secrets.exec".
//
// SecretsExecName and a secret's name is the same grant for that one name only: "stella
// secrets.exec-name.AWS_ACCESS_KEY_ID". It cannot be read as a named job's grant (secrets.exec.<job>), which always
// has "secrets.exec." before the job, nor as any other secrets.<action> grant.
const (
	SecretsExec     = "secrets.exec"
	SecretsExecName = "secrets.exec-name."
)

// secretNameOnly is a secret's name as nova-secrets takes it: letters, digits and _, not first a digit.
var secretNameOnly = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_]*$`)

// SecretsRefusal is nil when principal may run a command handed every one of names: it holds SecretsExec, or a
// SecretsExecName line for each name. Otherwise it is the refusal, decided from tool-grants alone, never from a store
// (an AI learns nothing of what a store holds): SecretsExec's when the AI holds no name of its own or asks a name that
// cannot be one, else that of the first name asked outside its lines.
func SecretsRefusal(dir, principal string, names []string) error {
	held := grantsOf(dir, principal)
	if held[SecretsExec] {
		return nil
	}
	scoped := false
	for capability := range held {
		scoped = scoped || strings.HasPrefix(capability, SecretsExecName)
	}
	if !scoped {
		return Refusal(dir, principal, SecretsExec)
	}
	for _, name := range names {
		if !secretNameOnly.MatchString(name) || !grantIdentifier.MatchString(SecretsExecName+name) {
			return Refusal(dir, principal, SecretsExec)
		}
		if !held[SecretsExecName+name] {
			return Refusal(dir, principal, SecretsExecName+name)
		}
	}
	return nil
}

// ReadOwned reads a file the server keeps for a helper (its services, its registry settings, a config store's state):
// a regular file, not a link, owned by this login and writable by no one else, of at most limit bytes. A file that is
// absent is os.ErrNotExist; any other is refused, so what another login or an AI could write is never taken as the
// server's word.
func ReadOwned(path string, limit int64) ([]byte, error) {
	f, err := os.OpenFile(path, os.O_RDONLY|syscall.O_NOFOLLOW|syscall.O_NONBLOCK, 0)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil {
		return nil, err
	}
	st, ok := info.Sys().(*syscall.Stat_t)
	if !info.Mode().IsRegular() || info.Mode().Perm()&0022 != 0 || !ok || st.Uid != uint32(os.Geteuid()) {
		return nil, errors.New(path + " is not a file of this login's that only it can write")
	}
	raw, err := io.ReadAll(io.LimitReader(f, limit+1))
	if err != nil {
		return nil, err
	}
	if int64(len(raw)) > limit {
		return nil, errors.New(path + " is too large")
	}
	return raw, nil
}

// Refusal is the one line an AI is given for a capability it does not hold: which capability, who grants it, the
// exact line that grants it and where, and how to ask. A refusal that names no way out leaves the AI at a dead end
// (2026-12-01: "requires explicit sandbox.run capability" on every AI, with no word of who could grant it).
// principal is the AI's name as the server resolved it; "" when the caller has none, and then the line says so.
func Refusal(dir, principal, capability string) error {
	who, line := principal, principal+" "+capability
	if principal == "" {
		who, line = "this AI", "<your AI name> "+capability
	}
	return fmt.Errorf("requires the %s capability, which %s does not hold; %s", capability, who,
		WayOut(fmt.Sprintf("adding the line %q to %s", line, filepath.Join(dir, "tool-grants")), capability))
}

// WayOut is the end of every capability refusal nexus gives an AI, whatever grants it (a tool-grants line, a
// credentials.json entry, a link in ais.json): who grants it, how, and how to ask. how is the change that grants it
// ("adding the line ... to ..."), what is what the AI names when it asks. The words are defined once, in
// tests/policy/refusal_cases.json, and said the same by credentials.star (_way_out) and src/accounts/way_out.h.
func WayOut(how, what string) string {
	return "the person, or the AI marked admin in ais.json, grants it by " + how + "; ask for it with nexus_bus_send " +
		"to the admin AI, or ask the person in your tab, naming " + what + " and what you need it for"
}
