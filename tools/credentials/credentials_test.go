package credentials

import (
	"errors"
	"strings"
	"testing"
)

const sample = `{
  "logins": {
    "rowan-claude": {"account": "rowan-claude", "secret": "ROWAN_GH_TOKEN"},
    "stella-bot": {"account": "stella-bot", "secret": "STELLA_GH_TOKEN"}
  },
  "identities": {
    "fleet": {"secret": "NEXUS_FLEET_SSH_KEY", "user": "nova", "hosts": ["*.tailbd3740.ts.net", "hetzner2", "intel"]},
    "bench": {"secret": "STELLA_BENCH_KEY", "user": "nova", "hosts": ["hetzner2"]}
  },
  "default": {"github": "rowan-claude", "ssh": ["fleet"], "repos": {"robotgamedevelopers/*": "read"}, "hosts": ["hetzner2"]},
  "ais": {
    "stella": {"github": "stella-bot", "ssh": ["bench"], "repos": {"robotgamedevelopers/nexus": "write"}, "hosts": ["hetzner2", "intel"]},
    "emma": {"repos": {}},
    "johnny": {"hosts": []}
  }
}`

func parse(t *testing.T, raw string) Config {
	t.Helper()
	c, err := Parse([]byte(raw))
	if err != nil {
		t.Fatal(err)
	}
	return c
}

func TestGitHubIsTheAIsOwnThenTheDefaultThenRefused(t *testing.T) {
	c := parse(t, sample)
	if ch, err := c.GitHub("stella"); err != nil || ch.Name != "stella-bot" || ch.From != "ai" || ch.Secret != "STELLA_GH_TOKEN" {
		t.Fatalf("stella: %+v %v", ch, err)
	}
	// Several AIs share the default; an AI with no entry at all is on it too.
	for _, ai := range []string{"emma", "aurora"} {
		if ch, err := c.GitHub(ai); err != nil || ch.Name != "rowan-claude" || ch.Account != "rowan-claude" || ch.From != "default" {
			t.Fatalf("%s: %+v %v", ai, ch, err)
		}
	}
	c.Default.GitHub = ""
	_, err := c.GitHub("emma")
	if !errors.Is(err, ErrRefused) || !strings.Contains(err.Error(), "set ais.emma.github or default.github") {
		t.Fatalf("no login must be a loud refusal naming the fix, got %v", err)
	}
	// Stella keeps her own when the default is gone: never another AI's.
	if ch, err := c.GitHub("stella"); err != nil || ch.Name != "stella-bot" {
		t.Fatalf("stella without a default: %+v %v", ch, err)
	}
}

func TestEmptyConfigurationRefusesEverythingAndFallsBackToNothing(t *testing.T) {
	c := parse(t, `{}`)
	if _, err := c.GitHub("rowan"); !errors.Is(err, ErrRefused) {
		t.Fatalf("an empty file must refuse, never use the person's own gh login: %v", err)
	}
	if _, err := c.SSH("rowan", "hetzner2"); !errors.Is(err, ErrRefused) {
		t.Fatalf("an empty file must refuse, never use the person's own ssh keys: %v", err)
	}
	// The admin may reach everything, but still only on a configured credential.
	if err := c.Repo("rowan", true, "robotgamedevelopers/nexus", true); err != nil {
		t.Fatal(err)
	}
	if err := c.Repo("stella", false, "robotgamedevelopers/nexus", false); !errors.Is(err, ErrRefused) {
		t.Fatalf("no grant must refuse: %v", err)
	}
}

func TestSSHIsTheFirstOwnIdentityForTheHostThenTheDefaults(t *testing.T) {
	c := parse(t, sample)
	cases := []struct{ ai, host, want, from string }{
		{"stella", "hetzner2", "bench", "ai"},                       // her own is for it
		{"stella", "intel", "fleet", "default"},                     // her own is not: the default's
		{"stella", "captain.tailbd3740.ts.net", "fleet", "default"}, // a pattern
		{"emma", "hetzner2", "fleet", "default"},
	}
	for _, k := range cases {
		ch, err := c.SSH(k.ai, k.host)
		if err != nil || ch.Name != k.want || ch.From != k.from || ch.Account != "nova" {
			t.Fatalf("%s -> %s: %+v %v", k.ai, k.host, ch, err)
		}
	}
	if _, err := c.SSH("emma", "github.com"); !errors.Is(err, ErrRefused) || !strings.Contains(err.Error(), "ais.emma.ssh or default.ssh") {
		t.Fatalf("a host no identity is for must be refused: %v", err)
	}
	if _, err := c.SSH("emma", "-oProxyCommand=x"); !errors.Is(err, ErrRefused) {
		t.Fatalf("an option as a host must be refused: %v", err)
	}
}

