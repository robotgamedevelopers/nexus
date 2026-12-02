package main

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"syscall"
	"time"
	"unicode/utf8"
)

// The corpus file: its cases in order.
type Corpus struct {
	Comment []string `json:"comment,omitempty"`
	// Another corpus file, beside this one, whose cases this one's may be like (their answers are that file's).
	LikeFrom string  `json:"like_from,omitempty"`
	Cases    []*Case `json:"cases"`
	// The cases a case here may be like: like_from's, then this file's.
	known []*Case
}

// One start of a launcher. Every path and value may say {root}: the case's own directory.
type Case struct {
	Name string `json:"name"`
	// An earlier case this one starts from: its setup, argv and environment, with this case's own over them (a map's
	// entries one by one, the registry, argv and the profile flag whole).
	Like string `json:"like,omitempty"`
	// What in the reference the case reaches (prose, for a reader; nexus_policy.py, ai_identity.py, nova_steer.py).
	Covers []string `json:"covers,omitempty"`
	Setup  Setup    `json:"setup"`
	// The launcher command and its arguments ({probe} is the driver program, which reports how it was started).
	Argv []string `json:"argv"`
	// Over the base environment (docs/launcher.md "The corpus"); a value of null unsets the name.
	Env map[string]*string `json:"env,omitempty"`
	// The starlark engines' own words differ here, and only in an error's cause (a protocol line's "cause", or the
	// standard error after the launcher's prefix): Native holds the exact span, everything else is Expect's.
	EngineDiagnostic bool `json:"engine_diagnostic,omitempty"`
	// A difference between the engines in a value's text, said here (docs/launcher.md "Where the engines differ"):
	// Native holds the exact span on one line of each text, everything else is Expect's.
	EngineDifference string `json:"engine_difference,omitempty"`
	// A branch no input reaches on its own, taken on purpose (docs/launcher.md "Faults"): the native launcher built
	// with its faults (tests/server launcher_faults, --faults) takes it from NEXUS_LAUNCHER_FAULT, the reference from
	// tests/launcher/faults.py.
	Fault string `json:"fault,omitempty"`
	// A command line neither launcher takes: exit 2, each in its own words on standard error (Python's argparse words
	// its usage by its version), which is not compared. Standard output is the case's (Expect): nothing, or for a
	// command the launcher does not have, the stand-in hello and the error naming the line.
	Usage bool `json:"usage,omitempty"`
	// Record the stand-ins' files one by one, not by their digest.
	ShowStandIns bool `json:"show_stand_ins,omitempty"`
	// The reference's answer, recorded (`record`) and reviewed.
	Expect *Observation `json:"expect,omitempty"`
	// Where the native launcher's text differs on a marked case, each span exactly (`record-native`).
	Native *Override `json:"native,omitempty"`
}

type Setup struct {
	// A copy of policy/example as {root}/profile (default true; false: no profile unless Files makes one).
	NoExampleProfile bool `json:"no_example_profile,omitempty"`
	// Text files, by path under {root}.
	Files map[string]string `json:"files,omitempty"`
	// JSON files, written as given; null: none (over the case this one is like).
	JSONFiles map[string]json.RawMessage `json:"json_files,omitempty"`
	// Directories to make.
	Dirs []string `json:"dirs,omitempty"`
	// Symbolic links: path -> target.
	Symlinks map[string]string `json:"symlinks,omitempty"`
	// Hard links: new path -> existing path.
	Hardlinks map[string]string `json:"hardlinks,omitempty"`
	// What bin/nova-config answers (the AI registry), its exit status and standard error.
	Registry       json.RawMessage `json:"registry,omitempty"`
	RegistryText   *string         `json:"registry_text,omitempty"`
	RegistryStatus int             `json:"registry_status,omitempty"`
	// The one AI the registry answers when Registry and RegistryText are not given: {"result": {"status": "ok"},
	// "items": [{"kind": "friend", "fields": AIFields with AIStartup as its "startup"}]}, each merged by key
	// through `like`, and AIUnset's names ("note", "startup.home", "startup") left out.
	AIFields  map[string]json.RawMessage `json:"ai_fields,omitempty"`
	AIStartup map[string]json.RawMessage `json:"ai_startup,omitempty"`
	AIUnset   []string                   `json:"ai_unset,omitempty"`
	// Git checkouts: path -> files committed, then the working tree's changes after the commit.
	Homes map[string]Home `json:"homes,omitempty"`
	// Modes set last (octal), and put back to 0700 before the case's directory is removed.
	Modes map[string]string `json:"modes,omitempty"`
}

