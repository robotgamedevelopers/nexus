package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// The fleet as the registry lists it, and studio as this machine.
var testFleet = []fleetMachine{{"hetzner2", "100.64.0.2"}, {"mini-m5", "100.64.0.3"}, {"h", ""}, {"studio", "100.64.0.1"}}

func studioIsHere(host string) (bool, error) { return strings.HasPrefix(host, "studio"), nil }

// sshRan is one command the fake broker ran: its argv, environment and folder, and the copy it was handed (copy_to).
type sshRan struct {
	argv, env []string
	dir       string
	handed    string
}

// fakeBroker is a broker on the test fleet whose runner records each command, writes `fetched` to a copy_from's
// incoming file, and prints `output` with exit `code`. Nothing runs ssh or scp.
func fakeBroker(ran *[]sshRan, code int, output string) sshBroker {
	return sshBroker{
		machines: func() ([]fleetMachine, error) { return testFleet, nil },
		local:    studioIsHere,
		run: func(_ context.Context, argv, env []string, dir string, out io.Writer) (int, error) {
			r := sshRan{argv: argv, env: env, dir: dir}
			if argv[0] == "/usr/bin/scp" {
				if strings.Contains(argv[len(argv)-2], ":") {
					if err := os.WriteFile(argv[len(argv)-1], []byte("fetched"), 0o600); err != nil {
						return 0, err
					}
				} else if data, err := os.ReadFile(argv[len(argv)-2]); err == nil {
					r.handed = string(data)
				}
			}
			*ran = append(*ran, r)
			_, _ = io.WriteString(out, output)
			return code, nil
		},
		environ: []string{"HOME=/Users/server", "SSH_AUTH_SOCK=/tmp/agent"},
		timeout: time.Minute,
	}
}

// testHome is an AI's home, by its kernel path, with out.txt, sub/ and .git/hooks/.
func testHome(t *testing.T) string {
	home, err := filepath.EvalSymlinks(t.TempDir())
	require.NoError(t, err)
	require.NoError(t, os.MkdirAll(filepath.Join(home, ".git", "hooks"), 0o700))
	require.NoError(t, os.WriteFile(filepath.Join(home, "out.txt"), []byte("x"), 0o600))
	require.NoError(t, os.Mkdir(filepath.Join(home, "sub"), 0o700))
	return home
}

func TestSshRunsOnAFleetMachineWithTheLoginsSshAndItsOptions(t *testing.T) {
	var ran []sshRan
	home := testHome(t)
	text, failed := fakeBroker(&ran, 0, "up 3 days").call(sshRequest{Action: "run", Host: "hetzner2", Command: "uptime"}, home)
	assert.False(t, failed)
	assert.Equal(t, "Exit 0\nup 3 days", text)
	require.Len(t, ran, 1)
	assert.Equal(t, []string{"/usr/bin/ssh", "-oBatchMode=yes", "-oConnectTimeout=15", "-oClearAllForwardings=yes",
		"-oForwardAgent=no", "--", "hetzner2", "uptime"}, ran[0].argv)
	assert.Contains(t, ran[0].env, "SSH_AUTH_SOCK=/tmp/agent")
	// The call's own folder, removed after it: never the home.
	assert.True(t, strings.Contains(filepath.Base(ran[0].dir), "nexus-broker-"), ran[0].dir)
	assert.NoDirExists(t, ran[0].dir)

	// An exit that is not 0 is an error, with what the command printed; a flood is cut.
	text, failed = fakeBroker(&ran, 3, "no such file").call(sshRequest{Action: "run", Host: "hetzner2", Command: "cat x"}, home)
	assert.True(t, failed)
	assert.Equal(t, "Exit 3\nno such file", text)
	text, _ = fakeBroker(&ran, 0, strings.Repeat("y", sshOutputLimit+5)).call(sshRequest{Action: "run", Host: "h", Command: "yes"}, home)
	assert.Equal(t, "Exit 0\n"+strings.Repeat("y", sshOutputLimit)+"\n[output truncated]", text)
}

