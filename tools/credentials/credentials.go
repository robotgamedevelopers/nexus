// Package credentials is the one place Nexus chooses which GitHub login and which ssh key an AI's work runs on, and
// which repositories and hosts that AI may reach. Its input is one file the person keeps, nexus-config/credentials.json
// in the server directory; the broker (nexus-secrets, the helper behind nexus_github, nexus_ssh and git-connect) reads
// it at every call and nothing else chooses a credential. An entry names a nova-secrets key, never a value.
//
// There are two levels and no third: the default, for every AI, and an AI's own entry, which overrides it. A GitHub
// login is the AI's own, else the default's, else the call is refused, naming what to add; an ssh identity is the
// first of the AI's own that reaches the host, else the first of the default's, else refused. Nothing ever falls back
// to the person's own gh login or ssh keys. Grants follow the same two levels: an AI's own repos (or hosts) replace
// the default's; the admin AI (ais.json, as the server decides it) may reach every repository and host, still on the
// credential this file resolves.
//
// models/Credentials.tla is the model of Resolve and the grant check; walk/ is the walk its trace check runs.
package credentials

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"path"
	"regexp"
	"slices"
	"sort"
	"strings"
)

// File is the configuration's name under the server's nexus-config/.
const File = "credentials.json"

// Login is a GitHub account and the nova-secrets key that holds its token.
type Login struct {
	Account string `json:"account"`
	Secret  string `json:"secret"`
}

// Identity is an ssh key (the nova-secrets key that holds its private half), the user it logs in as, and the hosts
// it is for (exact names or path.Match patterns, as "*.tailbd3740.ts.net").
type Identity struct {
	Secret string   `json:"secret"`
	User   string   `json:"user"`
	Hosts  []string `json:"hosts"`
}

// Entry is one level: the default, or one AI's own. An absent field is not set at that level; for repos and hosts,
// an empty one present ({} or []) is set, to nothing.
type Entry struct {
	GitHub string            `json:"github,omitempty"`
	SSH    []string          `json:"ssh,omitempty"`
	Repos  map[string]string `json:"repos,omitempty"`
	Hosts  []string          `json:"hosts,omitempty"`
}

// Config is credentials.json.
type Config struct {
	Logins     map[string]Login    `json:"logins"`
	Identities map[string]Identity `json:"identities"`
	Default    Entry               `json:"default"`
	AIs        map[string]Entry    `json:"ais"`
}

