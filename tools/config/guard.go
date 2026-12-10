package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"syscall"
	"time"
)

// guardRules are the guarded addresses (lower case) and the AI markers (lower case) of a rules file.
type guardRules struct {
	people  map[string]bool
	markers []string
}

// parseRules reads a rules file's text: person and marker lines, comments and blank lines.
func parseRules(text string) (guardRules, error) {
	r := guardRules{people: map[string]bool{}}
	for i, line := range strings.Split(text, "\n") {
		line = strings.TrimSpace(line)
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		kind, value, _ := strings.Cut(line, " ")
		value = strings.ToLower(strings.TrimSpace(value))
		switch {
		case value == "":
			return r, fmt.Errorf("line %d: %s has no value", i+1, kind)
		case kind == "person":
			r.people[value] = true
		case kind == "marker":
			r.markers = append(r.markers, value)
		default:
			return r, fmt.Errorf("line %d: %q is neither person nor marker", i+1, kind)
		}
	}
	if len(r.people) == 0 || len(r.markers) == 0 {
		return r, fmt.Errorf("want at least one person and one marker line, have %d and %d", len(r.people), len(r.markers))
	}
	return r, nil
}

// guardCommit is one commit as its raw object names it: the identities' bytes as stored, never re-encoded.
type guardCommit struct {
	sha, parents, authorName, authorMail, committerName, committerMail, body string
	coauthors                                                                []string
}

// parseRawCommit reads a commit object's bytes as git cat-file prints them. git log's %ae and %B re-encode a commit
// from its encoding header to UTF-8 first, so a commit made under i18n.commitEncoding=IBM037 shows an empty %ae
// while its raw author line names the guarded address; read raw, the guard sees what GitHub and every ASCII reader
// see. A commit is refused, never passed, when its headers do not parse: no or more than one author, committer or
// encoding line, an ident not of the form "name <mail> seconds +zone", a NUL in the headers, or an encoding the guard
// cannot read as bytes (anything but UTF-8).
func parseRawCommit(sha string, raw []byte) (guardCommit, error) {
	c := guardCommit{sha: sha}
	head, body, _ := bytes.Cut(raw, []byte("\n\n"))
	c.body = string(body)
	if bytes.IndexByte(head, 0) >= 0 {
		return c, fmt.Errorf("commit %s has a NUL in its headers", sha)
	}
	var parents []string
	seen := map[string]int{}
	last := ""
	for line := range strings.SplitSeq(strings.TrimSuffix(string(head), "\n"), "\n") {
		if strings.HasPrefix(line, " ") {
			// A continuation (gpgsig, mergetag): only of a header the guard does not read.
			switch last {
			case "", "tree", "parent", "author", "committer", "encoding":
				return c, fmt.Errorf("commit %s has a continuation line after %q", sha, last)
			}
			continue
		}
		key, value, ok := strings.Cut(line, " ")
		if !ok || key == "" {
			return c, fmt.Errorf("commit %s has a header line without a value", sha)
		}
		last = key
		seen[key]++
		var err error
		switch key {
		case "parent":
			parents = append(parents, value)
		case "author":
			c.authorName, c.authorMail, err = parseIdent(value)
		case "committer":
			c.committerName, c.committerMail, err = parseIdent(value)
		case "encoding":
			if v := strings.ToLower(value); v != "utf-8" && v != "utf8" {
				err = fmt.Errorf("encoding %q, which the guard does not read", value)
			}
		}
		if err != nil {
			return c, fmt.Errorf("commit %s: %w", sha, err)
		}
	}
	for _, key := range []string{"tree", "author", "committer"} {
		if seen[key] != 1 {
			return c, fmt.Errorf("commit %s has %d %s lines, want 1", sha, seen[key], key)
		}
	}
	if seen["encoding"] > 1 {
		return c, fmt.Errorf("commit %s has %d encoding lines", sha, seen["encoding"])
	}
	c.parents = strings.Join(parents, " ")
	for line := range strings.SplitSeq(c.body, "\n") {
		key, value, ok := strings.Cut(strings.TrimSpace(line), ":")
		if !ok || !strings.EqualFold(strings.TrimSpace(key), "co-authored-by") {
			continue
		}
		if _, mail, err := parseIdent(strings.TrimSpace(value) + " 0 +0000"); err == nil {
			c.coauthors = append(c.coauthors, mail)
		} else if i, j := strings.IndexByte(value, '<'), strings.LastIndexByte(value, '>'); i >= 0 && j > i {
			// A trailer git would not accept as an ident still names whoever sits between its outer brackets.
			c.coauthors = append(c.coauthors, strings.TrimSpace(value[i+1:j]))
		}
	}
	return c, nil
}