type Home struct {
	Files map[string]string `json:"files"`
	After map[string]string `json:"after,omitempty"`
	// Files committed as symbolic links: path -> target.
	Links map[string]string `json:"links,omitempty"`
	// No commit at all (an empty repository).
	NoCommit bool `json:"no_commit,omitempty"`
}

// What a start did.
type Observation struct {
	Status   int               `json:"status"`
	Stdout   string            `json:"stdout"`
	Stderr   string            `json:"stderr"`
	Driver   *Probe            `json:"driver"`
	Files    map[string]string `json:"files,omitempty"`
	Registry []string          `json:"registry_calls,omitempty"`
}

// What the driver program saw when the launcher started it (bin/probe).
type Probe struct {
	Argv        []string          `json:"argv"`
	Env         map[string]string `json:"env"`
	Context     *string           `json:"context"`
	Descriptors []int             `json:"descriptors"`
	Ignored     []string          `json:"ignored_signals"`
	Umask       string            `json:"umask"`
	Directory   string            `json:"directory"`
}

// Where the native launcher's text differs from the reference's on a marked case: each span exactly, so everything
// else of the start is compared as it is (status, the other text, the driver, the files, the registry calls).
type Override struct {
	Spans []Span `json:"spans"`
}

// One difference: in Stream ("stdout" or "stderr"), at byte At of the reference's text, the reference's Reference
// where the native launcher says Native. A span holds no line break.
type Span struct {
	Stream    string `json:"stream"`
	At        int    `json:"at"`
	Reference string `json:"reference"`
	Native    string `json:"native"`
}

func readCorpus(path string) (*Corpus, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	var c Corpus
	decoder := json.NewDecoder(bytes.NewReader(data))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&c); err != nil {
		return nil, fmt.Errorf("%s: %v", path, err)
	}
	names := map[string]*Case{}
	if c.LikeFrom != "" {
		base, err := readCorpus(filepath.Join(filepath.Dir(path), c.LikeFrom))
		if err != nil {
			return nil, err
		}
		if base.LikeFrom != "" {
			return nil, fmt.Errorf("%s: its like_from %s has a like_from of its own", path, c.LikeFrom)
		}
		for _, k := range base.Cases {
			names[k.Name] = k
		}
		c.known = append(c.known, base.Cases...)
	}
	for _, k := range c.Cases {
		if names[k.Name] != nil {
			return nil, fmt.Errorf("two cases are named %q", k.Name)
		}
		if k.Like != "" && names[k.Like] == nil {
			return nil, fmt.Errorf("%q is like %q, which is not an earlier case", k.Name, k.Like)
		}
		names[k.Name] = k
	}
	c.known = append(c.known, c.Cases...)
	return &c, nil
}

func merge[V any](base, over map[string]V) map[string]V {
	if base == nil && over == nil {
		return nil
	}
	out := map[string]V{}
	for k, v := range base {
		out[k] = v
	}
	for k, v := range over {
		out[k] = v
	}
	return out
}

// The case as it runs: its own fields over the case it is like, all the way back.
func (c *Case) resolved(all []*Case) *Case {
	if c.Like == "" {
		return c
	}
	var base *Case
	for _, k := range all {
		if k.Name == c.Like {
			base = k.resolved(all)
		}
	}
	out := *c
	s := base.Setup
	o := c.Setup
	out.Setup = Setup{
		NoExampleProfile: s.NoExampleProfile || o.NoExampleProfile,
		Files:            merge(s.Files, o.Files),
		JSONFiles:        merge(s.JSONFiles, o.JSONFiles),
		Dirs:             append(append([]string{}, s.Dirs...), o.Dirs...),
		Symlinks:         merge(s.Symlinks, o.Symlinks),
		Hardlinks:        merge(s.Hardlinks, o.Hardlinks),
		Registry:         s.Registry,
		RegistryText:     s.RegistryText,
		RegistryStatus:   s.RegistryStatus,
		AIFields:         merge(s.AIFields, o.AIFields),
		AIStartup:        merge(s.AIStartup, o.AIStartup),
		AIUnset:          append(append([]string{}, s.AIUnset...), o.AIUnset...),
		Homes:            merge(s.Homes, o.Homes),
		Modes:            merge(s.Modes, o.Modes),
	}
	if o.Registry != nil || o.RegistryText != nil {
		out.Setup.Registry, out.Setup.RegistryText = o.Registry, o.RegistryText
	}
	if o.RegistryStatus != 0 {
		out.Setup.RegistryStatus = o.RegistryStatus
	}
	if c.Argv == nil {
		out.Argv = base.Argv
	}
	out.Env = merge(base.Env, c.Env)
	if c.Fault == "" {
		out.Fault = base.Fault
	}
	return &out
}

