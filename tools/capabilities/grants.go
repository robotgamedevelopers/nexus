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
	if !grantIdentifier.MatchString(principal) {
		return false
	}
	f, err := os.OpenFile(filepath.Join(dir, "tool-grants"), os.O_RDONLY|syscall.O_NOFOLLOW|syscall.O_NONBLOCK, 0)
	if err != nil {
		return false
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil || !info.Mode().IsRegular() || info.Mode().Perm()&0077 != 0 {
		return false
	}
	st, ok := info.Sys().(*syscall.Stat_t)
	if !ok || st.Uid != uint32(os.Geteuid()) || st.Nlink != 1 {
		return false
	}
	raw, err := io.ReadAll(io.LimitReader(f, 65537))
	if err != nil || len(raw) > 65536 {
		return false
	}
	allow := false
	for _, line := range bytes.Split(raw, []byte("\n")) {
		row := strings.TrimSpace(string(line))
		if row == "" || strings.HasPrefix(row, "#") {
			continue
		}
		fields := strings.Fields(row)
		if len(fields) != 2 || !grantIdentifier.MatchString(fields[0]) || !grantIdentifier.MatchString(fields[1]) {
			return false
		}
		if fields[0] == principal && fields[1] == capability {
			allow = true
		}
	}
	return allow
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
