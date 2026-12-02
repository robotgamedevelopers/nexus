package main

// nexus_registry inventory, shaped for an AI's context window. nova-config's `inventory --list` is Ansible's whole
// dynamic inventory (every machine's variables, every service's argv and env): over 100 KB for a fleet, which lands
// in the AI's context for a two-host question. Nexus therefore answers the AI's inventory calls from that one JSON:
//
//	inventory                     a summary: each group with its host names, and how to ask for more
//	inventory --group <name>      that group's hosts and their variables, the same JSON shape as --list
//	inventory --hosts a,b         those hosts and their variables, in the groups they belong to
//	inventory --host <name>       one host's variables (nova-config's own, passed through)
//	inventory --list              the whole inventory (nova-config's own, passed through)
//
// nova-config is not changed; this filters its output.

import (
	"encoding/json"
	"fmt"
	"slices"
	"strings"
)

// inventoryShape is nil for every call nova-config answers itself, else the call Nexus makes of nova-config
// (`inventory --list`) and how it shapes the answer.
func inventoryShape(args []string) (shape func(full string) (string, error)) {
	if len(args) == 0 || args[0] != "inventory" {
		return nil
	}
	switch rest := args[1:]; {
	case len(rest) == 0:
		return inventorySummary
	case len(rest) == 2 && rest[0] == "--group":
		return func(full string) (string, error) { return inventoryGroup(full, rest[1]) }
	case len(rest) == 2 && rest[0] == "--hosts":
		return func(full string) (string, error) { return inventoryHosts(full, strings.Split(rest[1], ",")) }
	}
	return nil
}

// summaryHostsShown bounds one group's line of host names.
const summaryHostsShown = 40

type inventoryDoc struct {
	groups   map[string][]string        // group name -> its hosts, in nova-config's order
	order    []string                   // group names in nova-config's order
	hostvars map[string]json.RawMessage // host name -> its variables
	raw      map[string]json.RawMessage
}

func parseInventory(full string) (*inventoryDoc, error) {
	bad := func(why string) error {
		return fmt.Errorf("nexus_registry: nova-config's inventory is not the JSON Nexus expects (%s); ask for the whole of it with args [\"inventory\", \"--list\"]", why)
	}
	var raw map[string]json.RawMessage
	if err := json.Unmarshal([]byte(strings.TrimSpace(full)), &raw); err != nil {
		return nil, bad(err.Error())
	}
	d := &inventoryDoc{groups: map[string][]string{}, hostvars: map[string]json.RawMessage{}, raw: raw}
	for name, v := range raw {
		if name == "_meta" {
			var m struct {
				Hostvars map[string]json.RawMessage `json:"hostvars"`
			}
			if err := json.Unmarshal(v, &m); err != nil {
				return nil, bad("_meta: " + err.Error())
			}
			d.hostvars = m.Hostvars
			continue
		}
		var g struct {
			Hosts []string `json:"hosts"`
		}
		if err := json.Unmarshal(v, &g); err != nil {
			return nil, bad("group " + name + ": " + err.Error())
		}
		d.groups[name] = g.Hosts
		d.order = append(d.order, name)
	}
	slices.Sort(d.order)
	return d, nil
}

func (d *inventoryDoc) hostNames() []string {
	var all []string
	for h := range d.hostvars {
		all = append(all, h)
	}
	for _, hs := range d.groups {
		all = append(all, hs...)
	}
	slices.Sort(all)
	return slices.Compact(all)
}

func inventorySummary(full string) (string, error) {
	d, err := parseInventory(full)
	if err != nil {
		return "", err
	}
	var b strings.Builder
	fmt.Fprintf(&b, "inventory (summary): %d hosts in %d groups. The full JSON is [\"inventory\", \"--list\"] (large); "+
		"[\"inventory\", \"--group\", <group>] or [\"inventory\", \"--hosts\", \"a,b\"] answers with those hosts' variables; "+
		"[\"inventory\", \"--host\", <name>] is one host.\n", len(d.hostNames()), len(d.order))
	for _, g := range d.order {
		hs := d.groups[g]
		shown := hs
		more := ""
		if len(hs) > summaryHostsShown {
			shown, more = hs[:summaryHostsShown], fmt.Sprintf(" ... +%d more", len(hs)-summaryHostsShown)
		}
		fmt.Fprintf(&b, "%s (%d): %s%s\n", g, len(hs), strings.Join(shown, ", "), more)
	}
	return b.String(), nil
}

// subset is the inventory with the named groups, each holding only the hosts keep allows, and the variables of the
// hosts that remain: nova-config's own shape, so a reader of --list reads it the same.
func (d *inventoryDoc) subset(groups []string, keep func(host string) bool) (string, error) {
	out := map[string]any{}
	vars := map[string]json.RawMessage{}
	for _, g := range groups {
		var hs []string
		for _, h := range d.groups[g] {
			if keep(h) {
				hs = append(hs, h)
				if v, ok := d.hostvars[h]; ok {
					vars[h] = v
				}
			}
		}
		if len(hs) > 0 || len(groups) == 1 {
			out[g] = map[string][]string{"hosts": append([]string{}, hs...)}
		}
	}
	out["_meta"] = map[string]any{"hostvars": vars}
	b, err := json.MarshalIndent(out, "", "  ")
	return string(b) + "\n", err
}

func inventoryGroup(full, group string) (string, error) {
	d, err := parseInventory(full)
	if err != nil {
		return "", err
	}
	if _, ok := d.groups[group]; !ok {
		return "", fmt.Errorf("nexus_registry: inventory has no group %q; its groups are %s", group, strings.Join(d.order, ", "))
	}
	return d.subset([]string{group}, func(string) bool { return true })
}

func inventoryHosts(full string, want []string) (string, error) {
	d, err := parseInventory(full)
	if err != nil {
		return "", err
	}
	known := d.hostNames()
	for _, h := range want {
		if !slices.Contains(known, h) {
			return "", fmt.Errorf("nexus_registry: inventory has no host %q; its hosts are %s", h, strings.Join(known, ", "))
		}
	}
	return d.subset(d.order, func(h string) bool { return slices.Contains(want, h) })
}