// The answer a launcher of `engine` must give.
func (c *Case) expected(engine string) (*Observation, error) {
	if c.Expect == nil {
		return nil, errors.New("the corpus has no answer for this case (record it from the reference)")
	}
	if c.Native != nil && !c.EngineDiagnostic && c.EngineDifference == "" {
		return nil, errors.New("a native override on a case not marked engine_diagnostic or engine_difference")
	}
	if engine != "native" || c.Native == nil {
		return c.Expect, nil
	}
	want := *c.Expect
	// The spans are applied from the last to the first, so each one's place in the reference's text holds.
	spans := append([]Span{}, c.Native.Spans...)
	sort.SliceStable(spans, func(i, j int) bool { return spans[i].At > spans[j].At })
	for _, s := range spans {
		text := &want.Stdout
		if s.Stream == "stderr" {
			text = &want.Stderr
		} else if s.Stream != "stdout" {
			return nil, fmt.Errorf("a span of stream %q", s.Stream)
		}
		if s.At < 0 || s.At+len(s.Reference) > len(*text) || (*text)[s.At:s.At+len(s.Reference)] != s.Reference {
			return nil, fmt.Errorf("a span at %d of %s is not the reference's text there", s.At, s.Stream)
		}
		*text = (*text)[:s.At] + s.Native + (*text)[s.At+len(s.Reference):]
	}
	return &want, nil
}

// The one span where two texts differ: the longest common start and end, at whole characters.
func spanOf(stream, want, got string) Span {
	p := 0
	for p < len(want) && p < len(got) && want[p] == got[p] {
		p++
	}
	for p > 0 && ((p < len(want) && !utf8.RuneStart(want[p])) || (p < len(got) && !utf8.RuneStart(got[p]))) {
		p--
	}
	s := 0
	for s < len(want)-p && s < len(got)-p && want[len(want)-1-s] == got[len(got)-1-s] {
		s++
	}
	for s > 0 && (!utf8.RuneStart(want[len(want)-s]) || !utf8.RuneStart(got[len(got)-s])) {
		s--
	}
	return Span{Stream: stream, At: p, Reference: want[p : len(want)-s], Native: got[p : len(got)-s]}
}

