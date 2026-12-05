// The AI launcher's shared corpus (docs/launcher.md): one set of cases, each a start of the launcher in a directory of
// its own, which both launchers answer, the reference (policy/nexus_policy.py, run by Python) and the native one
// (`nexus server launch`, src/server/launcher.cpp). Every observable is compared: the exit status, standard output and
// error, the driver's argv, environment, open descriptors, ignored signals, umask and directory, the text on its
// startup descriptor, every file the launcher leaves (the ai-info file, the nova-* stand-ins) and every call it made to
// the AI registry. A case without an answer, or any difference, fails the run.
//
//	launcher-corpus check  --corpus tests/launcher/corpus.json (--python PY | --native NEXUS [--installed] [--faults]) [--only TEXT]
//	launcher-corpus record --corpus tests/launcher/corpus.json --python PY [--only TEXT]
//	launcher-corpus record-native --corpus tests/launcher/corpus.json --native NEXUS [--only TEXT]
//	launcher-corpus compare --corpus tests/launcher/corpus.json --python PY --native NEXUS [--only TEXT]
//
// record writes the reference's answers into the corpus; record-native writes the native launcher's own text only
// where a case is marked as the engines' diagnostic and only in the fields that may differ (docs/launcher.md, "Where
// the engines differ"). The same binary is the driver (when started as bin/probe) and the AI registry (as
// bin/nova-config) each case's launcher runs.
package main

import (
	"bytes"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"os"
	"path/filepath"
	"reflect"
	"runtime"
	"sort"
	"strconv"
	"strings"
	"sync"
	"syscall"
)

// Every launcher starts with standard input, output and error and nothing else, as the server starts it, whatever
// this program inherited (ctest on Linux leaves a descriptor open): each above 2 is closed at every exec.
func closeStrayDescriptors() {
	// Names alone: os.ReadDir also looks at each entry where the system gives no type (macOS), and the descriptor
	// the listing itself reads through is closed by then ("fstatat /dev/fd: bad file descriptor").
	dir, err := os.Open("/dev/fd")
	var names []string
	if err == nil {
		names, err = dir.Readdirnames(-1)
		dir.Close()
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, "launcher-corpus: cannot list /dev/fd:", err)
		os.Exit(1)
	}
	for _, name := range names {
		if fd, err := strconv.Atoi(name); err == nil && fd > 2 {
			syscall.CloseOnExec(fd)
		}
	}
}

func main() {
	// Every launcher and driver starts with the same mask, whatever this program was started with (the stand-ins'
	// and ai-info's modes are the launcher's own).
	syscall.Umask(0o022)
	switch filepath.Base(os.Args[0]) {
	case "probe":
		os.Exit(probe())
	case "nova-config":
		os.Exit(registry())
	}
	closeStrayDescriptors()
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "usage: launcher-corpus check|record|record-native|compare --corpus FILE [--python PY] [--native NEXUS] [--only TEXT]")
		os.Exit(2)
	}
	verb := os.Args[1]
	flags := flag.NewFlagSet(verb, flag.ExitOnError)
	corpusPath := flags.String("corpus", "", "the corpus file")
	python := flags.String("python", "", "the Python that has nexus_policy installed (the reference)")
	native := flags.String("native", "", "the one program, nexus or nexus-server (the native launcher)")
	only := flags.String("only", "", "run only the cases whose name holds this text")
	repo := flags.String("repo", "", "the checkout (default: two directories above the corpus)")
	faults := flags.Bool("faults", false, "--native is the launcher built with its faults (tests/server launcher_faults)")
	installed := flags.Bool("installed", false, "start --native as a server's drivers file does, <dir>/current/bin/nexus-server launch")
	_ = flags.Parse(os.Args[2:])
	if *corpusPath == "" {
		fail("--corpus is required")
	}
	if *repo == "" {
		*repo = filepath.Dir(filepath.Dir(filepath.Dir(mustAbs(*corpusPath))))
	}
	corpus, err := readCorpus(*corpusPath)
	if err != nil {
		fail(err.Error())
	}
	everyCase = corpus.known
	self, err := os.Executable()
	if err != nil {
		fail("cannot find this program: " + err.Error())
	}
	self, _ = filepath.EvalSymlinks(self)
	base, err := newBase()
	if err != nil {
		fail(err.Error())
	}
	defer os.RemoveAll(base)
	env := environment{self: self, repo: *repo, base: base}
	// Each case runs in a directory of its own: the program by its absolute path.
	if *native != "" {
		*native = mustAbs(*native)
	}
	if *installed {
		if *native == "" {
			fail("--installed takes --native")
		}
		if *native, err = install(base, *native); err != nil {
			fail(err.Error())
		}
	}
	nativeFaults = *faults
	var picked []*Case
	for _, c := range corpus.Cases {
		if *only == "" || strings.Contains(c.Name, *only) {
			picked = append(picked, c)
		}
	}
	if len(picked) == 0 {
		fail("no case matches")
	}
	switch verb {
	case "check":
		l, err := launcherFrom(*python, *native)
		if err != nil {
			fail(err.Error())
		}
		code := check(env, picked, l)
		_ = os.RemoveAll(base)
		os.Exit(code)
	case "record":
		if *python == "" || *native != "" {
			fail("record takes --python: the reference's answers are the corpus's")
		}
		record(env, corpus, picked, pythonLauncher(*python), *corpusPath, false)
	case "record-native":
		if *native == "" || *python != "" {
			fail("record-native takes --native")
		}
		record(env, corpus, picked, nativeLauncher(*native), *corpusPath, true)
	case "compare":
		if *python == "" || *native == "" {
			fail("compare takes --python and --native")
		}
		code := compare(env, picked, pythonLauncher(*python), nativeLauncher(*native))
		_ = os.RemoveAll(base)
		os.Exit(code)
	default:
		fail("unknown verb " + verb)
	}
}

