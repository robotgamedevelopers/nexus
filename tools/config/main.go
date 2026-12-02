// Command nova-config keeps a fleet's machines and services, the friends that
// work on it, and the model providers and models it can call, as rows in
// PostgreSQL, each write with a history row, and
// prints the machines and services as an Ansible inventory. Other programs
// read the same rows through package github.com/mas-bandwidth/nova-tools/v2/modules/config.
package main

import (
	"cmp"
	"context"
	_ "embed"
	"errors"
	"flag"
	"fmt"
	"io"
	"maps"
	"os"
	"regexp"
	"slices"
	"strconv"
	"strings"
	"time"
)

//go:embed schema.sql
var schemaSQL string

// deps is what run reaches outside the process through.
type deps struct {
	getenv   func(string) string
	hostname func() (string, error)
	now      func() time.Time
	store    Store
}

// refusal is a refusal of the store or of the row: exit 1, never 2.
type refusal struct{ msg string }

func (r refusal) Error() string { return r.msg }

func refused(format string, a ...any) error { return refusal{fmt.Sprintf(format, a...)} }

func run(ctx context.Context, args []string, d deps, stdout, stderr io.Writer) int {
	if len(args) == 0 || args[0] == "-h" || args[0] == "--help" || args[0] == "help" && len(args) == 1 {
		fmt.Fprint(stdout, usage)
		return 0
	}
	if args[0] == "help" {
		args = args[1:]
		if len(args) == 1 && wantsHelp(args) {
			args = []string{"help"}
		}
		if text, ok := helpText(args); ok {
			fmt.Fprint(stdout, text)
			return 0
		}
		return fail(stderr, "help", unknownVerb(strings.Join(args[:min(2, len(args))], " ")))
	}
	path, rest := args[:1], args[1:]
	k, isKind := kinds[path[0]]
	if isKind && len(rest) > 0 && !strings.HasPrefix(rest[0], "-") {
		path, rest = args[:2], args[2:]
	}
	name := strings.Join(path, " ")
	if text, ok := helpText(path); ok && wantsHelp(rest) {
		fmt.Fprint(stdout, text)
		return 0
	}
	var err error
	switch {
	case name == "friend watch":
		err = watchFriends(ctx, rest, d, stdout)
	case isKind && len(path) == 1:
		err = usagef(name, "the verbs are "+strings.Join(kindOps, ", "), "wants a verb")
	case isKind && slices.Contains(kindOps, path[1]):
		err = runKind(ctx, k, name, rest, d, stdout)
	case path[0] == "schema" && len(rest) > 0:
		err = usagef(name, "", "%s", map[bool]string{true: "unknown flag " + rest[0], false: "takes no arguments"}[strings.HasPrefix(rest[0], "-")])
	case path[0] == "schema":
		fmt.Fprint(stdout, schemaSQL)
		fmt.Fprintln(stderr, "CONFIG SCHEMA OK\nnext: nova-config schema | PGPASSWORD=\"$NOVA_PG_PASSWORD\" psql \"$NOVA_PG_DSN\"")
	case path[0] == "inventory":
		err = runInventory(ctx, rest, d, stdout)
	case path[0] == "history":
		err = runHistory(ctx, rest, d, stdout)
	default:
		err = unknownVerb(strings.Join(args[:min(2, len(args))], " "))
	}
	return fail(stderr, name, err)
}

// fail prints an error as its one line and is the exit code: 0 for none, 1 for a
// refusal, 2 for a usage error or a run that could not happen.
func fail(stderr io.Writer, verb string, err error) int {
	var u usageError
	var r refusal
	switch {
	case err == nil:
		return 0
	case errors.As(err, &u):
		fmt.Fprintln(stderr, escape(err.Error()))
		return 2
	}
	fmt.Fprintf(stderr, "nova-config %s: %s\n", verb, escape(err.Error()))
	return map[bool]int{true: 1, false: 2}[errors.As(err, &r)]
}

var invalidValue = regexp.MustCompile(`^(?:invalid|parse) .*?(?:value )?("[^"]*") for flag -(\S+):`)

