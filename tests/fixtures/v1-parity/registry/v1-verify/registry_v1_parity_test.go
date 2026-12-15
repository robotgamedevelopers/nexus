package main

// v1-parity fixture check (tests/fixtures/v1-parity/registry): every nexus_registry case in cases.json, run through
// v1's own mcpVaultOn as a driver calls it, with the stub nova-config really run (by /bin/sh, v1's PasswordScript
// and all) in place of the installed one. Copy this file into tools/secrets of main 01058c7a and run
//   NEXUS_PARITY_FIXTURE=<repo>/tests/fixtures/v1-parity/registry go test -run TestV1ParityRegistry ./
// It reads no clock, opens no socket, and touches nothing outside its temporary directories.

import (
	"bytes"
	"context"
	"encoding/json"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

type parityCase struct {
	Name, Tool, Caller string
	StubMode           string `json:"stub_mode"`
	Arguments          map[string]any
	Grants             *struct{ Text, Mode string }
	Expect             struct {
		IsError bool `json:"is_error"`
		Text    string
	}
	Ran []string
}

func TestV1ParityRegistry(t *testing.T) {
	dir := os.Getenv("NEXUS_PARITY_FIXTURE")
	if dir == "" {
		t.Skip("NEXUS_PARITY_FIXTURE names the fixture directory")
	}
	raw, err := os.ReadFile(filepath.Join(dir, "cases.json"))
	require.NoError(t, err)
	var doc struct {
		Cases            []parityCase
		RegistryPassword struct{ Secret, Value string } `json:"registry_password"`
	}
	require.NoError(t, json.Unmarshal(raw, &doc))
	stubSrc, err := os.ReadFile(filepath.Join(dir, "nova-config"))
	require.NoError(t, err)

	checked := 0
	for _, c := range doc.Cases {
		if c.Tool != "nexus_registry" {
			continue
		}
		checked++
		t.Run(c.Name, func(t *testing.T) {
			s := newExecServer(t)
			s.config(t, `{"version":2,"ais":[{"name":"quill","admin":true,"limit":false,"accounts":["work"]},`+
				`{"name":"wren","accounts":["work"]}]}`, `{"version":1,"accounts":[{"name":"work","provider":"claude"}]}`)
			s.h.seed("ada", map[string]string{doc.RegistryPassword.Secret: doc.RegistryPassword.Value})
			if c.Grants != nil {
				mode := os.FileMode(0o600)
				if c.Grants.Mode == "0644" {
					mode = 0o644
				}
				p := filepath.Join(s.root, "tool-grants")
				require.NoError(t, os.WriteFile(p, []byte(c.Grants.Text), mode))
				require.NoError(t, os.Chmod(p, mode))
			}
			bin := t.TempDir()
			stub := filepath.Join(bin, "nova-config")
			require.NoError(t, os.WriteFile(stub, stubSrc, 0o755))
			if c.StubMode != "" {
				require.NoError(t, os.WriteFile(filepath.Join(bin, "nova-config.mode"), []byte(c.StubMode+"\n"), 0o600))
			}
			var runs []ran
			machine := func() (storeExecHost, error) {
				host := execHost(s.h, "", 0, &runs)
				host.run = func(ctx context.Context, argv, env []string, wd string, out io.Writer) (int, error) {
					runs = append(runs, ran{argv: argv, env: env, dir: wd})
					require.GreaterOrEqual(t, len(argv), 5)
					require.Equal(t, "nova-config", filepath.Base(argv[4]))
					real := append(append([]string{}, argv[:4]...), stub)
					real = append(real, argv[5:]...)
					cmd := exec.CommandContext(ctx, real[0], real[1:]...)
					cmd.Env, cmd.Stdout, cmd.Stderr = env, out, out
					err := cmd.Run()
					if x, ok := err.(*exec.ExitError); ok {
						return x.ExitCode(), nil
					}
					return 0, err
				}
				return host, nil
			}
			request, err := json.Marshal(map[string]any{"action": "registry", "args": c.Arguments["args"]})
			require.NoError(t, err)
			var out bytes.Buffer
			err = mcpVaultOn(machine, []string{filepath.Join(s.root, "vault", c.Caller, "work"), t.TempDir()},
				bytes.NewReader(request), &out)
			want := strings.ReplaceAll(c.Expect.Text, "<server>", s.root)
			if c.Expect.IsError {
				require.Error(t, err)
				assert.Equal(t, want, err.Error())
			} else {
				require.NoError(t, err)
				assert.Equal(t, want, out.String())
			}
			calls, _ := os.ReadFile(filepath.Join(bin, "nova-config.calls"))
			if c.Ran == nil {
				assert.Empty(t, string(calls), "nothing runs")
			} else {
				assert.Equal(t, strings.Join(c.Ran, "|")+"\n", string(calls))
			}
		})
	}
	require.NotZero(t, checked)
}