// identRest is what follows the mail in an author or committer line: seconds since the epoch and the zone.
var identRest = regexp.MustCompile(`^> [0-9]+ [+-][0-9]{4}$`)

// parseIdent splits "name <mail> seconds +zone", with exactly one < and one >, as git fsck --strict wants it.
func parseIdent(v string) (name, mail string, err error) {
	lt, gt := strings.IndexByte(v, '<'), strings.IndexByte(v, '>')
	if lt < 0 || gt < lt || strings.Count(v, "<") != 1 || strings.Count(v, ">") != 1 || !identRest.MatchString(v[gt:]) {
		return "", "", errors.New("an ident that is not \"name <mail> seconds +zone\"")
	}
	return strings.TrimSpace(v[:lt]), v[lt+1 : gt], nil
}

// judge is the marker line that refuses c under r, or "" when c passes.
// The identities read are the author, the committer and every Co-authored-by trailer.
func (r guardRules) judge(c guardCommit) string {
	guarded := r.people[strings.ToLower(c.authorMail)] || r.people[strings.ToLower(c.committerMail)]
	for _, m := range c.coauthors {
		guarded = guarded || r.people[strings.ToLower(m)]
	}
	if !guarded {
		return ""
	}
	for line := range strings.SplitSeq(c.body, "\n") {
		low := strings.ToLower(line)
		for _, m := range r.markers {
			if strings.Contains(low, m) {
				return strings.TrimSpace(line)
			}
		}
	}
	return ""
}

// Accept explicit commits and ranges. The caller cannot add git flags or change directories.
var guardRevision = regexp.MustCompile(`^(HEAD|[a-fA-F0-9]{7,64})(\.\.(HEAD|[a-fA-F0-9]{7,64}))?$`)

type guardLog struct{ data bytes.Buffer }

func (b *guardLog) Write(p []byte) (int, error) {
	if len(p) > (4<<20)-b.data.Len() {
		return 0, errors.New("commit range exceeds 4 MiB; use a smaller range")
	}
	return b.data.Write(p)
}

func checkCommits(dir, project, rev string, out io.Writer) error {
	if !filepath.IsAbs(project) || !guardRevision.MatchString(rev) {
		return errors.New("commit guard needs the bound project and a commit or range")
	}
	rules, err := readGuardRules(filepath.Join(dir, "commit-guard"))
	if err != nil {
		return err
	}
	revisions := []string{rev}
	if !strings.Contains(rev, "..") {
		revisions = []string{"-1", rev}
	}
	commits, err := readGuardLog(project, revisions)
	if err != nil {
		return err
	}
	flagged := []string{}
	for _, commit := range commits {
		if rules.judge(commit) != "" {
			flagged = append(flagged, commit.sha)
		}
	}
	return json.NewEncoder(out).Encode(map[string]any{"ok": len(flagged) == 0, "checked": len(commits), "refused": flagged})
}

func readGuardRules(name string) (guardRules, error) {
	rulesFile, err := os.OpenFile(name, os.O_RDONLY|syscall.O_NOFOLLOW|syscall.O_NONBLOCK, 0)
	if err != nil {
		return guardRules{}, errors.New("install commit-guard rules in the fleet-config directory")
	}
	defer rulesFile.Close()
	info, err := rulesFile.Stat()
	if err != nil || !info.Mode().IsRegular() || info.Size() > 65536 || info.Mode().Perm()&0022 != 0 || info.Sys().(*syscall.Stat_t).Uid != uint32(os.Geteuid()) {
		return guardRules{}, errors.New("invalid commit-guard rules file")
	}
	raw, err := io.ReadAll(io.LimitReader(rulesFile, 65537))
	if err != nil || len(raw) > 65536 {
		return guardRules{}, errors.New("could not read commit-guard rules")
	}
	return parseRules(string(raw))
}

// guardGit runs git in project with nothing from this machine's config, bounded in time and output, stdin given.
func guardGit(ctx context.Context, project, stdin string, args ...string) ([]byte, error) {
	argv := append([]string{"--no-replace-objects", "--no-pager", "-C", project, "-c", "log.showSignature=false"}, args...)
	cmd := exec.CommandContext(ctx, "/usr/bin/git", argv...)
	cmd.Env = []string{"PATH=/usr/bin:/bin", "GIT_CONFIG_NOSYSTEM=1", "GIT_CONFIG_GLOBAL=/dev/null", "GIT_TERMINAL_PROMPT=0", "GIT_NO_LAZY_FETCH=1", "GIT_ALLOW_PROTOCOL="}
	cmd.Stdin = strings.NewReader(stdin)
	buf := new(guardLog)
	cmd.Stdout = buf
	if err := cmd.Run(); err != nil {
		return nil, fmt.Errorf("read commits in the bound project: %w", err)
	}
	return buf.data.Bytes(), nil
}

