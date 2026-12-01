package main

// nexus_ssh: a command on a fleet machine, or a copy of a file between the AI's home and one, run here, outside the
// AI's sandbox, with the server login's own ssh setup (/usr/bin/ssh and /usr/bin/scp, its ~/.ssh and its agent). The AI
// never holds a key, a known_hosts or an ssh config. The machine must be in the fleet's registry (nova-config machine
// list, read as nexus_registry reads it) and never this machine. A copy goes through the call's own folder, so scp
// never names a path in the AI's home, and the home is reached only through descriptors checked where they are open:
// the AI's home is its own to change while the copy is made, so nothing is checked by name and then used by name.
//
// This is the one implementation: the rpc driver (drivers/rpc/nexus_rpc/broker_tools.py) and the Claude driver
// (drivers/claude/src/ssh.ts) both serve the tool by calling nexus-secrets mcp-call with {"action":"ssh","ssh":{...}}
// on the conversation's vault binding, whose project is the AI's home.

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"regexp"
	"slices"
	"strconv"
	"strings"
	"time"
	"unicode/utf8"

	"golang.org/x/sys/unix"
)

// sshRequest is a nexus_ssh call's arguments, as the AI gives them.
type sshRequest struct {
	Action  string `json:"action"`
	Host    string `json:"host"`
	Command string `json:"command"`
	Path    string `json:"path"`
	Remote  string `json:"remote"`
	SSHHere bool   `json:"ssh_here"`
}

const (
	sshOutputLimit = 131072
	sshTimeout     = 600 * time.Second
)

var (
	sshHostName = regexp.MustCompile(`^[A-Za-z0-9][A-Za-z0-9._-]*$`)
	sshOptions  = []string{"-oBatchMode=yes", "-oConnectTimeout=15", "-oClearAllForwardings=yes", "-oForwardAgent=no"}
)

// fleetMachine is one machine of the registry: its name and its address.
type fleetMachine struct{ name, address string }

// sshBroker is what a nexus_ssh call runs on: the fleet's machines, whether a name reaches this machine, and the
// runner of ssh and scp. A test gives fakes of all three.
type sshBroker struct {
	machines func() ([]fleetMachine, error)
	local    func(host string) (bool, error)
	run      func(ctx context.Context, argv, env []string, dir string, out io.Writer) (int, error)
	environ  []string
	timeout  time.Duration
}

// sshBrokerOn is the real broker on a machine: the registry read as nexus_registry reads it, under the AI's name.
func sshBrokerOn(h storeExecHost, serverDir, ai, project string) sshBroker {
	environ := slices.Clone(h.environ)
	// The login's ssh agent, when the driver handed it on (the drivers start helpers with no other environment).
	if sock := os.Getenv("SSH_AUTH_SOCK"); sock != "" {
		environ = append(environ, "SSH_AUTH_SOCK="+sock)
	}
	return sshBroker{
		machines: func() ([]fleetMachine, error) {
			c, err := readRegistry(serverDir)
			if err != nil {
				return nil, err
			}
			text, status := registry(h, c, ai, []string{"machine", "list", "--json"}, project, 0)
			return fleetMachines(text, status)
		},
		local:   func(host string) (bool, error) { return thisMachine(host, environ, realLocalProbe) },
		run:     h.run,
		environ: environ,
		timeout: sshTimeout,
	}
}

// fleetMachines reads nova-config machine list --json's output, or says why it could not.
func fleetMachines(text string, status int) ([]fleetMachine, error) {
	bad := errors.New("The fleet's registry could not be read: " + cut(text, 200))
	if status != 0 {
		return nil, bad
	}
	var listing struct {
		Items []struct {
			Fields map[string]any `json:"fields"`
		} `json:"items"`
	}
	if json.Unmarshal([]byte(text), &listing) != nil || listing.Items == nil {
		return nil, bad
	}
	var machines []fleetMachine
	for _, item := range listing.Items {
		name, ok := item.Fields["name"]
		if !ok || name == nil {
			return nil, bad
		}
		address, _ := item.Fields["address"].(string)
		machines = append(machines, fleetMachine{fmt.Sprint(name), address})
	}
	return machines, nil
}