func TestSshCopiesGoThroughTheCallsFolderWithScp(t *testing.T) {
	var ran []sshRan
	home := testHome(t)
	b := fakeBroker(&ran, 0, "")
	text, failed := b.call(sshRequest{Action: "copy_to", Host: "mini-m5", Path: "out.txt", Remote: "/tmp/o"}, home)
	require.False(t, failed, text)
	require.Len(t, ran, 1)
	argv := ran[0].argv
	assert.Equal(t, []string{"/usr/bin/scp", "-q", "-oBatchMode=yes", "-oConnectTimeout=15", "-oClearAllForwardings=yes",
		"-oForwardAgent=no", "--"}, argv[:7])
	assert.Equal(t, "mini-m5:/tmp/o", argv[8])
	assert.True(t, strings.HasPrefix(argv[7], ran[0].dir+"/"), "the copy is in the call's folder, never the home")
	assert.Equal(t, "out.txt", filepath.Base(argv[7]))
	assert.Equal(t, "x", ran[0].handed)

	// A link in the home to a file in the home is the file it names.
	require.NoError(t, os.Symlink(filepath.Join(home, "out.txt"), filepath.Join(home, "inside")))
	_, failed = b.call(sshRequest{Action: "copy_to", Host: "h", Path: "inside", Remote: "/tmp"}, home)
	require.False(t, failed)
	assert.Equal(t, "x", ran[1].handed)

	text, failed = b.call(sshRequest{Action: "copy_from", Host: "hetzner2", Path: "sub/got.txt", Remote: "/r"}, home)
	require.False(t, failed, text)
	assert.Equal(t, []string{"--", "hetzner2:/r", ran[2].dir + "/incoming"}, ran[2].argv[6:])
	got, err := os.ReadFile(filepath.Join(home, "sub", "got.txt"))
	require.NoError(t, err)
	assert.Equal(t, "fetched", string(got))
}

func TestSshReachesOnlyTheFleetsOtherMachines(t *testing.T) {
	var ran []sshRan
	home := testHome(t)
	b := fakeBroker(&ran, 0, "")
	for _, host := range []string{"hetzner2", "HETZNER2", "hetzner2.tail1234.ts.net", "100.64.0.2", "hetzner2."} {
		_, failed := b.call(sshRequest{Action: "run", Host: host, Command: "uptime"}, home)
		assert.False(t, failed, host)
		assert.Equal(t, []string{host, "uptime"}, ran[len(ran)-1].argv[len(ran[len(ran)-1].argv)-2:])
	}
	ran = nil
	for host, why := range map[string]string{
		"localhost": "is not a fleet machine", "127.0.0.1": "is not a fleet machine", "github.com": "is not a fleet machine",
		"evil.example": "is not a fleet machine", "hetzner2.evil.example": "is not a fleet machine",
		"hetzner2.a.b.ts.net": "is not a fleet machine", "-oProxyCommand=sh": "Name a fleet machine",
		"studio": "is this machine", "studio.tail1234.ts.net": "is this machine",
	} {
		text, failed := b.call(sshRequest{Action: "run", Host: host, Command: "uptime"}, home)
		assert.True(t, failed, host)
		assert.Contains(t, text, why, host)
	}
	assert.Empty(t, ran, "nothing ran for a refused machine")

	// No registry, no machine: the call says why and runs nothing.
	b.machines = func() ([]fleetMachine, error) { return fleetMachines("password authentication failed", 1) }
	text, failed := b.call(sshRequest{Action: "run", Host: "hetzner2", Command: "x"}, home)
	assert.True(t, failed)
	assert.Equal(t, "The fleet's registry could not be read: password authentication failed", text)
	text, failed = fakeBroker(&ran, 0, "").call(sshRequest{Action: "run", Host: "hetzner2", Command: "x"}, "")
	assert.True(t, failed)
	assert.Contains(t, text, "no home")
	assert.Empty(t, ran)
}

