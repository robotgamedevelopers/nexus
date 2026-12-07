package main

import (
	"encoding/json"
	"errors"
	"io"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

// The broker passes the active slot and a private socket wired to SSH stdin.
// This operation has no MCP dispatch and writes nothing to stdout or stderr.
func forwardFleetJob(args []string) error {
	if len(args) != 6 {
		return errors.New("missing fleet job binding")
	}
	slot, ai, host, job, secret := args[0], args[1], args[2], args[3], args[4]
	parent := filepath.Dir(slot)
	vault := filepath.Dir(parent)
	if !filepath.IsAbs(slot) || filepath.Clean(slot) != slot || filepath.Base(parent) != ai ||
		filepath.Base(vault) != "vault" || !envName.MatchString(secret) || len(secret) > 128 || host == "" {
		return errors.New("invalid fleet job binding")
	}
	fd, err := strconv.Atoi(args[5])
	if err != nil || fd < 3 {
		return errors.New("missing private socket")
	}
	socket := os.NewFile(uintptr(fd), "fleet job")
	if socket == nil {
		return errors.New("invalid private socket")
	}
	defer socket.Close()
	info, err := socket.Stat()
	if err != nil || info.Mode()&os.ModeSocket == 0 {
		return errors.New("expected a private socket")
	}
	root, account := filepath.Dir(vault), filepath.Base(slot)
	return lockedSlot(root, ai, account, false, nil, func(t tool) error {
		record, err := readJob(root, ai, account, job)
		if err != nil {
			return err
		}
		if record.Host != host || len(record.Keys) != 1 || record.Keys[0] != secret {
			return errors.New("job does not authorize this host and secret")
		}
		return writeFleetJob(t, record, secret, socket)
	})
}

func writeFleetJob(t tool, job vaultJob, name string, socket io.Writer) error {
	o, _, err := t.parse("exec", []string{"--only", name}, 0, true)
	if err != nil {
		return err
	}
	values, err := t.decrypt(o, o.as)
	if err != nil {
		return err
	}
	value := values[name]
	if value == "" || len(value) > maxValue || strings.ContainsRune(value, 0) {
		return errors.New("secret unavailable")
	}
	return json.NewEncoder(socket).Encode(struct {
		Argv        []string
		Name, Value string
	}{job.Argv, name, value})
}
