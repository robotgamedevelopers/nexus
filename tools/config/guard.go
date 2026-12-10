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

// Accept explicit commits and ranges. The caller cannot add git flags or change directories.
var guardRevision = regexp.MustCompile(`^(HEAD|[a-fA-F0-9]{7,64})(\.\.(HEAD|[a-fA-F0-9]{7,64}))?$`)

type guardLog struct{ data bytes.Buffer }

func (b *guardLog) Write(p []byte) (int, error) {
	if len(p) > (64<<20)-b.data.Len() {
		return 0, errors.New("commit list exceeds 64 MiB; use a smaller range")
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
	flagged := []string{}
	checked, err := readGuardLog(project, revisions, "", rules, func(c guardCommit) error {
		if rules.judge(c).refused() {
			flagged = append(flagged, c.sha)
		}
		return nil
	})
	if err != nil {
		return err
	}
	return json.NewEncoder(out).Encode(map[string]any{"ok": len(flagged) == 0, "checked": checked, "refused": flagged})
}

func readGuardRules(name string) (guardRules, error) {
	rulesFile, err := os.OpenFile(name, os.O_RDONLY|syscall.O_NOFOLLOW|syscall.O_NONBLOCK, 0)
	if err != nil {
		return guardRules{}, errors.New("install commit-guard rules in the fleet-config directory")
	}
	defer rulesFile.Close()
	info, err := rulesFile.Stat()
	if err != nil || !info.Mode().IsRegular() || info.Size() > 65536 || info.Mode().Perm()&0022 != 0 || !rulesOwner(info.Sys().(*syscall.Stat_t).Uid, uint32(os.Geteuid())) {
		return guardRules{}, errors.New("invalid commit-guard rules file")
	}
	raw, err := io.ReadAll(io.LimitReader(rulesFile, 65537))
	if err != nil || len(raw) > 65536 {
		return guardRules{}, errors.New("could not read commit-guard rules")
	}
	return parseRules(string(raw))
}

// rulesOwner says a rules file owned by uid may be read by a guard running as euid: root's (the push-guard play
// writes it so, where a login cannot change it), or the login's own where no root is to be had.
func rulesOwner(uid, euid uint32) bool { return uid == 0 || uid == euid }

// guardGitCmd is git in project with nothing from this machine's config.
func guardGitCmd(ctx context.Context, project string, args ...string) *exec.Cmd {
	argv := append([]string{"--no-replace-objects", "--no-pager", "-C", project, "-c", "log.showSignature=false"}, args...)
	cmd := exec.CommandContext(ctx, "/usr/bin/git", argv...)
	cmd.Env = []string{"PATH=/usr/bin:/bin", "GIT_CONFIG_NOSYSTEM=1", "GIT_CONFIG_GLOBAL=/dev/null", "GIT_TERMINAL_PROMPT=0", "GIT_NO_LAZY_FETCH=1", "GIT_ALLOW_PROTOCOL="}
	return cmd
}

// guardGit runs git in project to its end with stdin, its output bounded by guardLog.
func guardGit(ctx context.Context, project, stdin string, args ...string) (string, error) {
	cmd := guardGitCmd(ctx, project, args...)
	buf := new(guardLog)
	cmd.Stdin, cmd.Stdout = strings.NewReader(stdin), buf
	if err := cmd.Run(); err != nil {
		return "", fmt.Errorf("read commits in the bound project: %w", err)
	}
	return buf.data.String(), nil
}

// guardTimeout bounds one guard's whole read of a range.
const guardTimeout = 60 * time.Second

// readGuardLog lists the commits with plain git rev-list, and those of them that change a .mailmap with rev-list
// --full-history over mailmapPathspec, streams each one's raw object out of git cat-file --batch
// and parses its headers itself (readBatch, parseRawCommit): no git formatting, so no re-encoding, sits between the
// object and the rule, and no cap but maxGuardObject on one commit bounds a range. A commit that does not parse
// refuses the range; so do commits read that are not as many as rev-list --count says. Each commit read goes to each;
// those whose tree the rules need (needsTree) wait until git has read their trees (settleTrees). revIn is rev-list's
// stdin, for revisions that hold --stdin. It returns how many were read.
func readGuardLog(project string, revisions []string, revIn string, rules guardRules, each func(guardCommit) error) (int, error) {
	ctx, cancel := context.WithTimeout(context.Background(), guardTimeout)
	defer cancel()
	list, err := guardGit(ctx, project, revIn, append(append([]string{"rev-list"}, revisions...), "--")...)
	if err != nil {
		return 0, err
	}
	counted, err := guardGit(ctx, project, revIn, append(append([]string{"rev-list", "--count"}, revisions...), "--")...)
	if err != nil {
		return 0, err
	}
	mailmaps, err := guardGit(ctx, project, revIn, append(append([]string{"rev-list", "--full-history"}, revisions...), "--", mailmapPathspec)...)
	if err != nil {
		return 0, err
	}
	mailmap := map[string]bool{}
	for _, sha := range strings.Fields(mailmaps) {
		mailmap[sha] = true
	}
	shas := strings.Fields(list)
	for _, sha := range shas {
		if !gitObjectID.MatchString(sha) {
			return 0, errors.New("git rev-list printed a line that is not an object name")
		}
	}
	n := 0
	var pending []guardCommit
	if len(shas) > 0 {
		cmd := guardGitCmd(ctx, project, "cat-file", "--batch")
		cmd.Stdin = strings.NewReader(strings.Join(shas, "\n") + "\n")
		out, err := cmd.StdoutPipe()
		if err != nil {
			return 0, err
		}
		if err := cmd.Start(); err != nil {
			return 0, fmt.Errorf("read commits in the bound project: %w", err)
		}
		n, err = readBatch(out, shas, func(c guardCommit, perr error) error {
			if perr != nil {
				return perr
			}
			c.mailmap = mailmap[c.sha]
			if rules.needsTree(c) {
				pending = append(pending, c)
				return nil
			}
			return each(c)
		})
		if err != nil {
			cancel()
			_ = cmd.Wait() // ignored: the read already failed, and says why
			return n, err
		}
		if err := cmd.Wait(); err != nil {
			return n, fmt.Errorf("read commits in the bound project: %w", err)
		}
	}
	if want := strings.TrimSpace(counted); want != fmt.Sprint(n) {
		return n, fmt.Errorf("read %d commits but git rev-list --count says %s", n, want)
	}
	if len(pending) == 0 {
		return n, nil
	}
	if err := settleTrees(pending, func(args []string, in string) (string, error) {
		return guardGit(ctx, project, in, args...)
	}); err != nil {
		return n, err
	}
	for _, c := range pending {
		if err := each(c); err != nil {
			return n, err
		}
	}
	return n, nil
}

// lsRemote is what the remote at url says it has (remoteHas), asked with the hook's own environment, as the push
// itself reaches the remote; an answer that cannot be had or read refuses the push.
func lsRemote(url string) ([]string, error) {
	ctx, cancel := context.WithTimeout(context.Background(), guardTimeout)
	defer cancel()
	cmd := exec.CommandContext(ctx, "/usr/bin/git", "ls-remote", "--", url)
	buf := new(guardLog)
	cmd.Stdout = buf
	if err := cmd.Run(); err != nil {
		return nil, fmt.Errorf("ask the remote what it has (git ls-remote %s): %w", url, err)
	}
	return remoteHas(buf.data.String())
}

// A git pre-push hook receives one proposed update per line on stdin.
var gitObjectID = regexp.MustCompile(`^([0-9a-f]{40}|[0-9a-f]{64})$`)

// checkPush is the pre-push hook: it refuses the push when a commit it sends is refused. What it sends is each pushed
// tip less what the remote itself says it has: each update's old object, and every object git ls-remote of remote (the
// hook's URL) lists. The login's own refs/remotes are never trusted: it can write them (git update-ref), and a fetch
// from a sibling clone fills them with commits no remote has.
func checkPush(rulesPath, remote string, updates io.Reader) error {
	if remote == "" {
		return errors.New("nexus pre-push needs the hook's remote (pre-push RULES REMOTE [URL]); run the push-guard play again")
	}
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
			exclusions = append(exclusions, fields[3])
		}
	}
	if len(tips) == 0 {
		return nil
	}
	have, err := lsRemote(remote)
	if err != nil {
		return err
	}
	var in strings.Builder
	for _, sha := range append(exclusions, have...) {
		in.WriteString("^" + sha + "\n")
	}
	_, err = readGuardLog(".", append([]string{"--ignore-missing", "--stdin"}, tips...), in.String(), rules, func(c guardCommit) error {
		switch g := rules.judge(c); g.rule {
		case "":
		case "seat":
			return fmt.Errorf("nexus refused commit %s: <%s> is not the seat's own address (seat rule)", c.sha, g.mail)
		case "mailmap":
			return fmt.Errorf("nexus refused commit %s: it adds, changes or removes a .mailmap (mailmap rule)", c.sha)
		case "mailmap-kind":
			return fmt.Errorf("nexus refused commit %s: its tree holds a .mailmap that is not a regular file (mailmap-kind rule)", c.sha)
		default:
			return fmt.Errorf("nexus refused commit %s under a guarded identity (%s rule)", c.sha, g.rule)
		}
		return nil
	})
	return err
}