// flags parses a verb's flags around the words before them. A flag it does not
// have is a usage error that names the flag and, as hint, what the verb takes.
func flags(verb, hint string, args []string, define func(*flag.FlagSet)) (*flag.FlagSet, []string, error) {
	fs := flag.NewFlagSet("nova-config "+verb, flag.ContinueOnError)
	fs.SetOutput(io.Discard)
	define(fs)
	var words []string
	for len(args) > 0 && !strings.HasPrefix(args[0], "-") {
		words, args = append(words, args[0]), args[1:]
	}
	if err := fs.Parse(args); err != nil {
		msg := err.Error()
		if m, ok := strings.CutPrefix(msg, "flag provided but not defined: -"); ok {
			msg = "unknown flag --" + m
		} else if m, ok := strings.CutPrefix(msg, "flag needs an argument: -"); ok {
			msg = "--" + m + " wants a value"
		} else if m := invalidValue.FindStringSubmatch(msg); m != nil {
			msg = fmt.Sprintf("--%s %s: not a valid value", m[2], m[1])
		}
		return nil, nil, usagef(verb, hint, "%s", oneLine(msg))
	}
	return fs, append(words, fs.Args()...), nil
}

// str is a flag's value, empty when the verb has no such flag.
func str(fs *flag.FlagSet, name string) string {
	if f := fs.Lookup(name); f != nil {
		return f.Value.String()
	}
	return ""
}

func open(_ context.Context, _ *flag.FlagSet, d deps) (Store, error) { return d.store, nil }

func runKind(ctx context.Context, k *kind, verb string, args []string, d deps, stdout io.Writer) error {
	op := verb[len(k.name)+1:]
	write := op == "add" || op == "set" || op == "remove"
	hint := k.fieldsLine()
	fs, words, err := flags(verb, hint, args, func(fs *flag.FlagSet) {
		fs.Bool("json", false, "print one JSON object instead of the lines")
		if !write {
			return
		}
		fs.String("actor", cmp.Or(d.getenv("NOVA_ACTOR"), d.getenv("USER"), d.getenv("LOGNAME")), "the name the write is recorded under")
		fs.String("reason", "", "why: one line, recorded in the history row")
		fs.Bool("dry-run", false, "print the change and write nothing")
		for _, f := range append(slices.Clip(k.fields), k.extra...) {
			if op != "remove" {
				fs.String(f.name, "", f.typ)
			}
		}
	})
	if err != nil {
		return err
	}
	given := map[string]string{} // the field flags on the line
	fs.Visit(func(f *flag.Flag) {
		if slices.ContainsFunc(append(slices.Clip(k.fields), k.extra...), func(x field) bool { return x.name == f.Name }) {
			given[f.Name] = f.Value.String()
		}
	})
	if len(words) > 1 {
		return usagef(verb, hint, "unexpected words %q", words[1:])
	}
	name := strings.Join(words, "")
	if (op == "list") != (name == "") {
		return usagef(verb, hint, "wants %s", map[bool]string{true: "no name", false: "a name"}[op == "list"])
	}
	actor, reason := str(fs, "actor"), str(fs, "reason")
	var after Row
	var missing, problems []string
	if write {
		for _, f := range k.fields {
			if _, ok := given[f.name]; op == "add" && f.required && !ok {
				missing = append(missing, "--"+f.name)
			}
		}
		if strings.TrimSpace(actor) == "" {
			missing = append(missing, "--actor")
		}
		if len(missing) > 0 {
			problems = append(problems, "missing required flag "+strings.Join(missing, ", "))
		}
		if strings.ContainsAny(reason, "\r\n") {
			problems = append(problems, "--reason wants one line")
		}
		if op == "set" && len(given) == 0 {
			problems = append(problems, "no field given to set")
		} else if op == "add" {
			after, err = k.newRow(name, given)
		} else if op == "set" { // the values given, with no check of the row: it is checked whole once they are on the row the store holds
			_, err = (&kind{fields: k.fields, extra: k.extra}).merge(Row{F: map[string]string{}}, given) // no check, so any error is a valueError
		}
		if err != nil {
			problems = append(problems, err.Error())
		}
		if len(problems) > 0 {
			return usagef(verb, hint, "%s", strings.Join(problems, "; "))
		}
	}
	st, err := open(ctx, fs, d)
	if err != nil {
		return err
	}
	defer st.Close()
	rows, err := st.List(ctx, k)
	if err != nil {
		return err
	}
	var cur Row
	found := false
	for _, r := range rows {
		if r.Name == name {
			cur, found = r, true
		}
	}
	switch {
	case op == "list":
		printRows(stdout, k, verb, rows, nil, str(fs, "json") == "true")
		return nil
	case op != "add" && !found:
		return refused("%s %s not found; run: nova-config %s list", k.name, name, k.name)
	case op == "show":
		var services []string
		if k.name == "machine" {
			ls, err := st.List(ctx, kinds["service"])
			for _, l := range ls {
				if l.F["machine"] == name {
					services = append(services, l.Name)
				}
			}
			if err != nil {
				return err
			}
		}
		printRows(stdout, k, verb, []Row{cur}, services, str(fs, "json") == "true")
		return nil
	}
	before := cur
	// A rented record goes only once nothing at the provider can bill: no box, and no spot request that could still
	// fulfil one. An empty instance id alone proves nothing.
	if handles := rentHandles(cur); k.name == "rented" && op == "remove" && handles != "" {
		return refused("rented %s still has %s at %s, which may bill; return it, which removes this record once each is gone at the provider (or, once each is gone, clear it: nova-config rented set %s --provider_id '' --spot_request ''); run: nova-fleet rented", name, handles, cur.F["provider"], name)
	}
	if op == "add" {
		before = Row{}
	} else if op == "set" {
		if after, err = k.merge(cur, given); err != nil {
			return refusal{err.Error()}
		}
		if k.name == "rented" {
			if err := handleFixed(cur, after); err != nil {
				return err
			}
		}
	}
	if err := related(ctx, st, k, op, name, after); err != nil {
		return err
	}
	if k.name == "machine" && op != "remove" { // an admin runner label is checked against every machine's runners, the row as written
		fleetRows := append([]Row{after}, slices.DeleteFunc(slices.Clone(rows), func(r Row) bool { return r.Name == name })...)
		if cs := adminClashes(fleetRows, name); len(cs) > 0 {
			msgs := []string{}
			for _, c := range cs {
				msgs = append(msgs, c.msg)
			}
			return refusal{strings.Join(msgs, "; ")}
		}
	}
	if str(fs, "dry-run") == "true" {
		if _, err := st.Write(ctx, k, op, before, after, actor, reason, true); err != nil {
			return err
		}
		fmt.Fprintln(stdout, planLines(k, op, name, actor, reason, before.F, after.F))
		return nil
	}
	var changed []string // the fields a set really changes
	for _, n := range slices.Sorted(maps.Keys(given)) {
		if after.F[n] != cur.F[n] {
			changed = append(changed, n)
		}
	}
	if op == "set" && len(changed) == 0 { // nothing differs: no write, no history row
		fmt.Fprintf(stdout, "CONFIG SET kind=%s name=%s changed=none rev=unchanged\n", k.name, value(name))
		return nil
	}
	rev, err := st.Write(ctx, k, op, before, after, actor, reason, false)
	if err != nil {
		return err
	}
	line := fmt.Sprintf("CONFIG %s kind=%s name=%s rev=%d", strings.ToUpper(op), k.name, value(name), rev)
	if op == "set" {
		line += " changed=" + value(strings.Join(changed, ","))
	}
	fmt.Fprintln(stdout, line)
	if k.name == "machine" && op == "add" {
		fmt.Fprintln(stdout, "next: nova-fleet join "+name)
	} else if k.name == "service" && op != "remove" {
		fmt.Fprintln(stdout, "next: nova-fleet services --check")
	}
	return nil
}