// The native launcher's spans on a marked case, refused when it differs beyond its mark: the status and everything
// but the two texts are the same; each text differs in one span on one line; on a case marked engine_diagnostic that
// span lies in an error's cause (a protocol line's "cause", or standard error after the launcher's prefix).
func engineOverride(c *Case, got *Observation) (*Override, error) {
	want := c.Expect
	if got.Status != want.Status {
		return nil, fmt.Errorf("the native launcher's status differs: %d, the reference's %d", got.Status, want.Status)
	}
	rest := *got
	rest.Stdout, rest.Stderr = want.Stdout, want.Stderr
	if d := differences(want, &rest); len(d) > 0 {
		return nil, fmt.Errorf("the native launcher differs beyond its text: %s", strings.Join(d, "; "))
	}
	if !c.EngineDiagnostic && c.EngineDifference == "" {
		if d := differences(want, got); len(d) > 0 {
			return nil, fmt.Errorf("the native launcher differs where the engines must agree: %s", strings.Join(d, "; "))
		}
		return nil, nil
	}
	const prefix = "Nexus driver policy: "
	o := &Override{}
	for _, stream := range []string{"stdout", "stderr"} {
		w, g := want.Stdout, got.Stdout
		if stream == "stderr" {
			w, g = want.Stderr, got.Stderr
		}
		if w == g {
			continue
		}
		s := spanOf(stream, w, g)
		if strings.Contains(s.Reference, "\n") || strings.Contains(s.Native, "\n") {
			return nil, fmt.Errorf("the %s differs across lines", stream)
		}
		if c.EngineDiagnostic {
			// The line the span is on, in the reference's text.
			start := strings.LastIndex(w[:s.At], "\n") + 1
			end := strings.Index(w[s.At:], "\n")
			if end < 0 {
				end = len(w)
			} else {
				end += s.At
			}
			line := w[start:end]
			if stream == "stderr" {
				if !strings.HasPrefix(line, prefix) || s.At-start < len(prefix) {
					return nil, errors.New("the standard error differs outside the launcher's refusal's cause")
				}
			} else {
				// The cause's string as the line writes it ("cause": "..."), found by its quotes.
				key := strings.Index(line, "\"cause\": \"")
				if key < 0 {
					return nil, errors.New("the output differs on a line with no error's cause")
				}
				begin := key + len("\"cause\": \"")
				j := begin
				for j < len(line) && line[j] != '"' {
					if line[j] == '\\' {
						j++
					}
					j++
				}
				if !strings.HasPrefix(line[begin:], prefix) || j >= len(line) {
					return nil, errors.New("the output differs on a protocol line with no launcher's cause")
				}
				if s.At < start+begin+len(prefix) || s.At+len(s.Reference) > start+j {
					return nil, errors.New("the output differs outside the error's cause")
				}
			}
		}
		o.Spans = append(o.Spans, s)
	}
	if len(o.Spans) == 0 {
		return nil, nil
	}
	return o, nil
}

type environment struct {
	self string // this program: the probe and the registry
	repo string
	base string // where the cases run: base/<index>
}

// The base environment every start gets, before the case's own: nothing else of this process's.
func baseEnv(root string) map[string]string {
	return map[string]string{
		"PATH":   root + "/bin:/usr/bin:/bin",
		"HOME":   root + "/server-home",
		"TMPDIR": root + "/tmp",
		// A locale set: neither launcher puts one in (docs/launcher.md "The driver's environment"); the case
		// "no locale at all" leaves it out.
		"LC_ALL": "C",
		// macOS's CoreFoundation puts this in, for this user, when it is not there (the reference's Python links it),
		// so it is there: a start changes nothing of it on either system. Recorded as {cf-encoding}.
		"__CF_USER_TEXT_ENCODING": cfEncoding(),
	}
}

var gitEnv = []string{
	"GIT_AUTHOR_NAME=Test", "GIT_AUTHOR_EMAIL=test@example.invalid", "GIT_AUTHOR_DATE=2026-12-01T00:00:00Z",
	"GIT_COMMITTER_NAME=Test", "GIT_COMMITTER_EMAIL=test@example.invalid", "GIT_COMMITTER_DATE=2026-12-01T00:00:00Z",
	"GIT_CONFIG_NOSYSTEM=1", "GIT_CONFIG_GLOBAL=/dev/null",
}

func (e environment) git(dir string, args ...string) error {
	cmd := exec.Command("git", append([]string{"-C", dir, "-c", "commit.gpgsign=false", "-c", "init.defaultBranch=main"}, args...)...)
	cmd.Env = append([]string{"PATH=/usr/bin:/bin:" + os.Getenv("PATH"), "HOME=" + dir}, gitEnv...)
	if out, err := cmd.CombinedOutput(); err != nil {
		return fmt.Errorf("git %v: %v: %s", args, err, out)
	}
	return nil
}

// Every case, for the ones that are like another.
var everyCase []*Case

func expand(s, root string) string {
	s = strings.ReplaceAll(s, "{uid}", strconv.Itoa(os.Getuid()))
	return strings.ReplaceAll(strings.ReplaceAll(s, "{root}", root), "{probe}", root+"/bin/probe")
}

