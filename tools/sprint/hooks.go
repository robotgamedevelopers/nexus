package main

// Which rows the helper may hook in again (models/SprintRehook.tla). nova-sprint refuses a verb with "hook in first"
// once the bus hook a row was hooked in with has been started again, as the Nexus server does to an AI's bus hook on
// a restart or handover. The helper hooks the caller in again then, but only a row that this AI hooked in itself,
// through this server's helper, in the role nova-sprint names, and only for a verb that acts (never a read). It keeps
// that record in the server's own directory, beside services.json, one file per AI holding the role: written when the
// AI's hook (or up, or restore, which hook it in as coordinator) succeeds or nova-sprint says it is already hooked in,
// removed when the AI unhooks its own row. A row nova-sprint says is not hooked in to the sprint at all is never
// hooked in by the helper: the AI hooks in itself, with the hook verb.

import (
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"regexp"
	"slices"
	"strings"
	"syscall"
)

// kHooksDir is the record's directory, beside the server's services.json.
const kHooksDir = "sprint-hooks"

// hooksDir is the record's directory for the server whose services.json is services.
func hooksDir(services string) string {
	return filepath.Join(filepath.Dir(services), kHooksDir)
}

var roles = []string{"worker", "coordinator"}

// recordedRole is the role ai hooked in with through this server's helper, or "" (no record, or none kept).
func recordedRole(dir, ai string) string {
	if dir == "" {
		return ""
	}
	f, err := os.OpenFile(filepath.Join(dir, ai), os.O_RDONLY|syscall.O_NOFOLLOW|syscall.O_NONBLOCK, 0)
	if err != nil {
		return ""
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil {
		return ""
	}
	st, ok := info.Sys().(*syscall.Stat_t)
	if !info.Mode().IsRegular() || info.Mode().Perm()&0022 != 0 || !ok || st.Uid != uint32(os.Geteuid()) {
		return ""
	}
	b, err := io.ReadAll(io.LimitReader(f, 64))
	if err != nil {
		return ""
	}
	role := strings.TrimSpace(string(b))
	if !slices.Contains(roles, role) {
		return ""
	}
	return role
}

// recordRole writes ai's role ("" removes the record) in place, so a reader sees the old record or the new one.
func recordRole(dir, ai, role string) error {
	if dir == "" {
		return nil
	}
	if role == "" {
		if err := os.Remove(filepath.Join(dir, ai)); err != nil && !errors.Is(err, os.ErrNotExist) {
			return err
		}
		return nil
	}
	if err := os.MkdirAll(dir, 0o700); err != nil {
		return err
	}
	tmp, err := os.CreateTemp(dir, "."+ai+".*")
	if err != nil {
		return err
	}
	defer os.Remove(tmp.Name())
	if _, err := tmp.WriteString(role + "\n"); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	return os.Rename(tmp.Name(), filepath.Join(dir, ai))
}

// A read verb never hooks its caller in: it changes nothing in the sprint, so it never needs the caller's hook.
// identity and judge read only with no arguments (identity prints the sprint's commit identity, judge lists the open
// judgements); with arguments they set or answer, which acts.
var readVerbs = []string{"help", "version", "show", "queue", "check", "next", "policy show", "policy check"}

func reads(verb string, args []string) bool {
	if slices.Contains(readVerbs, verb) {
		return true
	}
	return (verb == "identity" || verb == "judge") && len(args) == 0
}

var (
	alreadyHooked = regexp.MustCompile(`(\S+) is already hooked in as (worker|coordinator)\b`)
	notHooked     = regexp.MustCompile(`(\S+) is not hooked in to the sprint`)
)

// roleArg is the role a hook's arguments name (--role r or --role=r), or "".
func roleArg(args []string) string {
	for i, a := range args {
		if v, ok := strings.CutPrefix(a, "--role="); ok {
			return v
		}
		if a == "--role" && i+1 < len(args) {
			return args[i+1]
		}
	}
	return ""
}

// ownUnhook is whether unhook's arguments are the caller's own row: no row named, or the caller's.
func ownUnhook(ai string, args []string) bool {
	for _, a := range args {
		if !strings.HasPrefix(a, "-") && a != ai {
			return false
		}
	}
	return true
}

// keep updates the record from one run of verb as ai: a hook that took (or nova-sprint's word that ai is already
// hooked in), and up or restore, which hook ai in as coordinator, record the role; ai's own unhook removes it. It
// returns a line for the AI when the record could not be written, never silently.
func keep(dir, ai, verb string, args []string, r result) string {
	if dir == "" {
		return ""
	}
	role, set := "", false
	switch {
	case verb == "hook" && r.Code == 0 && slices.Contains(roles, roleArg(args)):
		role, set = roleArg(args), true
	case verb == "hook" && r.Code == 1:
		if m := alreadyHooked.FindSubmatch(r.Output); m != nil && string(m[1]) == ai {
			role, set = string(m[2]), true
		}
	case (verb == "up" || verb == "restore") && r.Code == 0:
		role, set = "coordinator", true
	case verb == "unhook" && ownUnhook(ai, args): // taken or refused: the AI has left (SprintRehook.tla Unhook)
		set = true
	}
	if !set {
		return ""
	}
	if err := recordRole(dir, ai, role); err != nil {
		return fmt.Sprintf("\nnexus: your hook could not be recorded in this server (%v), so Nexus will not hook you in again after your bus hook starts again; call hook yourself then\n", err)
	}
	return ""
}

// notAgain is the line that says why the helper did not hook ai in again after "hook in first" (role, as nova-sprint
// named it), and how ai hooks in itself.
func notAgain(why, role string) string {
	return fmt.Sprintf("\nnexus: not hooked in again for you (%s); to hook in, call nexus_sprint with action hook and args [\"--role\", \"%s\"]\n", why, role)
}

// joinYourself is the line after nova-sprint's word that ai is not hooked in to the sprint: Nexus never hooks a row
// in that has no hook.
const joinYourself = "\nnexus: Nexus never hooks you in to the sprint for you; to join, call nexus_sprint with action hook and args [\"--role\", \"worker\"] or [\"--role\", \"coordinator\"]\n"

// rehookRefusal is why the helper does not hook ai in again after "hook in first" naming role, for verb and args,
// with recorded the role ai hooked in with through this server: "" when it does (models/SprintRehook.tla Rehooks).
func rehookRefusal(verb string, args []string, recorded, role string) string {
	switch {
	case reads(verb, args):
		return verb + " only reads"
	case recorded == "":
		return "you have not hooked in through this Nexus server"
	case recorded != role:
		return "you hooked in here as " + recorded + ", and nova-sprint names " + role
	}
	return ""
}

// decide is rehookRefusal; the trace walk's faulty runs replace it (walk_test.go).
var decide = rehookRefusal
