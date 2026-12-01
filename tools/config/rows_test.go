package config

// The machine and service facts the inventory prints plain (address, user, os, arch, seat): a write takes each only in
// its plain shape, and the inventory refuses a stored one Ansible would render as a template or that would leave its
// line (the plays put the login in a sudoers line). Pure functions on rows: no store, clock, process or network.

import (
	"encoding/json"
	"strings"
	"testing"
)

func machineRow(fields map[string]string) Row {
	f := map[string]string{"user": "ops", "roles": "bench", "runners": "0", "runner_env": "{}"}
	for k, v := range fields {
		f[k] = v
	}
	return Row{Name: "box", F: f}
}

func TestAWriteTakesThePlainFactsOnlyInTheirShape(t *testing.T) {
	cur := machineRow(nil)
	for _, fields := range []map[string]string{
		{"user": "glenn"}, {"user": "ops-1"}, {"user": "Administrator"}, {"user": "svc_build$"},
		{"address": "100.64.0.1"}, {"address": "box.tail1234.ts.net"}, {"address": "fe80::1%en0"}, {"address": "[::1]"},
		{"os": "darwin"}, {"os": "windows"}, {"arch": "x86_64"}, {"arch": "arm64"},
	} {
		if _, err := kinds["machine"].merge(cur, fields); err != nil {
			t.Errorf("%v refused: %v", fields, err)
		}
	}
	for _, fields := range []map[string]string{
		{"user": "ALL ALL=(ALL) NOPASSWD:ALL #"},
		{"user": "{{ lookup('pipe', 'id') }}"},
		{"user": "a\tb"},
		{"address": "{{ x }}"},
		{"address": "host -oProxyCommand=x"},
		{"os": "{% if 1 %}linux{% endif %}"},
		{"arch": "{# x #}arm64"},
	} {
		if _, err := kinds["machine"].merge(cur, fields); err == nil {
			t.Errorf("%v taken", fields)
		}
	}
	svc := Row{Name: "bus", F: map[string]string{"machine": "box", "argv": `["/bin/true"]`, "keepalive": "true", "every": "0", "env": "{}"}}
	if _, err := kinds["service"].merge(svc, map[string]string{"seat": "ada"}); err != nil {
		t.Errorf("seat ada refused: %v", err)
	}
	for _, seat := range []string{"{{ x }}", "ada --as rowan", "a/b"} {
		if _, err := kinds["service"].merge(svc, map[string]string{"seat": seat}); err == nil {
			t.Errorf("seat %q taken", seat)
		}
	}
}

func TestTheInventoryRefusesAStoredFactAnsibleWouldRender(t *testing.T) {
	for _, fields := range []map[string]string{
		{"user": "{{ lookup('pipe', 'id') }}"},
		{"user": "ALL ALL=(ALL) NOPASSWD:ALL #"},
		{"address": "{% raw %}x"},
		{"address": "10.0.0.1\x00"},
		{"os": "{# x #}linux"},
		{"arch": "{{ x }}"},
	} {
		if _, err := build([]Row{machineRow(fields)}, nil, ""); err == nil || !strings.Contains(err.Error(), "machine box has a") {
			t.Errorf("%v: %v", fields, err)
		}
	}
	svc := Row{Name: "bus", F: map[string]string{"machine": "box", "argv": `["/bin/true"]`, "keepalive": "true", "every": "0", "env": "{}", "seat": "{{ x }}"}}
	if _, err := build([]Row{machineRow(nil)}, []Row{svc}, ""); err == nil || !strings.Contains(err.Error(), "service bus has a seat") {
		t.Errorf("templated seat: %v", err)
	}
}

func TestACleanRowsInventoryIsUnchanged(t *testing.T) {
	// The same plain strings as before, so every host digest an operator approved (fleet targets) still matches; an
	// os that is two words, which no play reads as a template, still builds.
	inv, err := build([]Row{machineRow(map[string]string{"address": "100.64.0.7", "os": "Mac OS", "arch": "arm64"})}, nil, "")
	if err != nil {
		t.Fatal(err)
	}
	got, _ := json.Marshal(inv.Meta.Hostvars["box"])
	want := `{"ansible_host":"100.64.0.7","ansible_user":"ops","nova_arch":"arm64","nova_os":"Mac OS","nova_services":[],"runners":0}`
	if string(got) != want {
		t.Errorf("hostvars %s, want %s", got, want)
	}
}
