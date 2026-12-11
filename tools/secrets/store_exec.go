package main

// nexus_secrets exec: nova-secrets exec for an AI inside Nexus. The command runs on the server's side, as nexus-server's
// login, against that login's own store and seat (the defaults nova-secrets exec takes: ~/.config/nova-secrets/store,
// the machine's seat), with only the named values added to its environment. What it prints comes back with every
// value it was handed and printed as-is replaced by the value's name: hygiene, not a wall (a command can encode or send a
// value), so only the admin AI or one granted secrets.exec may call it (mcp.go).

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"os/user"
	"path/filepath"
	"slices"
	"strings"
	"syscall"
	"time"

	"golang.org/x/sys/unix"
)

const (
	storeExecDefaultSeconds = 120
	storeExecMaxSeconds     = 600 // under the Claude driver's 11 minutes for a tool call
	storeExecOutput         = 1 << 20
)

// storeExecRequest is the part of a vault request exec reads.
type storeExecRequest struct {
	Only           []string
	Command        []string
	Cwd            string
	TimeoutSeconds int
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

// redact replaces every byte of text that lies in a handed value's occurrence with the value's name. Each value's every
// occurrence is found in the text as printed, before anything is replaced, and occurrences that overlap are one span:
// replacing one value first and then looking for the next would leave the part of a second value that overlapped the
// first in the clear ("SYNTH-AAAA-BBBB" and "BBBB-CCCC-SYNTH" printed as "SYNTH-AAAA-BBBB-CCCC-SYNTH"). A span that is
// one whole value is <NAME>; one that several values make up is <NAME+NAME...>, its names in the order they start.
func redact(text string, values map[string]string) string {
	type hit struct {
		start, end int
		name       string
	}
	var hits []hit
	for name, v := range values {
		if v == "" {
			continue
		}
		for at := 0; at+len(v) <= len(text); {
			i := strings.Index(text[at:], v)
			if i < 0 {
				break
			}
			hits = append(hits, hit{at + i, at + i + len(v), name})
			at += i + 1 // overlapping occurrences of the same value too
		}
	}
	if len(hits) == 0 {
		return text
	}
	slices.SortFunc(hits, func(a, b hit) int {
		if a.start != b.start {
			return a.start - b.start
		}
		if a.end != b.end {
			return b.end - a.end // the longest first at one start
		}
		return strings.Compare(a.name, b.name)
	})
	var b strings.Builder
	done := 0
	for i := 0; i < len(hits); {
		start, end := hits[i].start, hits[i].end
		whole := hits[i].name // the one value that is the whole span, if one is
		names := []string{hits[i].name}
		j := i + 1
		for ; j < len(hits) && hits[j].start < end; j++ { // overlapping: one span
			if hits[j].end > end {
				end, whole = hits[j].end, ""
			}
			if !slices.Contains(names, hits[j].name) {
				names = append(names, hits[j].name)
			}
		}
		if whole == "" {
			for _, h := range hits[i:j] {
				if h.start == start && h.end == end {
					whole = h.name
					break
				}
			}
		}
		b.WriteString(text[done:start])
		if whole != "" {
			b.WriteString("<" + whole + ">")
		} else {
			b.WriteString("<" + strings.Join(names, "+") + ">")
		}
		done, i = end, j
	}
	b.WriteString(text[done:])
	return b.String()
}

// partialValueAtEnd is how many bytes at the end of text are the start, but not the whole, of a handed value: the
// longest such, or 0.
func partialValueAtEnd(text string, values map[string]string) int {
	cut := 0
	for _, v := range values {
		for n := min(len(v)-1, len(text)); n > cut; n-- {
			if strings.HasSuffix(text, v[:n]) {
				cut = n
				break
			}
		}
	}
	return cut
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
	seconds := q.TimeoutSeconds
	if seconds <= 0 {
		seconds = storeExecDefaultSeconds
	}
	seconds = min(seconds, storeExecMaxSeconds)
	var diag bytes.Buffer
	var out limitedBuffer
	handed := map[string]string{}
	status := 0
	t := tool{strings.NewReader(""), &diag, &diag, h.environ, h.sops, nil, h.lookPath, renameSynced}
	t.become = func(argv, env []string) error {
		for _, kv := range env {
			if k, v, _ := strings.Cut(kv, "="); slices.Contains(q.Only, k) {
				handed[k] = v
			}
		}
		ctx, cancel := context.WithTimeout(context.Background(), time.Duration(seconds)*time.Second)
		defer cancel()
		code, err := h.run(ctx, argv, env, dir, &out)
		if ctx.Err() != nil {
			fmt.Fprintf(&out, "\nnexus_secrets exec: stopped after %d s (timeoutSeconds)\n", seconds)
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
	kept := out.String()
	if out.dropped > 0 {
		// A value the cap cut in two would be no whole value to redact: its first part goes with the rest.
		cut := partialValueAtEnd(kept, handed)
		kept = kept[:len(kept)-cut]
		out.dropped += cut
	}
	text := diag.String() + kept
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
	host := storeExecHost{home, path, environ, runCommand, exec.LookPath, runProgram, ""}
	if self, err := os.Executable(); err == nil {
		if self, err = filepath.EvalSymlinks(self); err == nil {
			if bundled := filepath.Join(filepath.Dir(self), "nexus-sops"); unix.Access(bundled, unix.X_OK) == nil {
				host.sopsPath = bundled
			}
		}
	}
	return host, nil
}