func fail(why string) {
	fmt.Fprintln(os.Stderr, "launcher-corpus: "+why)
	os.Exit(2)
}

func mustAbs(p string) string {
	a, err := filepath.Abs(p)
	if err != nil {
		fail(err.Error())
	}
	return a
}

// A launcher: the words before a launcher command (`ai-driver`, `bus-roster`, ...), and which engine it is.
type launcher struct {
	engine string // "python" or "native"
	prefix []string
	faults bool // built with its faults (--faults)
}

// --faults: the native launcher given is the one built with its faults.
var nativeFaults bool

func pythonLauncher(python string) launcher {
	return launcher{"python", []string{python, "-I", "-m", "nexus_policy"}, false}
}

func nativeLauncher(program string) launcher {
	// nexus-server, and the launcher built with its faults, take `launch`; the one program under its own name `server
	// launch`.
	if filepath.Base(program) != "nexus" {
		return launcher{"native", []string{program, "launch"}, nativeFaults}
	}
	return launcher{"native", []string{program, "server", "launch"}, nativeFaults}
}

func launcherFrom(python, native string) (launcher, error) {
	switch {
	case python != "" && native == "":
		return pythonLauncher(python), nil
	case native != "" && python == "":
		return nativeLauncher(native), nil
	}
	return launcher{}, errors.New("check takes one of --python or --native")
}

type result struct {
	c   *Case
	obs *Observation
	err error
}

// Every case, as many at a time as the cores this process may use (eight at most): a case's evaluator has 3 seconds
// of wall time, so cases never queue for a core behind each other. Case i in base/i.
func runAll(env environment, cases []*Case, l launcher, base string) []result {
	out := make([]result, len(cases))
	var wg sync.WaitGroup
	slots := make(chan struct{}, min(8, runtime.NumCPU()))
	for i, c := range cases {
		wg.Add(1)
		go func(i int, c *Case) {
			defer wg.Done()
			slots <- struct{}{}
			defer func() { <-slots }()
			obs, err := run(env, c, l, filepath.Join(base, strconv.Itoa(i)))
			if err == nil && c.Usage {
				// Each launcher's usage text is its own: exit 2, something said. Standard output is compared as any
				// case's is: nothing, or for a command the launcher does not have, the stand-in hello and its error.
				if obs.Status != 2 || obs.Stderr == "" {
					err = fmt.Errorf("a command line the launcher must refuse with its usage (exit 2, a line on "+
						"standard error) gave exit %d, %q, %q", obs.Status, obs.Stdout, obs.Stderr)
				}
				obs.Stderr = ""
			}
			out[i] = result{c, obs, err}
		}(i, c)
	}
	wg.Wait()
	return out
}

func check(env environment, cases []*Case, l launcher) int {
	failed := 0
	for _, r := range runAll(env, cases, l, env.base) {
		if r.err != nil {
			failed++
			fmt.Printf("FAIL %s: %v\n", r.c.Name, r.err)
			continue
		}
		digestPlaceholder(r.obs)
		want, err := r.c.expected(l.engine)
		if err != nil {
			failed++
			fmt.Printf("FAIL %s: %v\n", r.c.Name, err)
			continue
		}
		if diffs := differences(want, r.obs); len(diffs) > 0 {
			failed++
			fmt.Printf("FAIL %s (%s launcher differs from the corpus):\n", r.c.Name, l.engine)
			for _, d := range diffs {
				fmt.Println("  " + d)
			}
			continue
		}
		fmt.Printf("ok   %s\n", r.c.Name)
	}
	fmt.Printf("%d of %d cases answered as the corpus says (%s launcher)\n", len(cases)-failed, len(cases), l.engine)
	if failed > 0 {
		return 1
	}
	return 0
}