func cut(s string, n int) string {
	if len(s) <= n {
		return s
	}
	s = s[:n]
	for !utf8.ValidString(s) {
		s = s[:len(s)-1]
	}
	return s
}

// isFleetMachine is whether host names a fleet machine: its name, <name>.<tailnet>.ts.net, or its address.
func isFleetMachine(host string, machines []fleetMachine) bool {
	host = strings.TrimRight(strings.ToLower(host), ".")
	for _, m := range machines {
		name := strings.TrimRight(strings.ToLower(m.name), ".")
		if host == name || host == strings.TrimRight(strings.ToLower(m.address), ".") {
			return true
		}
		if regexp.MustCompile(`^` + regexp.QuoteMeta(name) + `\.[^.]+\.ts\.net$`).MatchString(host) {
			return true
		}
	}
	return false
}

// localProbe is how thisMachine looks at the machine: ssh -G's settings for a name, this machine's name, a name's
// addresses, and whether an address is one this machine holds (it can bind it).
type localProbe struct {
	settings func(host string, environ []string) (string, error)
	hostname func() (string, error)
	resolve  func(host string) ([]net.IP, error)
	bindable func(ip net.IP) bool
}

var realLocalProbe = localProbe{
	settings: func(host string, environ []string) (string, error) {
		ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
		defer cancel()
		cmd := exec.CommandContext(ctx, "/usr/bin/ssh", "-G", "--", host)
		cmd.Env = environ
		out, err := cmd.Output()
		var exit *exec.ExitError
		if err != nil && !errors.As(err, &exit) || ctx.Err() != nil {
			return "", err
		}
		return string(out), nil
	},
	hostname: os.Hostname,
	resolve:  net.LookupIP,
	bindable: func(ip net.IP) bool {
		probe, err := net.ListenPacket("udp", net.JoinHostPort(ip.String(), "0"))
		if err != nil {
			return false
		}
		_ = probe.Close()
		return true
	},
}

// thisMachine is whether ssh to host reaches this machine: the name ssh connects to is this machine's, or resolves to
// a loopback, unspecified or link-local address, or to an address this machine holds.
func thisMachine(host string, environ []string, p localProbe) (bool, error) {
	shown, err := p.settings(host, environ)
	if err != nil {
		return false, fmt.Errorf("ssh could not read its settings for %s.", host)
	}
	target := host
	for line := range strings.SplitSeq(shown, "\n") {
		if value, ok := strings.CutPrefix(line, "hostname "); ok {
			target = strings.TrimSpace(value)
			break
		}
	}
	target = strings.TrimRight(strings.ToLower(target), ".")
	own, _ := p.hostname()
	own, _, _ = strings.Cut(strings.TrimRight(strings.ToLower(own), "."), ".")
	for _, name := range []string{strings.TrimRight(strings.ToLower(host), "."), target} {
		if name == "localhost" || name == own || name == own+".local" {
			return true, nil
		}
	}
	addresses, err := p.resolve(target)
	if err != nil {
		return false, nil
	}
	for _, ip := range addresses {
		if v4 := ip.To4(); v4 != nil {
			ip = v4
		}
		if ip.IsLoopback() || ip.IsUnspecified() || ip.IsLinkLocalUnicast() || p.bindable(ip) {
			return true, nil
		}
	}
	return false, nil
}

