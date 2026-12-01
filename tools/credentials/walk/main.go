// walk drives the broker's decision (credentials.Parse, then ForGitHub or ForSSH, as the broker calls them) with a
// seeded random walk over the configurations of models/Credentials.tla, and writes the trace as a TLA+ module
// (CredentialsTraceData.tla) for models/CredentialsTrace.tla, under which TLC checks that it is a behaviour of
// models/Credentials.tla.
//
//	go run ./walk <seed> <steps> <out.tla> [--faulty-personal | --faulty-default-first | --faulty-no-grant]
//
// The seam: the walk holds the configuration as the model does (two AIs, "a" and the admin "r"; logins l1, l2;
// identities i1 for h1 and i2 for h1 and h2; one repository o/p), edits one field at a time, writes it out as
// credentials.json text, and at each call parses that text with the real Parse and asks the real ForGitHub or
// ForSSH. The outcome and the credential in each record are the code's. A fault is planted in the walk's use of the
// decision, as a broker that broke a rule would: the trace check must reject each.
package main

import (
	"encoding/json"
	"errors"
	"fmt"
	"math/rand"
	"os"
	"sort"
	"strings"

	"nexus.local/credentials"
)

var (
	ais    = []string{"a", "r"}
	admins = map[string]bool{"r": true}
	logins = []string{"l1", "l2"}
	idents = map[string][]string{"i1": {"h1"}, "i2": {"h1", "h2"}}
	hosts  = []string{"h1", "h2"}
	levels = []string{"none", "read", "write"}
	// The host grants the model's instance has: {}, {h1}, {h1, h2}.
	hostGrants = [][]string{{}, {"h1"}, {"h1", "h2"}}
)

const (
	none  = "none"
	unset = "unset"
	repo  = "o/p" // the model's repository "p"
)

// level is one place's setting: a login or identity name, a repository level, or a host set; unset when not set.
type state struct {
	own, ownSSH, ownRepos    map[string]string
	dflt, dfltSSH, dfltRepos string
	ownHosts                 map[string][]string // nil: unset
	dfltHosts                []string
}

type record struct {
	op, ai, target, val string
	write               bool
	outcome, cred       string
	hosts               []string
	s                   state
}

func (s state) json() []byte {
	l := map[string]any{}
	for _, n := range logins {
		l[n] = map[string]string{"account": n, "secret": strings.ToUpper(n) + "_TOKEN"}
	}
	id := map[string]any{}
	for n, h := range idents {
		id[n] = map[string]any{"secret": strings.ToUpper(n) + "_KEY", "user": "nova", "hosts": h}
	}
	entry := func(login, ident, repos string, hs []string) map[string]any {
		e := map[string]any{}
		if login != none {
			e["github"] = login
		}
		if ident != none {
			e["ssh"] = []string{ident}
		}
		switch repos {
		case unset:
		case "none":
			e["repos"] = map[string]string{} // set, to nothing
		default:
			e["repos"] = map[string]string{repo: repos}
		}
		if hs != nil {
			e["hosts"] = hs
		}
		return e
	}
	a := map[string]any{}
	for _, ai := range ais {
		a[ai] = entry(s.own[ai], s.ownSSH[ai], s.ownRepos[ai], s.ownHosts[ai])
	}
	raw, err := json.Marshal(map[string]any{"logins": l, "identities": id, "ais": a,
		"default": entry(s.dflt, s.dfltSSH, s.dfltRepos, s.dfltHosts)})
	if err != nil {
		panic(err)
	}
	return raw
}

func (s state) clone() state {
	c := s
	c.own, c.ownSSH, c.ownRepos, c.ownHosts = map[string]string{}, map[string]string{}, map[string]string{}, map[string][]string{}
	for _, ai := range ais {
		c.own[ai], c.ownSSH[ai], c.ownRepos[ai] = s.own[ai], s.ownSSH[ai], s.ownRepos[ai]
		if s.ownHosts[ai] != nil {
			c.ownHosts[ai] = s.ownHosts[ai]
		}
	}
	return c
}

