package main

// nexus_secrets exec: nova-secrets exec for an AI inside Nexus. The command runs on the server's side, as nexus-server's
// login, against that login's own store and seat (the defaults nova-secrets exec takes: ~/.config/nova-secrets/store,
// the machine's seat), with only the named values added to its environment. What it prints comes back with every
// value it was handed and printed as-is replaced by the value's name: hygiene, not a wall (a command can encode or send a
// value), so only the admin AI or one granted secrets.exec may call it (mcp.go); a granted AI's command runs inside the
// packaged wall (exec_wall.go).
//
// A name the store lacks is looked up in the calling AI's own vault (vault/<AI>/<account>, the one /secrets set writes,
// bound by the server to the session: mcp.go), never another AI's: the vault is a nova-secrets store of its own, opened
// here with its owner seat's key as popup.go's show opens it, so a value the owner pasted in nexus's masked dialog runs a
// command with no second copy in the login's store. The store's value wins for a name both hold. A vault value goes
// only into the command's environment and is redacted from its output like a store value (Glenn, 2026-12-18: the Robot
// credentials stored with /secrets set, which exec could not see).

import (
	"bytes"
	"cmp"
	"context"
	"errors"
	"fmt"
	"io"
	"math"
	"os"
	"os/exec"
	"os/user"
	"path/filepath"
	"runtime"
	"slices"
	"strings"
	"syscall"
	"time"

	"golang.org/x/sys/unix"
)

// The command's timeoutSeconds is the AI's to set, of any length (Glenn, 2026-12-05: "A tool timeout should be whatever
// length of time you want to set. There doesn't need to be a limit."). It was at most 600 s, to stay under a driver's
// wait; the drivers now wait for the call's own seconds and a margin (served.wait, helperWait). What keeps a value from
// outliving the command is runCommand ending its process group when it exits or runs out, whatever the length.
const (
	storeExecDefaultSeconds = 120
	storeExecOutput         = 1 << 20
	// storeExecForever is the longest time.Duration can count in seconds (about 292 years): a timeoutSeconds past it
	// is the same as none, never an overflow into a negative deadline.
	storeExecForever = int(math.MaxInt64 / int64(time.Second))
)

// storeExecRequest is the part of a vault request exec reads.
type storeExecRequest struct {
	Only           []string
	Command        []string
	Cwd            string
	TimeoutSeconds int
	// Walled runs the command inside the wall (exec_wall.go): for every AI but the admin. Server is the server's
	// directory, which the wall denies.
	Walled bool
	Server string
	// Vault answers the names the store lacks from the calling AI's own vault (vaultReader); nil asks no vault.
	Vault func(names []string) (map[string]string, error)
}

// storeExecHost is what storeExec needs from the machine; tests give it a fake one.
type storeExecHost struct {
	home     string
	path     string
	environ  []string // what the command starts from: the server login's plain shell environment
	run      func(ctx context.Context, argv, env []string, dir string, out io.Writer) (int, error)
	lookPath func(string) (string, error)
	sops     func(stdin io.Reader, env []string, dir, name string, args ...string) ([]byte, error)
	// sopsPath is the sops exec decrypts with: the server build's own (nexus-sops beside this helper), so the host
	// needs no sops of its own; "" for sops on the PATH.
	sopsPath string
	// sandboxPath is the packaged wall a walled exec runs in (nexus-sandbox beside this helper), "" when there is none;
	// tempRoots are where the server may have made the AI's own temporary directory (its TMPDIR, as resolved).
	sandboxPath string
	tempRoots   []string
	wallEnv     []string
	goos        string
	// vault reads names from one AI's vault on one account, under the server directory root: readVault, or a test's.
	vault func(root, ai, account string, names []string) (map[string]string, error)
}

// limitedBuffer keeps the first storeExecOutput bytes of what a command prints, from both of its streams. Write is its
// only way in: an embedded bytes.Buffer would hand io.Copy and io.WriteString its own ReadFrom and WriteString, which
// know no cap.
type limitedBuffer struct {
	kept    bytes.Buffer
	dropped int
}

func (b *limitedBuffer) Write(p []byte) (int, error) {
	room := storeExecOutput - b.kept.Len()
	if room < len(p) {
		if room > 0 {
			b.kept.Write(p[:room])
		}
		b.dropped += len(p) - max(room, 0)
		return len(p), nil
	}
	return b.kept.Write(p)
}