var (
	name       = regexp.MustCompile(`^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$`)
	secretName = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_]{0,127}$`)
	account    = regexp.MustCompile(`^[A-Za-z0-9](?:[A-Za-z0-9-]{0,38})$`)
	user       = regexp.MustCompile(`^[a-z_][a-z0-9_-]{0,31}$`)
	repoPat    = regexp.MustCompile(`^(\*|[A-Za-z0-9][A-Za-z0-9-]{0,38}/(\*|[A-Za-z0-9._-]{1,100}))$`)
	hostPat    = regexp.MustCompile(`^[A-Za-z0-9*?.\-\[\]]{1,253}$`)
	repoName   = regexp.MustCompile(`^[A-Za-z0-9][A-Za-z0-9-]{0,38}/[A-Za-z0-9._-]{1,100}$`)
	hostName   = regexp.MustCompile(`^[A-Za-z0-9][A-Za-z0-9.-]{0,252}$`)
)

// Parse reads credentials.json strictly: an unknown field, a login or identity an entry names that the file does not
// define, or a malformed name is an error naming the place, so a typo is refused when the file is read and never
// resolves to something else.
func Parse(raw []byte) (Config, error) {
	var c Config
	d := json.NewDecoder(bytes.NewReader(raw))
	d.DisallowUnknownFields()
	if err := d.Decode(&c); err != nil {
		return c, fmt.Errorf("%s: %v", File, err)
	}
	if d.More() {
		return c, fmt.Errorf("%s: more than one JSON value", File)
	}
	for n, l := range c.Logins {
		if !name.MatchString(n) || !account.MatchString(l.Account) || !secretName.MatchString(l.Secret) {
			return c, fmt.Errorf("%s: logins.%s needs a name, \"account\" (the GitHub login) and \"secret\" (a nova-secrets key name)", File, n)
		}
	}
	for n, id := range c.Identities {
		if !name.MatchString(n) || !secretName.MatchString(id.Secret) || !user.MatchString(id.User) || len(id.Hosts) == 0 {
			return c, fmt.Errorf("%s: identities.%s needs a name, \"secret\" (a nova-secrets key name), \"user\" and \"hosts\"", File, n)
		}
		for _, h := range id.Hosts {
			if !validHost(h) {
				return c, fmt.Errorf("%s: identities.%s: %q is not a host name or pattern", File, n, h)
			}
		}
	}
	if err := c.check("default", c.Default); err != nil {
		return c, err
	}
	for ai, e := range c.AIs {
		if !name.MatchString(ai) {
			return c, fmt.Errorf("%s: ais: %q is not an AI's name", File, ai)
		}
		if err := c.check("ais."+ai, e); err != nil {
			return c, err
		}
	}
	return c, nil
}

func validHost(h string) bool {
	_, err := path.Match(h, "")
	return hostPat.MatchString(h) && err == nil
}

func (c Config) check(where string, e Entry) error {
	if _, ok := c.Logins[e.GitHub]; e.GitHub != "" && !ok {
		return fmt.Errorf("%s: %s.github names %q, which logins does not define", File, where, e.GitHub)
	}
	for _, s := range e.SSH {
		if _, ok := c.Identities[s]; !ok {
			return fmt.Errorf("%s: %s.ssh names %q, which identities does not define", File, where, s)
		}
	}
	for r, level := range e.Repos {
		if !repoPat.MatchString(r) || level != "read" && level != "write" {
			return fmt.Errorf("%s: %s.repos: %q: %q; a repository is owner/name, owner/* or *, and its level read or write", File, where, r, level)
		}
	}
	for _, h := range e.Hosts {
		if !validHost(h) {
			return fmt.Errorf("%s: %s.hosts: %q is not a host name or pattern", File, where, h)
		}
	}
	return nil
}

// Choice is a resolved credential: its entry's name, the account (a login) or user (an identity), the nova-secrets
// key that holds it, and the level it came from ("ai" or "default"). It carries no value.
type Choice struct {
	Kind    string // "github" or "ssh"
	Name    string
	Account string
	Secret  string
	From    string
}

// String is the credential as the broker's log line and show print it: names only.
func (ch Choice) String() string {
	if ch.Kind == "ssh" {
		return fmt.Sprintf("ssh=%s user=%s key=%s from=%s", ch.Name, ch.Account, ch.Secret, ch.From)
	}
	return fmt.Sprintf("github=%s account=%s key=%s from=%s", ch.Name, ch.Account, ch.Secret, ch.From)
}

// ErrRefused marks every refusal of this package; ErrNoGrant and ErrNoCredential say which kind it is (the model's
// refused-grant and refused-credential).
var (
	ErrRefused      = errors.New("CREDENTIALS REFUSED")
	ErrNoGrant      = errors.New("no grant")
	ErrNoCredential = errors.New("no credential")
)

type refusal struct {
	kind error
	msg  string
}

func (r refusal) Error() string { return ErrRefused.Error() + ": " + r.msg }

func (r refusal) Is(target error) bool { return target == ErrRefused || target == r.kind }

func noGrant(format string, a ...any) error { return refusal{ErrNoGrant, fmt.Sprintf(format, a...)} }

func noCredential(format string, a ...any) error {
	return refusal{ErrNoCredential, fmt.Sprintf(format, a...)}
}

// GitHub is the login ai's GitHub work runs on: its own, else the default's, else a refusal naming what to add.
func (c Config) GitHub(ai string) (Choice, error) {
	pick := func(n, from string) Choice {
		l := c.Logins[n]
		return Choice{"github", n, l.Account, l.Secret, from}
	}
	if e, ok := c.AIs[ai]; ok && e.GitHub != "" {
		return pick(e.GitHub, "ai"), nil
	}
	if c.Default.GitHub != "" {
		return pick(c.Default.GitHub, "default"), nil
	}
	return Choice{}, noCredential("no GitHub login for %s: set ais.%s.github or default.github in nexus-config/%s", ai, ai, File)
}

// SSH is the identity ai's ssh to host runs on: the first of its own that is for host, else the first of the
// default's, else a refusal naming what to add.
func (c Config) SSH(ai, host string) (Choice, error) {
	if !hostName.MatchString(host) {
		return Choice{}, noGrant("%q is not a host name", host)
	}
	first := func(names []string, from string) (Choice, bool) {
		for _, n := range names {
			id := c.Identities[n]
			if hostMatches(id.Hosts, host) {
				return Choice{"ssh", n, id.User, id.Secret, from}, true
			}
		}
		return Choice{}, false
	}
	if ch, ok := first(c.AIs[ai].SSH, "ai"); ok {
		return ch, nil
	}
	if ch, ok := first(c.Default.SSH, "default"); ok {
		return ch, nil
	}
	return Choice{}, noCredential("no ssh identity for %s is for %s: name one whose hosts match in ais.%s.ssh or default.ssh in nexus-config/%s", ai, host, ai, File)
}

func hostMatches(patterns []string, host string) bool {
	return slices.ContainsFunc(patterns, func(p string) bool { ok, _ := path.Match(p, host); return ok })
}

// repos and hosts are ai's grants: its own when its entry sets them, else the default's (nil when neither does).
func (c Config) repos(ai string) (map[string]string, string) {
	if e, ok := c.AIs[ai]; ok && e.Repos != nil {
		return e.Repos, "ais." + ai + ".repos"
	}
	return c.Default.Repos, "default.repos"
}

func (c Config) hosts(ai string) ([]string, string) {
	if e, ok := c.AIs[ai]; ok && e.Hosts != nil {
		return e.Hosts, "ais." + ai + ".hosts"
	}
	return c.Default.Hosts, "default.hosts"
}

// Level is what ai may do in repo: "write", "read" or "" (nothing). The admin AI may write every repository; any
// other AI holds the highest level among its grants' patterns that match (owner/name, owner/*, *).
func (c Config) Level(ai string, admin bool, repo string) string {
	if admin {
		return "write"
	}
	grants, _ := c.repos(ai)
	owner, _, _ := strings.Cut(repo, "/")
	level := ""
	for _, p := range []string{repo, owner + "/*", "*"} {
		switch grants[p] {
		case "write":
			return "write"
		case "read":
			level = "read"
		}
	}
	return level
}

// Repo is nil when ai may read repo (or write it, when write), else the refusal naming the grant to add.
func (c Config) Repo(ai string, admin bool, repo string, write bool) error {
	if !repoName.MatchString(repo) {
		return noGrant("%q is not a repository (owner/name)", repo)
	}
	level := c.Level(ai, admin, repo)
	if level == "write" || level == "read" && !write {
		return nil
	}
	_, where := c.repos(ai)
	want := "read"
	if write {
		want = "write"
	}
	return noGrant("%s may not %s %s: grant it in %s in nexus-config/%s", ai, want, repo, where, File)
}

// Host is nil when ai may reach host, else the refusal naming the grant to add. The admin AI may reach every host.
func (c Config) Host(ai string, admin bool, host string) error {
	if !hostName.MatchString(host) {
		return noGrant("%q is not a host name", host)
	}
	grants, where := c.hosts(ai)
	if admin || hostMatches(grants, host) {
		return nil
	}
	return noGrant("%s may not reach %s: grant it in %s in nexus-config/%s", ai, host, where, File)
}

// ForGitHub is the broker's decision for a GitHub call of ai's on repo: the grant first, so an AI without it learns
// nothing of the logins, then the login. models/Credentials.tla GitHubCall.
func (c Config) ForGitHub(ai string, admin bool, repo string, write bool) (Choice, error) {
	if err := c.Repo(ai, admin, repo, write); err != nil {
		return Choice{}, err
	}
	return c.GitHub(ai)
}

// ForSSH is the broker's decision for an ssh call of ai's to host: the grant, then the identity.
// models/Credentials.tla SSHCall.
func (c Config) ForSSH(ai string, admin bool, host string) (Choice, error) {
	if err := c.Host(ai, admin, host); err != nil {
		return Choice{}, err
	}
	return c.SSH(ai, host)
}

// Show is what the configuration gives each AI, by name only: its GitHub login, its ssh identities, its repositories
// and its hosts, each with the level it came from. ais is every AI the server knows (ais.json) and whether it is the
// admin; an AI the file names that the server does not know is shown too, marked so.
func (c Config) Show(ais map[string]bool) string {
	names := []string{}
	for ai := range ais {
		names = append(names, ai)
	}
	for ai := range c.AIs {
		if _, ok := ais[ai]; !ok {
			names = append(names, ai)
		}
	}
	sort.Strings(names)
	var b strings.Builder
	for _, ai := range names {
		admin, known := ais[ai]
		fmt.Fprintf(&b, "%s", ai)
		if admin {
			b.WriteString(" (admin)")
		}
		if !known {
			b.WriteString(" (not in ais.json)")
		}
		b.WriteString("\n")
		if ch, err := c.GitHub(ai); err == nil {
			fmt.Fprintf(&b, "  %s\n", ch)
		} else {
			fmt.Fprintf(&b, "  github: %v\n", err)
		}
		ids, from := c.AIs[ai].SSH, "ai"
		seen := map[string]bool{}
		for _, level := range [][]string{ids, c.Default.SSH} {
			for _, n := range level {
				if !seen[n] {
					seen[n] = true
					id := c.Identities[n]
					fmt.Fprintf(&b, "  ssh=%s user=%s key=%s from=%s for %s\n", n, id.User, id.Secret, from, strings.Join(id.Hosts, " "))
				}
			}
			from = "default"
		}
		if len(seen) == 0 {
			fmt.Fprintf(&b, "  ssh: no identity: name one in ais.%s.ssh or default.ssh\n", ai)
		}
		if admin {
			b.WriteString("  repos: every repository, write (admin)\n  hosts: every host (admin)\n")
			continue
		}
		grants, where := c.repos(ai)
		if len(grants) == 0 {
			fmt.Fprintf(&b, "  repos: none (%s)\n", where)
		} else {
			keys := []string{}
			for r, l := range grants {
				keys = append(keys, r+" "+l)
			}
			sort.Strings(keys)
			fmt.Fprintf(&b, "  repos: %s (%s)\n", strings.Join(keys, ", "), where)
		}
		hosts, where := c.hosts(ai)
		if len(hosts) == 0 {
			fmt.Fprintf(&b, "  hosts: none (%s)\n", where)
		} else {
			fmt.Fprintf(&b, "  hosts: %s (%s)\n", strings.Join(hosts, " "), where)
		}
	}
	return b.String()
}