// A file's text as the corpus gives it: as it is, or "base64:<bytes>" (bytes that are not UTF-8), or
// "repeat:<count>:<text>" (text that many times over), or "padto:<size>:<text>" (text, then "#" to that size).
func write(path, text string) error {
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		return err
	}
	data := []byte(text)
	if rest, ok := strings.CutPrefix(text, "base64:"); ok {
		decoded, err := base64.StdEncoding.DecodeString(rest)
		if err != nil {
			return err
		}
		data = decoded
	} else if rest, ok := strings.CutPrefix(text, "repeat:"); ok {
		count, body, _ := strings.Cut(rest, ":")
		n, err := strconv.Atoi(count)
		if err != nil {
			return err
		}
		data = []byte(strings.Repeat(body, n))
	} else if rest, ok := strings.CutPrefix(text, "padto:"); ok {
		count, body, _ := strings.Cut(rest, ":")
		n, err := strconv.Atoi(count)
		if err != nil || n < len(body) {
			return fmt.Errorf("padto: %q", count)
		}
		data = []byte(body + strings.Repeat("#", n-len(body)))
	}
	return os.WriteFile(path, data, 0o644)
}

func (e environment) setUp(c *Case, root string) error {
	// A path the case names, under its directory ({uid} and {root} filled in).
	at := func(p string) string { return filepath.Join(root, expand(p, root)) }
	for _, d := range []string{"bin", "tmp", "server-home", "registry"} {
		if err := os.MkdirAll(filepath.Join(root, d), 0o755); err != nil {
			return err
		}
	}
	for _, name := range []string{"probe", "nova-config"} {
		if err := os.Symlink(e.self, filepath.Join(root, "bin", name)); err != nil {
			return err
		}
	}
	s := c.Setup
	if !s.NoExampleProfile {
		for _, name := range []string{"policy.star", "config.json"} {
			data, err := os.ReadFile(filepath.Join(e.repo, "policy/example", name))
			if err != nil {
				return err
			}
			if err := write(filepath.Join(root, "profile", name), string(data)); err != nil {
				return err
			}
		}
	}
	for _, d := range s.Dirs {
		if err := os.MkdirAll(at(d), 0o755); err != nil {
			return err
		}
	}
	for path, text := range s.Files {
		if err := write(at(path), expand(text, root)); err != nil {
			return err
		}
	}
	for path, raw := range s.JSONFiles {
		if string(raw) == "null" {
			continue // null: no such file (over a case this one is like)
		}
		if err := write(at(path), expand(string(raw), root)); err != nil {
			return err
		}
	}
	for path, existing := range s.Hardlinks {
		if err := os.Link(at(existing), at(path)); err != nil {
			return err
		}
	}
	for path, target := range s.Symlinks {
		full := at(path)
		_ = os.Remove(full)
		if err := os.MkdirAll(filepath.Dir(full), 0o755); err != nil {
			return err
		}
		if err := os.Symlink(expand(target, root), full); err != nil {
			return err
		}
	}
	if s.Registry != nil {
		if err := write(filepath.Join(root, "registry/answer"), expand(string(s.Registry), root)); err != nil {
			return err
		}
	} else if s.RegistryText != nil {
		if err := write(filepath.Join(root, "registry/answer"), expand(*s.RegistryText, root)); err != nil {
			return err
		}
	}
	if s.Registry == nil && s.RegistryText == nil && (len(s.AIFields) > 0 || len(s.AIStartup) > 0) {
		answer, err := aiRow(s)
		if err != nil {
			return err
		}
		if err := write(filepath.Join(root, "registry/answer"), expand(answer, root)); err != nil {
			return err
		}
	}
	if s.RegistryStatus != 0 {
		if err := write(filepath.Join(root, "registry/status"), strconv.Itoa(s.RegistryStatus)); err != nil {
			return err
		}
	}
	homes := make([]string, 0, len(s.Homes))
	for path := range s.Homes {
		homes = append(homes, path)
	}
	sort.Strings(homes)
	for _, path := range homes {
		h := s.Homes[path]
		dir := at(path)
		if err := os.MkdirAll(dir, 0o755); err != nil {
			return err
		}
		if err := e.git(dir, "init", "-q"); err != nil {
			return err
		}
		for name, text := range h.Files {
			if err := write(filepath.Join(dir, name), expand(text, root)); err != nil {
				return err
			}
		}
		for name, target := range h.Links {
			if err := os.MkdirAll(filepath.Dir(filepath.Join(dir, name)), 0o755); err != nil {
				return err
			}
			if err := os.Symlink(target, filepath.Join(dir, name)); err != nil {
				return err
			}
		}
		if !h.NoCommit {
			if err := e.git(dir, "add", "-A"); err != nil {
				return err
			}
			if err := e.git(dir, "commit", "-q", "-m", "home"); err != nil {
				return err
			}
		}
		for name, text := range h.After {
			if err := write(filepath.Join(dir, name), expand(text, root)); err != nil {
				return err
			}
		}
	}
	for path, mode := range s.Modes {
		m, err := strconv.ParseUint(mode, 8, 32)
		if err != nil {
			return err
		}
		if err := os.Chmod(at(path), os.FileMode(m)); err != nil {
			return err
		}
	}
	return nil
}