// sshArgv is ssh's or scp's argv for a call and what to do once it succeeds (or nil), or the refusal. The host must
// be a fleet machine and never this machine. A copy goes through cwd, the call's own folder.
func sshArgv(q sshRequest, home, cwd string, machines []fleetMachine, local func(string) (bool, error)) ([]string, func() error, error) {
	host := q.Host
	if !sshHostName.MatchString(host) {
		return nil, nil, errors.New("Name a fleet machine by its ssh name.")
	}
	if !isFleetMachine(host, machines) {
		return nil, nil, fmt.Errorf("%s is not a fleet machine: name one from the registry (nova-config machine list).", host)
	}
	if here, err := local(host); err != nil {
		return nil, nil, err
	} else if here {
		return nil, nil, fmt.Errorf("%s is this machine: nexus_ssh reaches only the fleet's other machines.", host)
	}
	if q.Action == "run" {
		if strings.TrimSpace(q.Command) == "" {
			return nil, nil, errors.New("Give the command to run.")
		}
		command := q.Command
		if q.SSHHere {
			command = sshHereCommand(host, command)
		}
		return append(append([]string{"/usr/bin/ssh"}, sshOptions...), "--", host, command), nil, nil
	}
	if q.SSHHere {
		return nil, nil, errors.New("ssh_here is for run only.")
	}
	if q.Remote == "" || strings.HasPrefix(q.Remote, "-") || strings.Contains(q.Remote, "\n") {
		return nil, nil, errors.New("Give the path on the machine.")
	}
	scp := append([]string{"/usr/bin/scp", "-q"}, sshOptions...)
	switch q.Action {
	case "copy_to":
		copied, err := copyOutOfHome(home, q.Path, cwd)
		if err != nil {
			return nil, nil, err
		}
		return append(scp, "--", copied, host+":"+q.Remote), nil, nil
	case "copy_from":
		if err := checkHomeTarget(home, q.Path); err != nil {
			return nil, nil, err
		}
		incoming := cwd + "/incoming"
		return append(scp, "--", host+":"+q.Remote, incoming), func() error { return writeIntoHome(home, q.Path, incoming) }, nil
	}
	return nil, nil, errors.New("The action is run, copy_to or copy_from.")
}

// call is one nexus_ssh call: the text for the AI, and whether it is an error (a refusal, or an exit that is not 0).
// What ran is "Exit N" and its output (standard output and error together), at most sshOutputLimit bytes of it.
func (b sshBroker) call(q sshRequest, home string) (string, bool) {
	if home == "" {
		return "This conversation has no home for ssh copies.", true
	}
	machines, err := b.machines()
	if err != nil {
		return err.Error(), true
	}
	cwd, err := os.MkdirTemp("", "nexus-broker-")
	if err != nil {
		return "The call did not finish: " + err.Error(), true
	}
	defer os.RemoveAll(cwd)
	argv, finish, err := sshArgv(q, home, cwd, machines, b.local)
	if err != nil {
		return err.Error(), true
	}
	ctx, cancel := context.WithTimeout(context.Background(), b.timeout)
	defer cancel()
	var out limitedOutput
	code, err := b.run(ctx, argv, b.environ, cwd, &out)
	if ctx.Err() != nil {
		return "The call did not finish: it ran past " + b.timeout.String(), true
	}
	if err != nil {
		return "The call did not finish: " + err.Error(), true
	}
	if code == 0 && finish != nil {
		if err := finish(); err != nil {
			return err.Error(), true
		}
	}
	text := "Exit " + strconv.Itoa(code) + "\n" + strings.ToValidUTF8(string(out.data), "�")
	if out.truncated {
		text += "\n[output truncated]"
	}
	return text, code != 0
}

// limitedOutput keeps the first sshOutputLimit bytes written to it, and whether there were more.
type limitedOutput struct {
	data      []byte
	truncated bool
}

func (o *limitedOutput) Write(p []byte) (int, error) {
	room := sshOutputLimit - len(o.data)
	if len(p) > room {
		o.truncated = true
		o.data = append(o.data, p[:max(room, 0)]...)
	} else {
		o.data = append(o.data, p...)
	}
	return len(p), nil
}