// readGuardLog lists the commits with plain git rev-list, reads each one's raw object through git cat-file --batch and
// parses its headers itself (parseRawCommit): no git formatting, so no re-encoding, sits between the object and the
// rule. The commits read must be as many as rev-list --count says, or the range is refused.
func readGuardLog(project string, revisions []string) ([]guardCommit, error) {
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	defer cancel()
	list, err := guardGit(ctx, project, "", append(append([]string{"rev-list"}, revisions...), "--")...)
	if err != nil {
		return nil, err
	}
	counted, err := guardGit(ctx, project, "", append(append([]string{"rev-list", "--count"}, revisions...), "--")...)
	if err != nil {
		return nil, err
	}
	shas := strings.Fields(string(list))
	for _, sha := range shas {
		if !gitObjectID.MatchString(sha) {
			return nil, errors.New("git rev-list printed a line that is not an object name")
		}
	}
	if len(shas) == 0 {
		if strings.TrimSpace(string(counted)) != "0" {
			return nil, fmt.Errorf("git rev-list listed no commits but counts %q", strings.TrimSpace(string(counted)))
		}
		return nil, nil
	}
	objects, err := guardGit(ctx, project, strings.Join(shas, "\n")+"\n", "cat-file", "--batch")
	if err != nil {
		return nil, err
	}
	commits, err := parseBatch(shas, objects)
	if err != nil {
		return nil, err
	}
	if want := strings.TrimSpace(string(counted)); want != fmt.Sprint(len(commits)) {
		return nil, fmt.Errorf("read %d commits but git rev-list --count says %s", len(commits), want)
	}
	return commits, nil
}

// parseBatch reads git cat-file --batch output for shas, in order: "<sha> commit <size>\n<bytes>\n" each.
func parseBatch(shas []string, out []byte) ([]guardCommit, error) {
	commits := make([]guardCommit, 0, len(shas))
	for _, sha := range shas {
		line, rest, ok := bytes.Cut(out, []byte("\n"))
		f := strings.Fields(string(line))
		if !ok || len(f) != 3 || f[0] != sha || f[1] != "commit" {
			return nil, fmt.Errorf("git cat-file did not print commit %s", sha)
		}
		size, err := strconv.Atoi(f[2])
		if err != nil || size < 0 || size >= len(rest) || rest[size] != '\n' {
			return nil, fmt.Errorf("git cat-file printed a bad size for commit %s", sha)
		}
		c, err := parseRawCommit(sha, rest[:size])
		if err != nil {
			return nil, err
		}
		commits = append(commits, c)
		out = rest[size+1:]
	}
	if len(out) != 0 {
		return nil, errors.New("git cat-file printed more than the commits asked for")
	}
	return commits, nil
}

// A git pre-push hook receives one proposed update per line on stdin.
var gitObjectID = regexp.MustCompile(`^([0-9a-f]{40}|[0-9a-f]{64})$`)

func checkPush(rulesPath string, updates io.Reader) error {
	rules, err := readGuardRules(rulesPath)
	if err != nil {
		return err
	}
	raw, err := io.ReadAll(io.LimitReader(updates, (1<<20)+1))
	if err != nil || len(raw) > 1<<20 {
		return errors.New("could not read bounded pre-push updates")
	}
	var tips, exclusions []string
	for line := range strings.SplitSeq(string(raw), "\n") {
		if line == "" {
			continue
		}
		fields := strings.Fields(line)
		if len(fields) != 4 || !gitObjectID.MatchString(fields[1]) || !gitObjectID.MatchString(fields[3]) {
			return errors.New("invalid pre-push update")
		}
		if strings.Trim(fields[1], "0") == "" {
			continue
		}
		tips = append(tips, fields[1])
		if strings.Trim(fields[3], "0") != "" {
			exclusions = append(exclusions, "^"+fields[3])
		}
	}
	if len(tips) == 0 {
		return nil
	}
	revs := append([]string{"--ignore-missing"}, tips...)
	revs = append(revs, exclusions...)
	commits, err := readGuardLog(".", append(revs, "--not", "--remotes"))
	if err != nil {
		return err
	}
	for _, c := range commits {
		if rules.judge(c) != "" {
			return fmt.Errorf("nexus refused commit %s under a guarded identity", c.sha)
		}
	}
	return nil
}