func pick[T any](r *rand.Rand, xs []T) T { return xs[r.Intn(len(xs))] }

func main() {
	if len(os.Args) < 4 {
		fmt.Fprintln(os.Stderr, "usage: walk <seed> <steps> <out.tla> [--faulty-personal|--faulty-default-first|--faulty-no-grant]")
		os.Exit(2)
	}
	var seed, steps int
	fmt.Sscan(os.Args[1], &seed)
	fmt.Sscan(os.Args[2], &steps)
	faulty := ""
	for _, a := range os.Args[4:] {
		switch a {
		case "--faulty-personal", "--faulty-default-first", "--faulty-no-grant":
			faulty = strings.TrimPrefix(a, "--faulty-")
		default:
			fmt.Fprintln(os.Stderr, "walk: unknown argument "+a)
			os.Exit(2)
		}
	}
	r := rand.New(rand.NewSource(int64(seed)))
	s := state{own: map[string]string{}, ownSSH: map[string]string{}, ownRepos: map[string]string{},
		ownHosts: map[string][]string{}, dflt: none, dfltSSH: none, dfltRepos: unset}
	for _, ai := range ais {
		s.own[ai], s.ownSSH[ai], s.ownRepos[ai] = none, none, unset
	}
	identNames := []string{"i1", "i2"}
	var records []record
	counts := map[string]int{}
	for len(records) < steps {
		rec := record{}
		switch k := r.Intn(12); {
		case k < 3:
			rec = call(s, "github", pick(r, ais), repo, r.Intn(2) == 0, faulty)
		case k < 5:
			rec = call(s, "ssh", pick(r, ais), pick(r, hosts), false, faulty)
		default:
			ai := pick(r, ais)
			rec.ai = ai
			switch r.Intn(8) {
			case 0:
				rec.op, rec.val = "edit-own", pick(r, append([]string{none}, logins...))
				s.own[ai] = rec.val
			case 1:
				rec.op, rec.val = "edit-default", pick(r, append([]string{none}, logins...))
				s.dflt = rec.val
			case 2:
				rec.op, rec.val = "edit-own-ssh", pick(r, append([]string{none}, identNames...))
				s.ownSSH[ai] = rec.val
			case 3:
				rec.op, rec.val = "edit-default-ssh", pick(r, append([]string{none}, identNames...))
				s.dfltSSH = rec.val
			case 4:
				rec.op, rec.val = "edit-own-repos", pick(r, append([]string{unset}, levels...))
				s.ownRepos[ai] = rec.val
			case 5:
				rec.op, rec.val = "edit-default-repos", pick(r, append([]string{unset}, levels...))
				s.dfltRepos = rec.val
			case 6:
				rec.op = "edit-own-hosts"
				if g := r.Intn(len(hostGrants) + 1); g == len(hostGrants) {
					rec.val = unset
					delete(s.ownHosts, ai)
				} else {
					rec.hosts = hostGrants[g]
					s.ownHosts[ai] = hostGrants[g]
				}
			case 7:
				rec.op = "edit-default-hosts"
				if g := r.Intn(len(hostGrants) + 1); g == len(hostGrants) {
					rec.val = unset
					s.dfltHosts = nil
				} else {
					rec.hosts = hostGrants[g]
					s.dfltHosts = hostGrants[g]
				}
			}
		}
		rec.s = s.clone()
		counts[rec.op]++
		if rec.op == "github" || rec.op == "ssh" {
			counts[rec.op+" "+rec.outcome]++
		}
		records = append(records, rec)
	}
	if err := os.WriteFile(os.Args[3], []byte(write(records)), 0o644); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	out, _ := json.Marshal(map[string]any{"records": len(records), "steps": counts, "faulty": faulty})
	fmt.Println(string(out))
}