var standIns = regexp.MustCompile(`nexus-nova-stand-ins-([0-9]+)-`)

// The case's directory in a text: {root}; this user's id in the stand-ins' directory name: {uid}, and in macOS's
// text encoding variable: {cf-encoding}; and the one error
// number the corpus meets that is not the same on macOS and Linux, ELOOP (a profile file that is a link).
func cfEncoding() string { return fmt.Sprintf("0x%X:0x0:0x0", os.Getuid()) }

func placeholders(s, root string) string {
	s = strings.ReplaceAll(s, root, "{root}")
	s = strings.ReplaceAll(s, cfEncoding(), "{cf-encoding}")
	s = strings.ReplaceAll(s, fmt.Sprintf("[Errno %d]", int(syscall.ELOOP)), "[Errno {ELOOP}]")
	return standIns.ReplaceAllString(s, "nexus-nova-stand-ins-{uid}-")
}

// The directory a run's cases are made in, by its real path.
func newBase() (string, error) {
	base, err := os.MkdirTemp("", "launcher-corpus-")
	if err != nil {
		return "", err
	}
	return filepath.EvalSymlinks(base)
}

var sha256Field = regexp.MustCompile(`"sha256": "[0-9a-f]{64}"`)

// The prompt's digest the identity command prints: it covers the AI's home path, which is under the case's
// directory, so a recorded answer names it {sha256} (compare runs both launchers in the same directory and sees it).
func digestPlaceholder(o *Observation) {
	o.Stdout = sha256Field.ReplaceAllString(o.Stdout, `"sha256": "{sha256}"`)
}

// One start of the launcher in root, a directory that does not exist yet and is removed after.
func run(e environment, c *Case, l launcher, root string) (*Observation, error) {
	if err := os.Mkdir(root, 0o700); err != nil {
		return nil, err
	}
	defer func() {
		_ = filepath.WalkDir(root, func(p string, d fs.DirEntry, err error) error {
			if err == nil && d.IsDir() {
				_ = os.Chmod(p, 0o700)
			}
			return nil
		})
		_ = os.RemoveAll(root)
	}()
	c = c.resolved(everyCase)
	if err := e.setUp(c, root); err != nil {
		return nil, fmt.Errorf("setting up: %v", err)
	}
	env := baseEnv(root)
	for k, v := range c.Env {
		if v == nil {
			delete(env, k)
		} else {
			env[k] = expand(*v, root)
		}
	}
	argv := append([]string{}, l.prefix...)
	if c.Fault != "" {
		switch {
		case l.engine == "python":
			argv = []string{l.prefix[0], "-I", filepath.Join(e.repo, "tests/launcher/faults.py"), c.Fault}
		case l.faults:
			env["NEXUS_LAUNCHER_FAULT"] = c.Fault
		default:
			return nil, fmt.Errorf("the case takes the fault %s, and this launcher is not one built with its faults (--faults)", c.Fault)
		}
	}
	for _, a := range c.Argv {
		argv = append(argv, expand(a, root))
	}
	ctx, cancel := context.WithTimeout(context.Background(), 60*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, argv[0], argv[1:]...)
	cmd.Dir = root
	cmd.Env = []string{}
	for k, v := range env {
		cmd.Env = append(cmd.Env, k+"="+v)
	}
	sort.Strings(cmd.Env)
	var stdout, stderr bytes.Buffer
	cmd.Stdout, cmd.Stderr = &stdout, &stderr
	cmd.Stdin = nil
	err := cmd.Run()
	obs := &Observation{Stdout: placeholders(stdout.String(), root), Stderr: placeholders(stderr.String(), root)}
	var exit *exec.ExitError
	switch {
	case err == nil:
	case errors.As(err, &exit):
		obs.Status = exit.ExitCode()
		if ws, ok := exit.Sys().(syscall.WaitStatus); ok && ws.Signaled() {
			return nil, fmt.Errorf("the launcher was ended by signal %d", ws.Signal())
		}
	default:
		return nil, fmt.Errorf("the launcher did not run: %v", err)
	}
	if data, err := os.ReadFile(filepath.Join(root, "driver.json")); err == nil {
		var p Probe
		if err := json.Unmarshal([]byte(placeholders(string(data), root)), &p); err != nil {
			return nil, fmt.Errorf("the driver's report: %v", err)
		}
		obs.Driver = &p
	}
	if data, err := os.ReadFile(filepath.Join(root, "registry/calls")); err == nil {
		for _, line := range strings.Split(strings.TrimSuffix(placeholders(string(data), root), "\n"), "\n") {
			obs.Registry = append(obs.Registry, line)
		}
	}
	files := map[string]string{}
	for _, dir := range []string{"server-home", "tmp"} {
		if err := snapshot(root, dir, files); err != nil {
			return nil, err
		}
	}
	obs.Files = map[string]string{}
	for k, v := range files {
		obs.Files[placeholders(k, root)] = placeholders(v, root)
	}
	if !c.ShowStandIns {
		collapseStandIns(obs.Files)
	}
	if obs.Driver != nil && obs.Driver.Context != nil && len(*obs.Driver.Context) > longText {
		short := digest(*obs.Driver.Context)
		obs.Driver.Context = &short
	}
	return obs, nil
}

