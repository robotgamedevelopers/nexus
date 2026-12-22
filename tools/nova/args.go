package main

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"regexp"
	"slices"
	"strconv"
	"strings"
)

// A command line for one nova-tools program: the program's name, its arguments and the environment it adds.
type command struct {
	Program string
	Args    []string
	Env     []string
	// The directory it runs in; empty: this helper's own.
	Dir string
	// nexus_sandbox's grants, which the process wall must hold (wall.go).
	Reads, Writes []string
	// nexus_fleet: the call is one of the read-only shapes every AI may run (readOnlyFleet); anything else needs the
	// admin mark or the fleet.run capability (main.go, fleetAllowed).
	ReadOnly bool
	// nexus_sandbox's run (the other verbs run no command).
	Run bool
	// nexus_fleet: the names of secrets the play needs in its environment (fleetArgs.Secrets), handed by the packaged
	// nova-secrets exec from the server login's store, as nexus_secrets exec hands them (main.go, withSecrets).
	Secrets []string
}

var word = regexp.MustCompile(`^[a-z][a-z0-9-]{0,63}$`)

func clean(field string, values ...string) error {
	for _, v := range values {
		if strings.ContainsRune(v, 0) || len(v) > 65536 {
			return fmt.Errorf("%s: a value holds a NUL byte or is longer than 64 KiB", field)
		}
	}
	return nil
}

func decode(raw []byte, into any) error {
	d := json.NewDecoder(strings.NewReader(string(raw)))
	d.DisallowUnknownFields()
	if err := d.Decode(into); err != nil {
		return fmt.Errorf("invalid arguments: %v", err)
	}
	return nil
}

// nexus_fleet → nova-fleet <verb> [args...]. verb is a nova-fleet verb (plays, show, check, rented, up, help) or a
// play's name; nova-fleet itself refuses one it does not know, with its own message and exit 2. A host change is
// always a play: the tool runs nova-fleet and nothing else.
//
// secrets names values a play reads from its environment (security-check's NOVA_SECURITY_CHECK_PUSH_KEY): the
// rough edge re-eaa90967, 2026-12-18, where neither nexus_fleet nor nexus_secrets exec could run such a play inside
// nexus. A call that names any is never read-only, and needs secrets.exec as well as the fleet's own grant.
type fleetArgs struct {
	Verb    string   `json:"action"`
	Args    []string `json:"args"`
	Secrets []string `json:"secrets"`
}

