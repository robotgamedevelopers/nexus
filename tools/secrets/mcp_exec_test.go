package main

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// execServer is a server directory for mcpVaultOn: its tool-grants and nexus-config files, and a fake machine whose
// commands only record that they ran.
type execServer struct {
	root string
	h    *harness
	runs []ran
	// vaults are the fake vaults, by "<ai>/<account>"; asked records each vault read as "<root> <ai>/<account> NAMES".
	vaults map[string]map[string]string
	asked  []string
}

func newExecServer(t *testing.T) *execServer {
	s := &execServer{root: t.TempDir(), h: newHarness(t)}
	s.h.seed("ada", map[string]string{"API_KEY": "sk-sealed-two"})
	require.NoError(t, os.MkdirAll(filepath.Join(s.root, "nexus-config"), 0o700))
	s.config(t, `{"version":2,"ais":[{"name":"rowan","admin":true,"limit":false,"accounts":["work"]},`+
		`{"name":"stella","accounts":["work"]},{"name":"payg","admin":true,"accounts":["metered"]},`+
		`{"name":"boxed","admin":true,"limit":true,"accounts":["work"]}]}`,
		`{"version":1,"accounts":[{"name":"work","provider":"claude"},{"name":"metered","provider":"claude","billing":"api"}]}`)
	return s
}

func (s *execServer) config(t *testing.T, ais, accounts string) {
	require.NoError(t, os.WriteFile(filepath.Join(s.root, "nexus-config", "ais.json"), []byte(ais), 0o644))
	require.NoError(t, os.WriteFile(filepath.Join(s.root, "nexus-config", "accounts.json"), []byte(accounts), 0o644))
}

func (s *execServer) grants(t *testing.T, lines string) {
	require.NoError(t, os.WriteFile(filepath.Join(s.root, "tool-grants"), []byte(lines), 0o600))
}

// call is one nexus_secrets call by ai on account, as a driver makes it.
func (s *execServer) call(t *testing.T, ai, account string, request map[string]any) (string, error) {
	raw, err := json.Marshal(request)
	require.NoError(t, err)
	var out bytes.Buffer
	machine := func() (storeExecHost, error) {
		host := execHost(s.h, "token=sk-sealed-two\n", 0, &s.runs)
		host.vault = func(root, ai, account string, names []string) (map[string]string, error) {
			s.asked = append(s.asked, root+" "+ai+"/"+account+" "+strings.Join(names, ","))
			got := map[string]string{}
			for _, n := range names {
				if v, ok := s.vaults[ai+"/"+account][n]; ok {
					got[n] = v
				}
			}
			return got, nil
		}
		return host, nil
	}
	err = mcpVaultOn(machine, []string{filepath.Join(s.root, "vault", ai, account), t.TempDir()}, bytes.NewReader(raw), &out)
	return out.String(), err
}

var freeForm = map[string]any{"action": "exec", "only": []string{"API_KEY"}, "command": []string{"deploy"}}