func (b *limitedBuffer) Len() int       { return b.kept.Len() }
func (b *limitedBuffer) String() string { return b.kept.String() }

// redact replaces each stretch of text that handed values cover with one <NAME>: a value alone, or values that share
// bytes (one inside another, or one that ends as the next begins), by the longest one's name.
func redact(text string, values map[string]string) string {
	names := make([]string, 0, len(values))
	for name, v := range values {
		if v != "" {
			names = append(names, name)
		}
	}
	slices.SortFunc(names, func(a, b string) int {
		return cmp.Or(len(values[b])-len(values[a]), strings.Compare(a, b))
	})
	type span struct{ start, end, rank int }
	var spans []span
	for rank, name := range names {
		v := values[name]
		for from := 0; ; {
			i := strings.Index(text[from:], v)
			if i < 0 {
				break
			}
			spans = append(spans, span{from + i, from + i + len(v), rank})
			from += i + 1
		}
	}
	slices.SortFunc(spans, func(a, b span) int { return cmp.Or(a.start-b.start, a.rank-b.rank) })
	var out strings.Builder
	at := 0
	for i := 0; i < len(spans); {
		one := spans[i]
		for i++; i < len(spans) && spans[i].start < one.end; i++ {
			one.end, one.rank = max(one.end, spans[i].end), min(one.rank, spans[i].rank)
		}
		out.WriteString(text[at:one.start] + "<" + names[one.rank] + ">")
		at = one.end
	}
	return out.String() + text[at:]
}

// partialValueAtEnd is how many bytes at the end of text are the start, but not the whole, of a handed value: the
// longest such, with any whole value that begins before it and ends inside it, or 0.
func partialValueAtEnd(text string, values map[string]string) int {
	end := len(text)
	for moved := true; moved; {
		moved = false
		for _, v := range values {
			for at := max(0, end-len(v)+1); at < end; at++ {
				if rest := text[at:]; strings.HasPrefix(rest, v) || strings.HasPrefix(v, rest) {
					end, moved = at, true
					break
				}
			}
		}
	}
	return len(text) - end
}

