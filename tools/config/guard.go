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

// guardCommit is one commit as git log prints it with guardFormat.
type guardCommit struct {
	sha, parents, authorName, authorMail, committerName, committerMail, body string
}

// guardFormat separates a commit's fields by 0x1f; git log -z ends each commit with a NUL. The body is last, so a
// 0x1f inside it stays in the body.
const guardFormat = "--format=%H%x1f%P%x1f%an%x1f%ae%x1f%cn%x1f%ce%x1f%B"

func parseLog(out string) ([]guardCommit, error) {
	var cs []guardCommit
	for rec := range strings.SplitSeq(out, "\x00") {
		rec = strings.TrimPrefix(rec, "\n")
		if rec == "" {
			continue
		}
		f := strings.SplitN(rec, "\x1f", 7)
		if len(f) != 7 {
			return nil, fmt.Errorf("git log printed a record of %d fields, want 7", len(f))
		}
		cs = append(cs, guardCommit{f[0], f[1], f[2], f[3], f[4], f[5], f[6]})
	}
	return cs, nil
}

// judge is the marker line that refuses c under r, or "" when c passes.
func (r guardRules) judge(c guardCommit) string {
	if !r.people[strings.ToLower(c.authorMail)] && !r.people[strings.ToLower(c.committerMail)] {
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

func readGuardLog(project string, revisions []string) ([]guardCommit, error) {
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	defer cancel()
	args := []string{"--no-replace-objects", "--no-pager", "-c", "core.fsmonitor=false", "-c", "core.hooksPath=/dev/null", "-c", "protocol.ext.allow=never", "-c", "diff.external=", "-c", "core.sshCommand=/usr/bin/false", "-C", project, "-c", "log.showSignature=false", "log", "--no-decorate", "--no-notes", "--no-show-signature", "-z", guardFormat}
	args = append(args, revisions...)
	args = append(args, "--")
	cmd := exec.CommandContext(ctx, "/usr/bin/git", args...)
	cmd.Env = []string{"PATH=/usr/bin:/bin", "GIT_CONFIG_NOSYSTEM=1", "GIT_CONFIG_GLOBAL=/dev/null", "GIT_TERMINAL_PROMPT=0", "GIT_NO_LAZY_FETCH=1", "GIT_ALLOW_PROTOCOL="}
	buf := new(guardLog)
	cmd.Stdout = buf
	if err := cmd.Run(); err != nil {
		return nil, fmt.Errorf("read commits in the bound project: %w", err)
	}
	return parseLog(buf.data.String())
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