// watchFriends prints the friend directory (config.Store.WatchFriends) as one JSON line now and after each committed
// friend or harness write, or with --output replaces that file with it atomically, until the store fails.
func watchFriends(ctx context.Context, args []string, d deps, stdout io.Writer) error {
	fs, words, err := flags("friend watch", "", args, func(fs *flag.FlagSet) { fs.String("output", "", "replace this file atomically") })
	if err != nil || len(words) > 0 {
		return cmp.Or(err, usagef("friend watch", "", "takes no arguments"))
	}
	ctx = context.WithoutCancel(ctx) // no deadline: it runs until the store fails, for a service manager to restart
	st, err := open(ctx, fs, d)
	if err != nil {
		return err
	}
	defer st.Close()
	out := str(fs, "output")
	return st.WatchFriends(ctx, func(dir any) error {
		if out == "" {
			_, err := fmt.Fprintln(stdout, marshal(dir))
			return err
		}
		if err := os.WriteFile(out+".tmp", []byte(marshal(dir)+"\n"), 0o600); err != nil {
			return err
		}
		return os.Rename(out+".tmp", out)
	})
}

var historyHint = "history takes [<kind> [<name>]] --since <duration|RFC3339> --max <n> --json --pg <dsn>; kinds: " + strings.Join(kindOrder, ", ")