// storeExec runs nova-secrets exec's own code (tool.exec) with its last step, becoming the command, replaced by
// running it here and keeping what it prints. It returns the text for the AI and the command's exit status;
// a refusal is nova-secrets' own line and status 125, as at a shell.
func storeExec(h storeExecHost, q storeExecRequest, project string) (string, int) {
	if len(q.Only) == 0 || len(q.Only) > 64 {
		return "SECRETS EXEC REFUSED reason=other: name 1 to 64 secrets in only\n", 125
	}
	for _, name := range q.Only {
		if !envName.MatchString(name) || len(name) > 128 {
			return "SECRETS EXEC REFUSED reason=other: a secret name is letters, digits and _\n", 125
		}
	}
	if len(q.Command) == 0 || len(q.Command) > 4096 || q.Command[0] == "" {
		return "SECRETS EXEC REFUSED reason=no-command: give the command and its arguments in command\n", 125
	}
	dir := q.Cwd
	if dir == "" {
		dir = project
	}
	if info, err := os.Stat(dir); dir == "" || !filepath.IsAbs(dir) || err != nil || !info.IsDir() {
		return fmt.Sprintf("SECRETS EXEC REFUSED reason=other: the working directory %q is not an absolute directory\n", dir), 125
	}
	var wall *execWall
	var snap *protectedSnapshot
	if q.Walled {
		if strings.Contains(q.Command[0], "=") {
			return "SECRETS EXEC REFUSED reason=no-command: a walled command's program name cannot hold = (it starts through " + envProgram + ")\n", 125
		}
		w, why := wallFor(h, project, dir, q.Server)
		if why != "" {
			return why, 125
		}
		wall = w
		if wall.goos != "darwin" {
			var err error
			snap, err = snapshotProtected(wall.own)
			if err != nil {
				return fmt.Sprintf("SECRETS EXEC REFUSED reason=wall: %v\n", err), 125
			}
		}
	}
	seconds := q.TimeoutSeconds
	if seconds <= 0 {
		seconds = storeExecDefaultSeconds
	}
	var diag bytes.Buffer
	var out limitedBuffer
	handed := map[string]string{}
	status := 0
	protectedErr := ""
	ended := "" // what is said of the command's end, after what it printed
	t := tool{strings.NewReader(""), &diag, &diag, h.environ, h.sops, nil, h.lookPath, renameSynced, q.Vault}
	t.become = func(argv, env []string) error {
		for _, kv := range env {
			if k, v, _ := strings.Cut(kv, "="); slices.Contains(q.Only, k) {
				handed[k] = v
			}
		}
		if wall != nil {
			argv, env = wall.wrap(argv, env)
		}
		ctx, cancel := context.WithCancel(context.Background())
		if seconds < storeExecForever {
			ctx, cancel = context.WithTimeout(context.Background(), time.Duration(seconds)*time.Second)
		}
		defer cancel()
		code, err := h.run(ctx, argv, env, dir, &out)
		if wall != nil && wall.goos != "darwin" {
			if mod := verifyAndRestoreProtected(wall.own, snap); mod != "" {
				protectedErr = fmt.Sprintf("protected path %s cannot be modified inside the sandbox", mod)
				status = 125
				return errors.New(protectedErr)
			}
		}
		if ctx.Err() != nil || code > 128 && code <= 192 {
			// Killed, so perhaps inside a value it was printing: that value's first part is not shown. The wall's own last
			// line, which says what killed the command, comes after it: whole, or as much of it as the cap kept.
			printed := out.String()
			if wall != nil {
				said := fmt.Sprintf("nova-sandbox: command killed by signal %d (exit %d)\n", code-128, code)
				if strings.HasSuffix(printed, said) {
					printed, ended = strings.TrimSuffix(printed, said), said
				} else if out.dropped > 0 {
					for n := len(said) - 1; n > 0; n-- {
						if strings.HasSuffix(printed, said[:n]) {
							printed = printed[:len(printed)-n]
							break
						}
					}
				}
			}
			keep := len(printed) - partialValueAtEnd(printed, handed)
			out.dropped += out.Len() - len(ended) - keep
			out.kept.Truncate(keep)
		}
		if errors.Is(ctx.Err(), context.DeadlineExceeded) {
			ended += fmt.Sprintf("\nnexus_secrets exec: timed out after %d s (the limit, timeoutSeconds), killed\n", seconds)
		}
		status = code
		return err
	}
	flags := []string{"exec", "--only", strings.Join(q.Only, ",")}
	if h.sopsPath != "" {
		flags = append(flags, "--sops", h.sopsPath)
	}
	if code := t.main(append(append(flags, "--"), q.Command...)); code != 0 && status == 0 {
		status = code
	}
	if protectedErr != "" {
		return "SECRETS EXEC REFUSED reason=wall: " + protectedErr + "\n", 125
	}
	kept := out.String()
	if out.dropped > 0 {
		// A value the cap cut in two would be no whole value to redact: its first part goes with the rest.
		cut := partialValueAtEnd(kept, handed)
		kept = kept[:len(kept)-cut]
		out.dropped += cut
	}
	text := diag.String() + kept + ended
	if out.dropped > 0 {
		text += fmt.Sprintf("\n[%d bytes of output not shown]\n", out.dropped)
	}
	return redact(text, handed) + fmt.Sprintf("SECRETS EXEC EXIT %d\n", status), status
}

// runCommand runs argv in its own process group, which a timeout stops whole, and which ends with the command: what it
// left running in its group when it exited is stopped then, so nothing keeps its secrets after it.
func runCommand(ctx context.Context, argv, env []string, dir string, out io.Writer) (int, error) {
	cmd := exec.Command(argv[0], argv[1:]...)
	cmd.Env, cmd.Dir, cmd.Stdout, cmd.Stderr = env, dir, out, out
	cmd.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
	if err := cmd.Start(); err != nil {
		return 0, err
	}
	done := make(chan struct{})
	go func() {
		select {
		case <-ctx.Done():
			_ = syscall.Kill(-cmd.Process.Pid, syscall.SIGKILL)
		case <-done:
		}
	}()
	err := cmd.Wait()
	close(done)
	_ = syscall.Kill(-cmd.Process.Pid, syscall.SIGKILL) // ignored: ESRCH when nothing was left in the group
	var exit *exec.ExitError
	if errors.As(err, &exit) {
		if ws, ok := exit.Sys().(syscall.WaitStatus); ok && ws.Signaled() {
			return 128 + int(ws.Signal()), nil
		}
		return exit.ExitCode(), nil
	}
	return 0, err
}