func TestFreeFormExecRunsOnlyForTheAdminAIOrAnAIGrantedIt(t *testing.T) {
	s := newExecServer(t)

	// The admin AI holds it with no grant at all, and keeps what exec gave it before.
	text, err := s.call(t, "rowan", "work", freeForm)
	require.NoError(t, err)
	assert.Equal(t, "SECRETS EXEC STARTING as=ada keys=1 cmd=deploy\ntoken=<API_KEY>\nSECRETS EXEC EXIT 0\n", text)
	require.Len(t, s.runs, 1)

	// Any other AI is refused before anything runs or is looked up: a name in the store and one not in it read the same.
	s.runs = nil
	for _, c := range []struct{ ai, account, why string }{
		{"stella", "work", "an AI that is not the admin"},
		{"payg", "metered", "an admin mark on an API-billed account is no admin (accounts::adminFor)"},
		{"boxed", "work", "an admin mark beside limit true is no admin"},
		{"rowan", "nobody", "an account accounts.json does not hold"},
		{"ghost", "work", "an AI ais.json does not hold"},
	} {
		said := map[string]bool{}
		for _, only := range []string{"API_KEY", "NO_SUCH_NAME"} {
			_, err := s.call(t, c.ai, c.account, map[string]any{"action": "exec", "only": []string{only}, "command": []string{"deploy"}})
			require.Error(t, err, c.why)
			said[err.Error()] = true
			// The refusal names who grants it, the exact line and how to ask (capabilities.Refusal).
			assert.Contains(t, err.Error(), "requires the secrets.exec capability, which "+c.ai+" does not hold", c.why)
			assert.Contains(t, err.Error(), `"`+c.ai+` secrets.exec"`, c.why)
			assert.Contains(t, err.Error(), "nexus_bus_send", c.why)
		}
		assert.Len(t, said, 1, "a name in the store and one not in it are refused alike: %s", c.why)
		_, err := s.call(t, c.ai, c.account, map[string]any{"action": "exec", "only": []string{"API_KEY"}})
		assert.Error(t, err, "only alone is the same branch: %s", c.why)
	}
	assert.Empty(t, s.runs, "a refused AI never runs a command")

	// A named job's grant is not this one; a grant to another AI is not this AI's.
	s.grants(t, "stella secrets.exec.deploy\nrowan2 secrets.exec\n")
	_, err = s.call(t, "stella", "work", freeForm)
	assert.Error(t, err)
	assert.Empty(t, s.runs)

	// The operator grants it in tool-grants, and takes it away there.
	s.grants(t, "stella secrets.exec\n")
	text, err = s.call(t, "stella", "work", freeForm)
	require.NoError(t, err)
	assert.NotContains(t, text, "sk-sealed-two")
	require.Len(t, s.runs, 1)
	s.grants(t, "# none\n")
	_, err = s.call(t, "stella", "work", freeForm)
	assert.Error(t, err)
	assert.Len(t, s.runs, 1)
}

func TestTheAdminMarkIsReadOnlyFromFilesNoOneElseCanWrite(t *testing.T) {
	s := newExecServer(t)
	ais := filepath.Join(s.root, "nexus-config", "ais.json")
	require.NoError(t, os.Chmod(ais, 0o666))
	_, err := s.call(t, "rowan", "work", freeForm)
	assert.Error(t, err, "a world-writable ais.json marks no admin")
	require.NoError(t, os.Chmod(ais, 0o644))

	moved := ais + ".real"
	require.NoError(t, os.Rename(ais, moved))
	require.NoError(t, os.Symlink(moved, ais))
	_, err = s.call(t, "rowan", "work", freeForm)
	assert.Error(t, err, "a link in ais.json's place marks no admin")
	require.NoError(t, os.Remove(ais))

	s.config(t, `{"ais":[{"name":"rowan","admin":"true"}]}`, `{"accounts":[{"name":"work"}]}`)
	_, err = s.call(t, "rowan", "work", freeForm)
	assert.Error(t, err, "admin is the JSON true, nothing else")
	assert.Empty(t, s.runs)
}

func TestTheOtherVaultActionsAreUnchangedByTheExecGate(t *testing.T) {
	s := newExecServer(t)
	text, err := s.call(t, "stella", "work", map[string]any{"action": "names"})
	require.NoError(t, err, "names needs no capability")
	// An empty vault says which vault it is: AI and account, the same binding for every harness (the 2026-12-01
	// dogfood: a bare "None." read as "no names visible to my seat").
	assert.True(t, strings.HasPrefix(text, "None. The vault this session reads, AI stella on account work (vault/stella/work"), text)
	text, err = s.call(t, "stella", "work", map[string]any{"action": "set", "name": "NEW"})
	require.NoError(t, err)
	assert.True(t, strings.Contains(text, "/secrets set NEW"))
	_, err = s.call(t, "rowan", "work", map[string]any{"action": "exec", "name": "deploy"})
	require.Error(t, err, "a named job still needs its own grant, admin or not")
	assert.Contains(t, err.Error(), `requires the secrets.exec.deploy capability, which rowan does not hold`)
	assert.Contains(t, err.Error(), `"rowan secrets.exec.deploy"`)
}