// parseSince is a duration back from now (90m, 24h, 7d) or an RFC 3339 time.
func parseSince(s string, now time.Time) (time.Time, error) {
	if t, err := time.Parse(time.RFC3339, s); err == nil {
		return t, nil
	}
	days, isDays := strings.CutSuffix(s, "d")
	d, err := time.ParseDuration(map[bool]string{true: days + "h", false: s}[isDays])
	if isDays {
		d *= 24
	}
	if err != nil || d <= 0 {
		return time.Time{}, fmt.Errorf("--since %q: want a duration such as 90m, 24h or 7d, or an RFC 3339 time", s)
	}
	return now.Add(-d), nil
}

func runHistory(ctx context.Context, args []string, d deps, stdout io.Writer) error {
	fs, words, err := flags("history", historyHint, args, func(fs *flag.FlagSet) {
		fs.String("since", "", "only writes since this duration back or RFC 3339 time")
		fs.Int("max", 20, "the most writes shown; 0 for all")
		fs.Bool("json", false, "print one JSON object instead of the lines")
	})
	if err != nil {
		return err
	}
	q := HistoryQuery{}
	switch {
	case len(words) > 2:
		return usagef("history", historyHint, "unexpected words %q", words[2:])
	case len(words) == 2:
		q.Name = words[1]
		fallthrough
	case len(words) == 1:
		if q.Kind = words[0]; !slices.Contains(kindOrder, q.Kind) {
			return usagef("history", historyHint, "unknown kind %q", q.Kind)
		}
	}
	max, _ := strconv.Atoi(str(fs, "max")) // ignored: the flag package has parsed it as an int
	if max < 0 {
		return usagef("history", historyHint, "--max %d: want a number, 0 for all", max)
	}
	if max > 0 {
		q.Limit = max + 1
	}
	if s := str(fs, "since"); s != "" {
		if q.Since, err = parseSince(s, d.now()); err != nil {
			return usagef("history", historyHint, "%s", err.Error())
		}
	}
	st, err := open(ctx, fs, d)
	if err != nil {
		return err
	}
	defer st.Close()
	entries, err := st.History(ctx, q)
	if err != nil {
		return err
	}
	more := max > 0 && len(entries) > max
	if more {
		entries = entries[:max]
	}
	var items []string
	for _, e := range entries {
		if str(fs, "json") == "true" {
			items = append(items, fmt.Sprintf(`{"rev":%d,"at":%s,"actor":%s,"kind":%s,"name":%s,"op":%s,"before":%s,"after":%s}`, e.ID, jsonString(e.At), jsonString(e.Actor), jsonString(e.Kind), jsonString(e.Name), jsonString(e.Op), marshal(e.Before), marshal(e.After)))
		} else {
			head := fmt.Sprintf("HISTORY at=%s actor=%s kind=%s name=%s op=%s rev=%d", value(e.At), value(e.Actor), value(e.Kind), value(e.Name), value(e.Op), e.ID)
			fmt.Fprintln(stdout, strings.Join(append([]string{head}, changeLines(map[bool]*kind{true: kinds[e.Kind], false: {}}[kinds[e.Kind] != nil], e.Op, e.Before, e.After)...), "\n")) // a kind this tool does not know has no fields: every column of its row prints as text
		}
	}
	// No writes in Nexus's own records says where the fleet's registry history is, as an empty list does (registryVerb):
	// "rows 0" read as "nothing has changed" while the registry held the fleet's writes (Emma, 2026-12-02).
	pointer := ""
	if len(entries) == 0 {
		pointer = "nexus_registry history"
	}
	if str(fs, "json") == "true" {
		registry := ""
		if pointer != "" {
			registry = `,"registry":` + jsonString(pointer)
		}
		_, err = fmt.Fprintf(stdout, `{"result":{"verb":"history","status":"ok","exit":0},"facts":{"rows":%d,"more":%t%s},"items":[%s]}`+"\n", len(entries), more, registry, strings.Join(items, ","))
		return err
	}
	_, err = fmt.Fprintf(stdout, "CONFIG HISTORY rows=%d%s\n", len(entries), map[bool]string{true: " more=true"}[more])
	if err == nil && pointer != "" {
		_, err = fmt.Fprintf(stdout, "none in Nexus's own records; the fleet's registry history is read with %s\n", pointer)
	}
	return err
}