func compare(env environment, cases []*Case, py, nat launcher) int {
	// The same directories for both, one launcher after the other: what covers a path (the prompt's digest) is the same.
	a := runAll(env, cases, py, env.base)
	b := runAll(env, cases, nat, env.base)
	failed := 0
	for i := range cases {
		if a[i].err != nil || b[i].err != nil {
			failed++
			fmt.Printf("FAIL %s: %v %v\n", cases[i].Name, a[i].err, b[i].err)
			continue
		}
		diffs := differences(a[i].obs, b[i].obs)
		if len(diffs) > 0 && (cases[i].EngineDiagnostic || cases[i].EngineDifference != "") {
			// A marked case may differ only as its mark allows, and only in the spans the corpus records (against
			// this run's reference).
			c := *cases[i]
			c.Expect = a[i].obs
			if o, err := engineOverride(&c, b[i].obs); err == nil && reflect.DeepEqual(o, cases[i].Native) {
				fmt.Printf("engine %s (the engines differ as marked: docs/launcher.md)\n", cases[i].Name)
				continue
			}
		}
		if len(diffs) > 0 {
			failed++
			fmt.Printf("DIFF %s (python, then native):\n", cases[i].Name)
			for _, d := range diffs {
				fmt.Println("  " + d)
			}
			continue
		}
		fmt.Printf("same %s\n", cases[i].Name)
	}
	fmt.Printf("%d of %d cases answered the same, or differed only as marked\n", len(cases)-failed, len(cases))
	if failed > 0 {
		return 1
	}
	return 0
}

func record(env environment, corpus *Corpus, cases []*Case, l launcher, path string, native bool) {
	for _, r := range runAll(env, cases, l, env.base) {
		if r.err != nil {
			fail(r.c.Name + ": " + r.err.Error())
		}
		digestPlaceholder(r.obs)
		if !native {
			r.c.Expect = r.obs
			continue
		}
		if r.c.Expect == nil {
			fail(r.c.Name + ": record the reference first")
		}
		override, err := engineOverride(r.c, r.obs)
		if err != nil {
			fail(r.c.Name + ": " + err.Error())
		}
		r.c.Native = override
	}
	var buf bytes.Buffer
	encoder := json.NewEncoder(&buf)
	encoder.SetEscapeHTML(false)
	encoder.SetIndent("", "  ")
	if err := encoder.Encode(corpus); err != nil {
		fail(err.Error())
	}
	if err := os.WriteFile(path, buf.Bytes(), 0o644); err != nil {
		fail(err.Error())
	}
}

// The differences between two observations, one line each.
func differences(want, got *Observation) []string {
	var out []string
	add := func(field string, a, b any) {
		ja, _ := json.Marshal(a)
		jb, _ := json.Marshal(b)
		if !bytes.Equal(ja, jb) {
			out = append(out, fmt.Sprintf("%s: want %s, got %s", field, ja, jb))
		}
	}
	add("status", want.Status, got.Status)
	add("stdout", want.Stdout, got.Stdout)
	add("stderr", want.Stderr, got.Stderr)
	add("registry calls", want.Registry, got.Registry)
	keys := map[string]bool{}
	for k := range want.Files {
		keys[k] = true
	}
	for k := range got.Files {
		keys[k] = true
	}
	names := make([]string, 0, len(keys))
	for k := range keys {
		names = append(names, k)
	}
	sort.Strings(names)
	for _, k := range names {
		w, wok := want.Files[k]
		g, gok := got.Files[k]
		switch {
		case !wok:
			out = append(out, fmt.Sprintf("file %s: not expected, got %q", k, g))
		case !gok:
			out = append(out, fmt.Sprintf("file %s: expected %q, missing", k, w))
		case w != g:
			out = append(out, fmt.Sprintf("file %s: want %q, got %q", k, w, g))
		}
	}
	switch {
	case want.Driver == nil && got.Driver != nil:
		out = append(out, "driver: not expected to start, but it did")
	case want.Driver != nil && got.Driver == nil:
		out = append(out, "driver: expected to start, but it did not")
	case want.Driver != nil:
		add("driver argv", want.Driver.Argv, got.Driver.Argv)
		add("driver context", want.Driver.Context, got.Driver.Context)
		add("driver descriptors", want.Driver.Descriptors, got.Driver.Descriptors)
		add("driver ignored signals", want.Driver.Ignored, got.Driver.Ignored)
		add("driver umask", want.Driver.Umask, got.Driver.Umask)
		add("driver directory", want.Driver.Directory, got.Driver.Directory)
		ek := map[string]bool{}
		for k := range want.Driver.Env {
			ek[k] = true
		}
		for k := range got.Driver.Env {
			ek[k] = true
		}
		var envNames []string
		for k := range ek {
			envNames = append(envNames, k)
		}
		sort.Strings(envNames)
		for _, k := range envNames {
			w, wok := want.Driver.Env[k]
			g, gok := got.Driver.Env[k]
			if wok != gok || w != g {
				out = append(out, fmt.Sprintf("driver environment %s: want %q (set %v), got %q (set %v)", k, w, wok, g, gok))
			}
		}
	}
	return out
}
