package config

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"regexp"
	"slices"
	"strings"
)

var hostDigest = regexp.MustCompile(`^[0-9a-f]{64}$`)

func hostHashes(inv *inventory) (map[string]string, error) {
	hashes := make(map[string]string, len(inv.Meta.Hostvars))
	for host, vars := range inv.Meta.Hostvars {
		groups := []string{}
		for name, g := range map[string]group{"bench": inv.Bench, "runner": inv.Runner, "services": inv.Services, "windows": inv.Windows} {
			if slices.Contains(g.Hosts, host) {
				groups = append(groups, name)
			}
		}
		slices.Sort(groups)
		data, err := json.Marshal([]any{host, vars, groups})
		if err != nil {
			return nil, err
		}
		sum := sha256.Sum256(data)
		hashes[host] = hex.EncodeToString(sum[:])
	}
	return hashes, nil
}

// Freeze the operator-approved host variables and groups for the lifetime of a job.
func approvedSnapshot(dir, actor, tmp string, approved map[string]string) (string, error) {
	var raw bytes.Buffer
	if err := call([]string{"mcp-call", dir, actor}, strings.NewReader(`{"action":"inventory"}`), &raw); err != nil {
		return "", err
	}
	var inv inventory
	if err := json.Unmarshal(raw.Bytes(), &inv); err != nil {
		return "", err
	}
	hashes, err := hostHashes(&inv)
	if err != nil {
		return "", err
	}
	for host, digest := range approved {
		if hashes[host] != digest {
			return "", errors.New("approved inventory no longer matches the catalog")
		}
	}
	for host := range inv.Meta.Hostvars {
		if _, ok := approved[host]; !ok {
			delete(inv.Meta.Hostvars, host)
		}
	}
	for _, g := range []*group{&inv.All, &inv.Bench, &inv.Runner, &inv.Services, &inv.Windows} {
		g.Hosts = slices.DeleteFunc(g.Hosts, func(host string) bool { _, ok := approved[host]; return !ok })
	}
	data, err := json.Marshal(&inv)
	if err != nil {
		return "", err
	}
	if err = os.WriteFile(filepath.Join(tmp, "catalog.json"), data, 0600); err != nil {
		return "", err
	}
	script := filepath.Join(tmp, "inventory")
	const reader = "#!/bin/sh\ncase \"$1\" in\n--list) exec /bin/cat \"$(/usr/bin/dirname \"$0\")/catalog.json\";;\n--host) echo '{}';;\n*) exit 2;;\nesac\n"
	return script, os.WriteFile(script, []byte(reader), 0700)
}