// homeRoot is the AI's home as the kernel names it, so it compares with fdPath whatever case or links the setting has.
func homeRoot(home string) (string, error) {
	fd, err := unix.Open(home, unix.O_RDONLY|unix.O_DIRECTORY|unix.O_CLOEXEC, 0)
	if err != nil {
		return "", err
	}
	defer unix.Close(fd)
	return fdPath(fd)
}

// inHome is whether real is root or under it, and outside its .git.
func inHome(root, real string) bool {
	if real == root {
		return true
	}
	rel, ok := strings.CutPrefix(real, strings.TrimRight(root, "/")+"/")
	return ok && !slices.Contains(strings.Split(rel, "/"), ".git")
}

// underRoot is path in the home as the AI named it: from the root unless it is absolute, never cleaned by name, so the
// kernel resolves every link and .. in it, as the descriptor's own path then shows.
func underRoot(root, path string) string {
	if strings.HasPrefix(path, "/") {
		return path
	}
	return root + "/" + path
}

var errNameAFile = errors.New("Name a file in your home.")
var errOutsideHome = errors.New("The file must be in your home, outside its .git.")

// copyOutOfHome makes a copy, in a new folder in into, of a file in the AI's home (never its .git), checked where
// it is open, and returns the copy's path.
func copyOutOfHome(home, path, into string) (string, error) {
	root, err := homeRoot(home)
	if err != nil {
		return "", err
	}
	if path == "" {
		return "", errNameAFile
	}
	fd, err := unix.Open(underRoot(root, path), unix.O_RDONLY|unix.O_NONBLOCK|unix.O_CLOEXEC, 0)
	if err != nil {
		return "", errNameAFile
	}
	source := os.NewFile(uintptr(fd), path)
	defer source.Close()
	var info unix.Stat_t
	if err := unix.Fstat(fd, &info); err != nil {
		return "", errNameAFile
	}
	real, err := fdPath(fd)
	if err != nil || info.Mode&unix.S_IFMT != unix.S_IFREG || real == root {
		return "", errNameAFile
	}
	if info.Nlink != 1 || !inHome(root, real) {
		return "", errOutsideHome
	}
	folder, err := os.MkdirTemp(into, "")
	if err != nil {
		return "", err
	}
	copied := folder + "/" + real[strings.LastIndex(real, "/")+1:]
	sink, err := os.OpenFile(copied, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o600)
	if err != nil {
		return "", err
	}
	if _, err := io.Copy(sink, source); err != nil {
		_ = sink.Close()
		return "", err
	}
	return copied, sink.Close()
}

// homeFolder opens the folder in the AI's home that path names a file in, checked where it is open, and gives the
// file's name: never empty, ".", ".." or ".git".
func homeFolder(home, path string) (int, string, error) {
	root, err := homeRoot(home)
	if err != nil {
		return -1, "", err
	}
	if path == "" || strings.HasSuffix(path, "/") {
		return -1, "", errNameAFile
	}
	parent, name := ".", path
	if i := strings.LastIndex(path, "/"); i >= 0 {
		parent, name = path[:i], path[i+1:]
		if parent == "" {
			parent = "/"
		}
	}
	if name == "" || name == "." || name == ".." || name == ".git" {
		return -1, "", errors.New("Name a file in your home, not a folder.")
	}
	folder, err := unix.Open(underRoot(root, parent), unix.O_RDONLY|unix.O_DIRECTORY|unix.O_CLOEXEC, 0)
	if err != nil {
		return -1, "", errNameAFile
	}
	if real, err := fdPath(folder); err != nil || !inHome(root, real) {
		_ = unix.Close(folder)
		return -1, "", errOutsideHome
	}
	return folder, name, nil
}

// checkHomeTarget refuses a copy_from before it runs when its file in the home could not be written (writeIntoHome
// checks again, at the write).
func checkHomeTarget(home, path string) error {
	folder, name, err := homeFolder(home, path)
	if err != nil {
		return err
	}
	defer unix.Close(folder)
	var info unix.Stat_t
	err = unix.Fstatat(folder, name, &info, unix.AT_SYMLINK_NOFOLLOW)
	if err == nil && info.Mode&unix.S_IFMT == unix.S_IFLNK {
		return errors.New("The file in your home is a link: name the file itself.")
	}
	if err != nil && !errors.Is(err, unix.ENOENT) {
		return errNameAFile
	}
	return nil
}