func TestSshCopiesNeverFollowALinkOutOfTheHome(t *testing.T) {
	var ran []sshRan
	home := testHome(t)
	outside, err := filepath.EvalSymlinks(t.TempDir())
	require.NoError(t, err)
	require.NoError(t, os.WriteFile(filepath.Join(outside, "key"), []byte("secret"), 0o600))
	require.NoError(t, os.Symlink(filepath.Join(outside, "key"), filepath.Join(home, "link")))
	require.NoError(t, os.Link(filepath.Join(outside, "key"), filepath.Join(home, "hard")))
	require.NoError(t, os.Symlink(outside, filepath.Join(home, "away")))
	b := fakeBroker(&ran, 0, "")
	for _, q := range []sshRequest{
		{Action: "copy_to", Host: "h", Path: "../escape", Remote: "/tmp"},
		{Action: "copy_to", Host: "h", Path: filepath.Join(outside, "key"), Remote: "/tmp"},
		{Action: "copy_to", Host: "h", Path: "link", Remote: "/tmp"},
		{Action: "copy_to", Host: "h", Path: "away/key", Remote: "/tmp"},
		{Action: "copy_to", Host: "h", Path: "hard", Remote: "/tmp"},
		{Action: "copy_to", Host: "h", Path: ".git/hooks", Remote: "/tmp"},
		{Action: "copy_to", Host: "h", Path: "out.txt", Remote: "-oProxyCommand=x"},
		{Action: "copy_from", Host: "h", Path: ".git/hooks/pre-commit", Remote: "/x"},
		{Action: "copy_from", Host: "h", Path: "link", Remote: "/x"},
		{Action: "copy_from", Host: "h", Path: "away/new", Remote: "/x"},
		{Action: "copy_from", Host: "h", Path: "..", Remote: "/x"},
		{Action: "copy_from", Host: "h", Path: "sub/..", Remote: "/x"},
		{Action: "copy_from", Host: "h", Path: ".", Remote: "/x"},
		{Action: "copy_from", Host: "h", Path: "sub/", Remote: "/x"},
		{Action: "copy_from", Host: "h", Path: "", Remote: "/x"},
		{Action: "delete", Host: "h", Path: "out.txt", Remote: "/x"},
	} {
		_, failed := b.call(q, home)
		assert.True(t, failed, q)
	}
	assert.Empty(t, ran, "nothing ran for a refused copy")

	// A hard link to a file elsewhere is neither read nor written: the fetch runs, the write is refused.
	text, failed := b.call(sshRequest{Action: "copy_from", Host: "h", Path: "hard", Remote: "/r"}, home)
	assert.True(t, failed)
	assert.Contains(t, text, "link or not a file")
	got, err := os.ReadFile(filepath.Join(outside, "key"))
	require.NoError(t, err)
	assert.Equal(t, "secret", string(got))

	// The folder checked before the copy is swapped for a link out of the home before the file is written.
	require.NoError(t, checkHomeTarget(home, "sub/got.txt"))
	require.NoError(t, os.Remove(filepath.Join(home, "sub")))
	require.NoError(t, os.Symlink(outside, filepath.Join(home, "sub")))
	incoming := filepath.Join(t.TempDir(), "incoming")
	require.NoError(t, os.WriteFile(incoming, []byte("fetched"), 0o600))
	assert.Error(t, writeIntoHome(home, "sub/got.txt", incoming))
	assert.NoFileExists(t, filepath.Join(outside, "got.txt"))
}

func TestThisMachineByItsNamesAndItsAddresses(t *testing.T) {
	for _, c := range []struct {
		alias, hostname, address string
		bindable                 bool
		here                     bool
	}{
		{"hetzner2", "100.64.0.2", "100.64.0.2", false, false},
		{"box", "localhost", "127.0.0.1", false, true},
		{"box", "studio", "100.64.0.1", false, true},
		{"studio.local", "studio.local", "100.64.0.1", false, true},
		{"box", "box.example", "127.0.0.2", false, true},
		{"box", "box.example", "0.0.0.0", false, true},
		{"box", "box.example", "169.254.1.1", false, true},
		{"box", "box.example", "::ffff:127.0.0.1", false, true},
		{"box", "box.example", "100.64.0.1", true, true},
	} {
		probe := localProbe{
			settings: func(host string, _ []string) (string, error) {
				return "user glenn\nhostname " + c.hostname + "\nport 22\n", nil
			},
			hostname: func() (string, error) { return "studio.local", nil },
			resolve:  func(string) ([]net.IP, error) { return []net.IP{net.ParseIP(c.address)}, nil },
			bindable: func(net.IP) bool { return c.bindable },
		}
		here, err := thisMachine(c.alias, nil, probe)
		require.NoError(t, err)
		assert.Equal(t, c.here, here, c)
	}
	_, err := thisMachine("box", nil, localProbe{settings: func(string, []string) (string, error) { return "", errors.New("gone") }})
	assert.EqualError(t, err, "ssh could not read its settings for box.")
}

func TestTheFleetIsReadFromTheRegistrysMachineList(t *testing.T) {
	listing, err := json.Marshal(map[string]any{"result": map[string]any{"status": "ok"}, "items": []any{
		map[string]any{"fields": map[string]any{"name": "hetzner2", "address": "100.64.0.2"}},
		map[string]any{"fields": map[string]any{"name": "h"}},
	}})
	require.NoError(t, err)
	machines, err := fleetMachines(string(listing), 0)
	require.NoError(t, err)
	assert.Equal(t, []fleetMachine{{"hetzner2", "100.64.0.2"}, {"h", ""}}, machines)
	for _, bad := range []string{"not json", `{"items":[{"fields":{}}]}`, `{"result":{}}`} {
		_, err := fleetMachines(bad, 0)
		assert.ErrorContains(t, err, "could not be read", bad)
	}
}