func TestGrantsAreTheAIsOwnElseTheDefaultsAndAdminIsAll(t *testing.T) {
	c := parse(t, sample)
	checks := []struct {
		ai     string
		admin  bool
		repo   string
		write  bool
		allows bool
	}{
		{"stella", false, "robotgamedevelopers/nexus", true, true},
		{"stella", false, "robotgamedevelopers/fixed", false, false}, // her own replace the default's read of the org
		{"aurora", false, "robotgamedevelopers/fixed", false, true},  // the default's
		{"aurora", false, "robotgamedevelopers/fixed", true, false},
		{"aurora", false, "mas-bandwidth/rowan-new", false, false},
		{"emma", false, "robotgamedevelopers/nexus", false, false}, // her own {} grants nothing
		{"rowan", true, "mas-bandwidth/anything", true, true},
	}
	for _, k := range checks {
		err := c.Repo(k.ai, k.admin, k.repo, k.write)
		if (err == nil) != k.allows {
			t.Fatalf("%s %s write=%v: %v", k.ai, k.repo, k.write, err)
		}
		if err != nil && !strings.Contains(err.Error(), "grant it in") {
			t.Fatalf("a refusal names the grant to add: %v", err)
		}
	}
	hosts := []struct {
		ai     string
		admin  bool
		host   string
		allows bool
	}{
		{"stella", false, "intel", true},
		{"aurora", false, "hetzner2", true},
		{"aurora", false, "intel", false},
		{"johnny", false, "hetzner2", false}, // his own [] reaches nothing
		{"rowan", true, "anything", true},
	}
	for _, k := range hosts {
		if err := c.Host(k.ai, k.admin, k.host); (err == nil) != k.allows {
			t.Fatalf("%s %s: %v", k.ai, k.host, err)
		}
	}
}

func TestParseRefusesATypoRatherThanResolvingAroundIt(t *testing.T) {
	bad := map[string]string{
		"unknown login":    `{"logins": {}, "default": {"github": "rowan-claud"}}`,
		"unknown identity": `{"default": {"ssh": ["flet"]}}`,
		"unknown field":    `{"default": {"gh": "x"}}`,
		"a value as key":   `{"logins": {"x": {"account": "x", "secret": "ghp_abc-def"}}}`,
		"level":            `{"default": {"repos": {"a/b": "admin"}}}`,
		"repo pattern":     `{"default": {"repos": {"a/b/c": "read"}}}`,
		"no hosts":         `{"identities": {"x": {"secret": "K", "user": "nova", "hosts": []}}}`,
		"per-repo login":   `{"default": {"github": {"robotgamedevelopers": "x"}}}`,
		"two values":       `{} {}`,
	}
	for what, raw := range bad {
		if _, err := Parse([]byte(raw)); err == nil {
			t.Fatalf("%s: parsed %s", what, raw)
		}
	}
}

func TestShowPrintsNamesNeverValues(t *testing.T) {
	c := parse(t, sample)
	out := c.Show(map[string]bool{"rowan": true, "stella": false, "emma": false, "aurora": false})
	for _, want := range []string{
		"rowan (admin)\n  github=rowan-claude account=rowan-claude key=ROWAN_GH_TOKEN from=default\n",
		"stella\n  github=stella-bot account=stella-bot key=STELLA_GH_TOKEN from=ai\n  ssh=bench user=nova key=STELLA_BENCH_KEY from=ai for hetzner2\n  ssh=fleet",
		"  repos: robotgamedevelopers/nexus write (ais.stella.repos)\n",
		"emma\n", "  repos: none (ais.emma.repos)\n",
		"johnny (not in ais.json)\n",
		"aurora\n", "  repos: robotgamedevelopers/* read (default.repos)\n",
	} {
		if !strings.Contains(out, want) {
			t.Fatalf("show lacks %q:\n%s", want, out)
		}
	}
	c.Default.GitHub = ""
	if out := c.Show(map[string]bool{"emma": false}); !strings.Contains(out, "github: CREDENTIALS REFUSED: no GitHub login for emma") {
		t.Fatalf("show names a missing login:\n%s", out)
	}
}