// secretName is a secret's name as nova-secrets exec takes it (letters, digits and _, not first a digit).
var secretName = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_]{0,127}$`)

func fleetCommand(raw []byte) (command, error) {
	var a fleetArgs
	if err := decode(raw, &a); err != nil {
		return command{}, err
	}
	if !word.MatchString(a.Verb) {
		return command{}, errors.New("action: a nova-fleet verb or play name (plays, show, check, rented, up, help, or a play from plays)")
	}
	if err := clean("args", a.Args...); err != nil {
		return command{}, err
	}
	if len(a.Secrets) > 64 {
		return command{}, errors.New("secrets: at most 64 names")
	}
	var names []string
	for _, n := range a.Secrets {
		if !secretName.MatchString(n) {
			return command{}, errors.New("secrets: a secret's name is letters, digits and _ (as nexus_secrets names lists it)")
		}
		if !slices.Contains(names, n) {
			names = append(names, n)
		}
	}
	return command{Program: "nova-fleet", Args: append([]string{a.Verb}, a.Args...), Secrets: names,
		ReadOnly: len(names) == 0 && readOnlyFleet(a.Verb, a.Args)}, nil
}

// readOnlyFleet is whether a nova-fleet call only reads: plays; show [<play|file>]; check [--runners <url>];
// rented [--json]; help [<topic>]. Every other verb, every play, and any other argument runs or changes something.
func readOnlyFleet(verb string, args []string) bool {
	plain := func(v string) bool { return v != "" && !strings.HasPrefix(v, "-") }
	switch n := len(args); verb {
	case "plays":
		return n == 0
	case "show", "help":
		return n == 0 || n == 1 && plain(args[0])
	case "check":
		return n == 0 || n == 2 && args[0] == "--runners" && strings.HasPrefix(args[1], "https://")
	case "rented":
		return n == 0 || n == 1 && args[0] == "--json"
	}
	return false
}

// nexus_sandbox → nova-sandbox check | probe | help [topic] | [--read D]... [--write D]... [--net-deny
// [--net-allow H:P]...] [--gpu] [--env N]... -- argv...
type sandboxArgs struct {
	Verb     string   `json:"action"`
	Topic    string   `json:"topic"`
	Read     []string `json:"read"`
	Write    []string `json:"write"`
	NetDeny  bool     `json:"netDeny"`
	NetAllow []string `json:"netAllow"`
	GPU      bool     `json:"gpu"`
	Env      []string `json:"env"`
	Argv     []string `json:"argv"`
}

func sandboxCommand(raw []byte) (command, error) {
	var a sandboxArgs
	if err := decode(raw, &a); err != nil {
		return command{}, err
	}
	if err := clean("sandbox", append(append(append(append(append([]string{a.Topic}, a.Read...), a.Write...), a.NetAllow...), a.Env...), a.Argv...)...); err != nil {
		return command{}, err
	}
	wall := len(a.Read) > 0 || len(a.Write) > 0 || a.NetDeny || len(a.NetAllow) > 0 || a.GPU || len(a.Env) > 0
	switch a.Verb {
	case "check", "probe", "help":
		if wall || len(a.Argv) > 0 || (a.Topic != "" && a.Verb != "help") {
			return command{}, fmt.Errorf("%s takes no wall or argv (topic only with help)", a.Verb)
		}
		args := []string{a.Verb}
		if a.Topic != "" {
			args = append(args, a.Topic)
		}
		return command{Program: "nova-sandbox", Args: args}, nil
	case "run":
		if len(a.Argv) == 0 {
			return command{}, errors.New("run needs argv: the command and its arguments")
		}
		if a.Topic != "" {
			return command{}, errors.New("topic is only for help")
		}
		var args []string
		for _, d := range a.Read {
			args = append(args, "--read", d)
		}
		for _, d := range a.Write {
			args = append(args, "--write", d)
		}
		if a.NetDeny {
			args = append(args, "--net-deny")
		}
		for _, h := range a.NetAllow {
			args = append(args, "--net-allow", h)
		}
		if a.GPU {
			args = append(args, "--gpu")
		}
		for _, n := range a.Env {
			args = append(args, "--env", n)
		}
		return command{Program: "nova-sandbox", Args: append(append(args, "--"), a.Argv...), Reads: a.Read, Writes: a.Write, Run: true}, nil
	}
	return command{}, errors.New("action: run, check, probe or help")
}

// goCacheMark is the first line of the README the go command writes into every build cache it opens.
const goCacheMark = "This directory holds cached build artifacts from the Go build system.\n"

// goBuildCache is `dir`, cleaned, when it is a Go build cache: an absolute path holding the go command's README. The
// cleaner removes old files there as the server's login, so no other directory that login can write is taken.
func goBuildCache(dir string) (string, error) {
	refused := fmt.Errorf("cache: %q is not a Go build cache (an absolute path holding the README the go command "+
		"writes there); give the directory `go env GOCACHE` prints", dir)
	if !filepath.IsAbs(dir) {
		return "", refused
	}
	cleanDir := filepath.Clean(dir)
	realDir, err := filepath.EvalSymlinks(cleanDir)
	if err != nil {
		return "", refused
	}
	root, err := os.OpenRoot(realDir)
	if err != nil {
		return "", refused
	}
	defer root.Close()
	f, err := root.Open("README")
	if err != nil {
		return "", refused
	}
	defer f.Close()
	if info, err := f.Stat(); err != nil || !info.Mode().IsRegular() {
		return "", refused
	}
	head := make([]byte, len(goCacheMark))
	if _, err := io.ReadFull(f, head); err != nil || string(head) != goCacheMark {
		return "", refused
	}
	return cleanDir, nil
}

// nexus_go_cache_clean → nova-go-cache-clean, whose settings are its environment (DISK_CLEAN_*, DISK_WARN_PCT).
type cacheArgs struct {
	Action         string `json:"action"`
	Cache          string `json:"cache"`
	AgeMinutes     *int   `json:"ageMinutes"`
	PressedMinutes *int   `json:"pressedMinutes"`
	WarnPercent    *int   `json:"warnPercent"`
}

func cacheCommand(raw []byte) (command, error) {
	var a cacheArgs
	if err := decode(raw, &a); err != nil {
		return command{}, err
	}
	if a.Action != "clean" && a.Action != "dry-run" {
		return command{}, errors.New("action: clean, or dry-run to remove nothing and say WOULD")
	}
	if a.Cache == "" {
		return command{}, errors.New("cache: the Go build cache to trim, as `go env GOCACHE` prints it")
	}
	if err := clean("cache", a.Cache); err != nil {
		return command{}, err
	}
	cache, err := goBuildCache(a.Cache)
	if err != nil {
		return command{}, err
	}
	env := []string{"DISK_CLEAN_CACHE=" + cache}
	if a.Action == "dry-run" {
		env = append(env, "DISK_CLEAN_DRY=1")
	}
	for _, n := range []struct {
		name string
		v    *int
	}{{"DISK_CLEAN_AGE_MIN", a.AgeMinutes}, {"DISK_CLEAN_PRESSED_MIN", a.PressedMinutes}, {"DISK_WARN_PCT", a.WarnPercent}} {
		if n.v != nil {
			if *n.v < 0 {
				return command{}, fmt.Errorf("%s: not negative", n.name)
			}
			env = append(env, n.name+"="+strconv.Itoa(*n.v))
		}
	}
	cmd := command{Program: "nova-go-cache-clean", Env: env}
	if a.Action == "clean" {
		cmd.Writes = []string{cache}
	} else {
		cmd.Reads = []string{cache}
	}
	return cmd, nil
}

var tools = map[string]func([]byte) (command, error){
	"fleet":          fleetCommand,
	"sandbox":        sandboxCommand,
	"go-cache-clean": cacheCommand,
}