// writeIntoHome puts source at path in the AI's home, through the folder's descriptor; never through a link.
func writeIntoHome(home, path, source string) error {
	folder, name, err := homeFolder(home, path)
	if err != nil {
		return err
	}
	defer unix.Close(folder)
	notAFile := errors.New("The file in your home is a link or not a file: name the file itself.")
	fd, err := unix.Openat(folder, name, unix.O_WRONLY|unix.O_CREAT|unix.O_NOFOLLOW|unix.O_NONBLOCK|unix.O_CLOEXEC, 0o644)
	if err != nil {
		return notAFile
	}
	sink := os.NewFile(uintptr(fd), name)
	defer sink.Close()
	var info unix.Stat_t
	if err := unix.Fstat(fd, &info); err != nil || info.Mode&unix.S_IFMT != unix.S_IFREG || info.Nlink != 1 {
		return notAFile
	}
	if err := unix.Ftruncate(fd, 0); err != nil {
		return err
	}
	data, err := os.Open(source)
	if err != nil {
		return err
	}
	defer data.Close()
	_, err = io.Copy(sink, data)
	return err
}

// sshHereShim is the ssh a run with ssh_here puts first on the PATH, on the bench: a script written to be started on
// one machine and to ssh to the bench (calibration/bench.sh) runs whole on the bench, its ssh to that bench a local
// sh -c of the same command line with the same standard input, its exit the command's. ssh to any other machine is
// refused in one line (exit 255, ssh's own status for a failed connection): that goes through nexus_ssh itself. No key
// is used or needed: nothing connects anywhere.
const sshHereShim = `#!/bin/sh
here=$NEXUS_SSH_HERE
while [ $# -gt 0 ]; do
  case $1 in
    --) shift; break ;;
    -[BbcDEeFIiJLlmOoPpQRSWw]) shift 2 ;;
    -*) shift ;;
    *) break ;;
  esac
done
dest=${1-}
[ -n "$dest" ] && shift
name=${dest#*@}
if [ "$name" != "$here" ] && [ "${name%%.*}" != "$here" ]; then
  echo "ssh: inside nexus_ssh run with ssh_here, ssh reaches only $here itself; reach ${name:-another machine} with nexus_ssh" >&2
  exit 255
fi
if [ $# -eq 0 ]; then
  echo "ssh: inside nexus_ssh run with ssh_here, ssh runs a command, never a login shell" >&2
  exit 255
fi
exec /bin/sh -c "$*"
`

// sshHereWrap is the bench's side of a run with ssh_here: a private directory with sshHereShim as ssh, first on the
// PATH for the command, removed when the command ends. $1 is the bench's name, $2 the command and $3 the shim.
const sshHereWrap = `d=$(mktemp -d) || exit 255
trap 'rm -rf "$d"' EXIT
printf '%s' "$3" > "$d/ssh" && chmod 700 "$d/ssh" || exit 255
PATH="$d:$PATH" NEXUS_SSH_HERE="$1"
export PATH NEXUS_SSH_HERE
/bin/sh -c "$2"`

// sshHereCommand is the remote command for a run with ssh_here: sshHereWrap with the bench's name, the AI's command and
// the shim as its arguments, each quoted for the remote shell, so nothing in them is read as shell syntax there.
func sshHereCommand(host, command string) string {
	quote := func(s string) string { return "'" + strings.ReplaceAll(s, "'", `'\''`) + "'" }
	return "/bin/sh -c " + quote(sshHereWrap) + " nexus-ssh-here " + quote(host) + " " + quote(command) + " " + quote(sshHereShim)
}