// serverHost is the real machine: nexus-server's login, its home and a plain PATH where sops and the fleet's tools are.
// The system's directories come first, so a program in the login's own folders never stands in for one of the same
// name that a command handed a secret was meant to find there; the login's folders still give what only they hold.
func serverHost() (storeExecHost, error) {
	// The drivers start helpers with an empty environment: the login comes from the account database.
	login, err := user.Current()
	if err != nil || !filepath.IsAbs(login.HomeDir) {
		return storeExecHost{}, errors.New("SECRETS EXEC REFUSED reason=no-store: the server login has no home")
	}
	home := login.HomeDir
	path := strings.Join([]string{"/opt/nova/sdk/bin", "/opt/homebrew/bin", "/usr/local/bin", "/usr/bin", "/bin", "/usr/sbin",
		"/sbin", home + "/.local/bin", home + "/go/bin"}, ":")
	// exec.LookPath reads this process's PATH: the drivers start helpers with an empty environment.
	if err := os.Setenv("PATH", path); err != nil {
		return storeExecHost{}, err
	}
	environ := []string{"HOME=" + home, "PATH=" + path, "LANG=en_US.UTF-8", "USER=" + login.Username, "LOGNAME=" + login.Username}
	host := storeExecHost{
		home:      home,
		path:      path,
		environ:   environ,
		run:       runCommand,
		lookPath:  exec.LookPath,
		sops:      runProgram,
		tempRoots: tempRoots(),
		wallEnv:   extractWallEnv(os.Environ()),
		goos:      runtime.GOOS,
		vault:     readVault,
	}
	if self, err := os.Executable(); err == nil {
		if self, err = filepath.EvalSymlinks(self); err == nil {
			if bundled := filepath.Join(filepath.Dir(self), "nexus-sops"); unix.Access(bundled, unix.X_OK) == nil {
				host.sopsPath = bundled
			}
			if wall := filepath.Join(filepath.Dir(self), "nexus-sandbox"); unix.Access(wall, unix.X_OK) == nil {
				host.sandboxPath = wall
			}
		}
	}
	return host, nil
}

// tempRoots are where nexus-server makes an AI's own temporary directory (its TMPDIR): this helper starts with an
// empty environment, so the login's own temporary directory (macOS: the one launchd gives it as TMPDIR), then /tmp.
func tempRoots() []string {
	var roots []string
	if t := os.Getenv("TMPDIR"); filepath.IsAbs(t) {
		roots = append(roots, t)
	}
	if runtime.GOOS == "darwin" {
		if out, err := exec.Command("/usr/bin/getconf", "DARWIN_USER_TEMP_DIR").Output(); err == nil {
			if t := strings.TrimSpace(string(out)); filepath.IsAbs(t) {
				roots = append(roots, t)
			}
		}
	}
	return append(roots, "/tmp")
}

// readVault is the values of names that AI's vault on account holds (vault/<ai>/<account> under root), read under the
// slot's shared lock with its owner seat's key, as popup.go's show reads one: a vault never made, or made with no store
// yet, holds none. Its errors are fixed words with no path or value, since exec returns them to the AI.
func readVault(root, ai, account string, names []string) (map[string]string, error) {
	var got map[string]string
	err := lockedSlot(root, ai, account, false, nil, func(t tool) error {
		var err error
		got, err = vaultValues(t, names)
		return err
	})
	if errors.Is(err, os.ErrNotExist) {
		return map[string]string{}, nil
	}
	if err != nil {
		return nil, fmt.Errorf("the calling AI's own vault (vault/%s/%s) could not be read", ai, account)
	}
	return got, nil
}

// vaultValues decrypts the store t opens with its own seat and keeps only names: nothing else of the vault leaves.
func vaultValues(t tool, names []string) (map[string]string, error) {
	o, _, err := t.parse("exec", []string{"--only", strings.Join(names, ",")}, 0, true)
	if r := (refusal{}); errors.As(err, &r) && r.why == "no-store" { // a vault whose slot is made but holds no store yet
		return map[string]string{}, nil
	}
	if err != nil {
		return nil, err
	}
	all, err := t.decrypt(o, o.as)
	if err != nil {
		return nil, err
	}
	got := map[string]string{}
	for _, n := range names {
		if v, ok := all[n]; ok {
			got[n] = v
		}
	}
	return got, nil
}