// call is one broker decision on the configuration s, made by the real code on credentials.json text.
func call(s state, op, ai, target string, write bool, faulty string) record {
	rec := record{op: op, ai: ai, target: target, write: write}
	c, err := credentials.Parse(s.json())
	if err != nil {
		panic(fmt.Sprintf("the walk wrote a file Parse refuses: %v\n%s", err, s.json()))
	}
	admin := admins[ai] || faulty == "no-grant"
	if faulty == "default-first" && c.Default.GitHub != "" {
		e := c.AIs[ai]
		e.GitHub = ""
		c.AIs[ai] = e
	}
	var ch credentials.Choice
	if op == "github" {
		ch, err = c.ForGitHub(ai, admin, target, write)
		rec.target = "p"
	} else {
		ch, err = c.ForSSH(ai, admin, target)
	}
	switch {
	case err == nil:
		rec.outcome, rec.cred = "ran", ch.Name
	case errors.Is(err, credentials.ErrNoGrant):
		rec.outcome, rec.cred = "refused-grant", none
	case errors.Is(err, credentials.ErrNoCredential):
		rec.outcome, rec.cred = "refused-credential", none
		if faulty == "personal" {
			rec.outcome, rec.cred = "ran", "personal"
		}
	default:
		panic(err)
	}
	return rec
}

func str(v string) string { return fmt.Sprintf("%q", v) }

func set(xs []string) string {
	ys := append([]string{}, xs...)
	sort.Strings(ys)
	for i, y := range ys {
		ys[i] = str(y)
	}
	return "{" + strings.Join(ys, ", ") + "}"
}

func fun(m map[string]string) string {
	parts := []string{}
	for _, ai := range ais {
		parts = append(parts, str(ai)+" :> "+str(m[ai]))
	}
	return "(" + strings.Join(parts, " @@ ") + ")"
}

func repoGrant(level string) string {
	if level == unset {
		return str(unset)
	}
	return `("p" :> ` + str(level) + ")"
}

func hostGrant(hs []string) string {
	if hs == nil {
		return str(unset)
	}
	return set(hs)
}

func write(records []record) string {
	rows := []string{}
	for _, rec := range records {
		s := rec.s
		repos, hostsOf := []string{}, []string{}
		for _, ai := range ais {
			repos = append(repos, str(ai)+" :> "+repoGrant(s.ownRepos[ai]))
			hostsOf = append(hostsOf, str(ai)+" :> "+hostGrant(s.ownHosts[ai]))
		}
		val := str(rec.val)
		if strings.HasSuffix(rec.op, "-repos") {
			val = repoGrant(rec.val)
		}
		if strings.HasSuffix(rec.op, "-hosts") {
			if rec.val == unset {
				val = str(unset)
			} else {
				val = set(rec.hosts)
			}
		}
		rows = append(rows, fmt.Sprintf("[op |-> %s, ai |-> %s, target |-> %s, write |-> %t, val |-> %s, outcome |-> %s, "+
			"cred |-> %s, own |-> %s, dflt |-> %s, ownSSH |-> %s, dfltSSH |-> %s, ownRepos |-> (%s), dfltRepos |-> %s, "+
			"ownHosts |-> (%s), dfltHosts |-> %s]",
			str(rec.op), str(rec.ai), str(rec.target), rec.write, val, str(rec.outcome), str(rec.cred),
			fun(s.own), str(s.dflt), fun(s.ownSSH), str(s.dfltSSH), strings.Join(repos, " @@ "), repoGrant(s.dfltRepos),
			strings.Join(hostsOf, " @@ "), hostGrant(s.dfltHosts)))
	}
	return "------------------------- MODULE CredentialsTraceData -------------------------\n" +
		"\\* Written by tools/credentials/walk: a trace of the broker's decisions (credentials.ForGitHub, ForSSH) over\n" +
		"\\* edits of credentials.json, for CredentialsTrace.tla.\n" +
		"EXTENDS TLC\n" +
		"Trace == <<\n    " + strings.Join(rows, ",\n    ") + "\n>>\n" +
		"=============================================================================\n"
}