func TestTheVaultTakesAnSshCallOnlyWithItsArguments(t *testing.T) {
	machine := func() (storeExecHost, error) { return storeExecHost{}, errors.New("no machine was needed") }
	slot := filepath.Join(t.TempDir(), "vault", "stella", "work")
	for raw, want := range map[string]string{
		`{"action":"ssh"}`: "invalid ssh request",
		`{"action":"ssh","ssh":{"action":"run","host":"h","command":"x","key":"k"}}`: "invalid vault arguments",
		`{"action":"ssh","ssh":{"action":"run","host":["h"]}}`:                       "invalid vault arguments",
	} {
		var out bytes.Buffer
		err := mcpVaultOn(machine, []string{slot, t.TempDir()}, strings.NewReader(raw), &out)
		assert.EqualError(t, err, want, raw)
		assert.Empty(t, out.String())
	}
}

// A script that sshes to its bench (calibration/bench.sh) runs whole on that bench with ssh_here: its ssh to the bench,
// by any spelling of the name, is a local command with its standard input, options dropped and its exit kept; ssh to
// another machine, or to a login shell, is refused in one line. The bench's login shell is played here by /bin/sh.
func TestSshHereRunsABenchScriptsOwnSshOnTheBench(t *testing.T) {
	argv, _, err := sshArgv(sshRequest{Action: "run", Host: "hetzner2", SSHHere: true, Command: "x"}, "", "", testFleet, studioIsHere)
	require.NoError(t, err)
	require.Equal(t, []string{"/usr/bin/ssh", "-oBatchMode=yes", "-oConnectTimeout=15", "-oClearAllForwardings=yes",
		"-oForwardAgent=no", "--", "hetzner2"}, argv[:7])
	onBench := func(command, stdin string) (int, string) {
		cmd := exec.Command("/bin/sh", "-c", sshHereCommand("hetzner2", command))
		cmd.Dir = t.TempDir()
		cmd.Env = []string{"PATH=/usr/bin:/bin", "HOME=" + cmd.Dir, "TMPDIR=" + cmd.Dir}
		cmd.Stdin = strings.NewReader(stdin)
		out, err := cmd.CombinedOutput()
		var exit *exec.ExitError
		if errors.As(err, &exit) {
			return exit.ExitCode(), string(out)
		}
		require.NoError(t, err)
		return 0, string(out)
	}
	for _, c := range []struct {
		command, stdin, out string
		code                int
	}{
		{`ssh -o BatchMode=yes nova@hetzner2.tailbd3740.ts.net "set -eu; echo 'it ran'; exit 3"`, "", "it ran\n", 3},
		{`printf 'a tar\n' | ssh -T -oBatchMode=yes hetzner2 cat`, "", "a tar\n", 0},
		{`ssh hetzner2 cat`, "from stdin\n", "from stdin\n", 0},
		{`ssh -p 22 -l nova hetzner2 echo two words`, "", "two words\n", 0},
	} {
		code, out := onBench(c.command, c.stdin)
		assert.Equal(t, c.code, code, c.command)
		assert.Equal(t, c.out, out, c.command)
	}
	code, out := onBench(`ssh -o BatchMode=yes nova@mini-m5 true`, "")
	assert.Equal(t, 255, code)
	assert.Contains(t, out, "reaches only hetzner2 itself; reach mini-m5 with nexus_ssh")
	code, out = onBench(`ssh hetzner2`, "")
	assert.Equal(t, 255, code)
	assert.Contains(t, out, "never a login shell")
	// Without ssh_here the command goes as it is; a copy takes no ssh_here.
	plain, _, err := sshArgv(sshRequest{Action: "run", Host: "hetzner2", Command: "ssh hetzner2 true"}, "", "", testFleet, studioIsHere)
	require.NoError(t, err)
	assert.Equal(t, "ssh hetzner2 true", plain[len(plain)-1])
	_, _, err = sshArgv(sshRequest{Action: "copy_to", Host: "hetzner2", SSHHere: true, Path: "f", Remote: "/tmp/f"}, "", "", testFleet, studioIsHere)
	assert.EqualError(t, err, "ssh_here is for run only.")
}