// Text longer than this is recorded by its digest and size.
const longText = 4096

func digest(text string) string {
	return fmt.Sprintf("sha256 %x, %d bytes", sha256.Sum256([]byte(text)), len(text))
}

// The nova-* stand-ins are the same in every case that writes them: one entry, the digest of every file in the
// directory (its name, kind, mode and text), unless the case shows them (the first does, for a reader).
func collapseStandIns(files map[string]string) {
	var names []string
	for k := range files {
		names = append(names, k)
	}
	sort.Strings(names)
	for _, dir := range names {
		if !standInDir.MatchString(dir) {
			continue
		}
		var all strings.Builder
		for _, k := range names {
			if strings.HasPrefix(k, dir+"/") {
				fmt.Fprintf(&all, "%s\x00%s\x00", strings.TrimPrefix(k, dir+"/"), files[k])
				delete(files, k)
			}
		}
		files[dir] += ", files " + digest(all.String())
	}
}

var standInDir = regexp.MustCompile(`^tmp/nexus-nova-stand-ins-\{uid\}-[0-9a-f]{16}$`)

// Every entry under root/dir: its kind, mode and contents (a file) or target (a link).
func snapshot(root, dir string, out map[string]string) error {
	return filepath.WalkDir(filepath.Join(root, dir), func(p string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		rel, _ := filepath.Rel(root, p)
		if rel == dir {
			return nil
		}
		info, err := os.Lstat(p)
		if err != nil {
			return err
		}
		mode := fmt.Sprintf("%04o", info.Mode().Perm())
		switch {
		case info.Mode()&fs.ModeSymlink != 0:
			target, _ := os.Readlink(p)
			out[rel] = "link -> " + target
		case info.IsDir():
			out[rel] = "dir " + mode
		default:
			data, err := os.ReadFile(p)
			if err != nil {
				return err
			}
			out[rel] = "file " + mode + "\n" + string(data)
		}
		return nil
	})
}

// The registry's answer for a case that gives its one AI's fields (Setup.AIFields).
func aiRow(s Setup) (string, error) {
	fields := map[string]json.RawMessage{}
	for k, v := range s.AIFields {
		fields[k] = v
	}
	startup := map[string]json.RawMessage{}
	for k, v := range s.AIStartup {
		startup[k] = v
	}
	for _, name := range s.AIUnset {
		if rest, ok := strings.CutPrefix(name, "startup."); ok {
			delete(startup, rest)
		}
	}
	if _, given := fields["startup"]; !given && len(startup) > 0 {
		data, err := json.Marshal(startup)
		if err != nil {
			return "", err
		}
		fields["startup"] = data
	}
	for _, name := range s.AIUnset {
		if !strings.HasPrefix(name, "startup.") {
			delete(fields, name)
		}
	}
	data, err := json.Marshal(map[string]any{"result": map[string]string{"status": "ok"},
		"items": []any{map[string]any{"kind": "friend", "fields": fields}}})
	return string(data), err
}
