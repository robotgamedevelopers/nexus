package main

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"time"
)

// Actions has just the four operations the scheduler needs. The host comes
// from the operator's reviewed inventory, never from a repository or API link.
type Actions struct {
	request func(context.Context, string, string, string, []byte) ([]byte, error)
}

// Only failures known to precede the POST can safely release a dispatch claim.
var errNotSubmitted = errors.New("nightly dispatch not submitted")

func NewActions(stateDir string) *Actions {
	client := &http.Client{Timeout: 30 * time.Second, CheckRedirect: func(*http.Request, []*http.Request) error {
		return http.ErrUseLastResponse
	}}
	return &Actions{request: func(ctx context.Context, host, method, path string, body []byte) ([]byte, error) {
		if host == "github.com" {
			args := []string{"api", "--hostname", host, "--method", method, "-H", "X-GitHub-Api-Version: 2026-03-10"}
			if len(body) > 0 {
				args = append(args, "--input", "-")
			}
			cmd := exec.CommandContext(ctx, "gh", append(args, path)...)
			cmd.Stdin = bytes.NewReader(body)
			out, err := cmd.Output()
			if err != nil {
				// Neither gh stderr nor remote error bodies belong in state.
				return nil, fmt.Errorf("GitHub %s failed, check gh access and Actions permissions", method)
			}
			return out, nil
		}
		if host == "" || strings.ContainsAny(host, "/:@?#\\") || filepath.Base(host) != host {
			return nil, errors.New("invalid Forgejo host")
		}
		req, err := http.NewRequestWithContext(ctx, method, "https://"+host+"/api/v1"+path, bytes.NewReader(body))
		if err != nil || req.URL.Host != host {
			return nil, errors.New("invalid Forgejo API address")
		}
		token, err := forgejoToken(filepath.Join(stateDir, host+".token"))
		if err != nil {
			if method == "POST" && strings.HasSuffix(path, "/dispatches") {
				return nil, fmt.Errorf("%w: %w", errNotSubmitted, err)
			}
			return nil, err
		}
		req.Header.Set("Authorization", "token "+token)
		if len(body) > 0 {
			req.Header.Set("Content-Type", "application/json")
		}
		resp, err := client.Do(req)
		if err != nil {
			return nil, fmt.Errorf("Forgejo %s failed, check connectivity and TLS for %s", method, host)
		}
		defer resp.Body.Close()
		if resp.StatusCode < 200 || resp.StatusCode >= 300 {
			return nil, fmt.Errorf("Forgejo %s returned HTTP %d, check repository and Actions permissions", method, resp.StatusCode)
		}
		const max = 16 << 20
		out, err := io.ReadAll(io.LimitReader(resp.Body, max+1))
		if err != nil || len(out) > max {
			return nil, errors.New("invalid or oversized Forgejo response")
		}
		return out, nil
	}}
}

func forgejoToken(path string) (string, error) {
	refused := errors.New("supply a regular 0600 <host>.token in the nightly state directory")
	info, err := os.Lstat(path)
	if err != nil || !info.Mode().IsRegular() || info.Mode().Perm() != 0600 {
		return "", refused
	}
	f, err := os.Open(path)
	if err != nil {
		return "", refused
	}
	defer f.Close()
	st, err := f.Stat()
	if err != nil || !os.SameFile(info, st) || st.Mode().Perm() != 0600 {
		return "", refused
	}
	raw, err := io.ReadAll(io.LimitReader(f, 4097))
	token := strings.TrimSpace(string(raw))
	if err != nil || len(raw) > 4096 || token == "" || strings.ContainsAny(token, " \n\r\t") {
		return "", refused
	}
	return token, nil
}

func (a *Actions) call(ctx context.Context, p Project, method, endpoint string, body any) ([]byte, error) {
	var data []byte
	if body != nil {
		var err error
		data, err = json.Marshal(body)
		if err != nil {
			return nil, err
		}
	}
	ctx, cancel := context.WithTimeout(ctx, 30*time.Second)
	defer cancel()
	return a.request(ctx, p.Host, method, "/repos/"+p.Repo+endpoint, data)
}

// Git commits have one-second resolution. Both APIs use inclusive bounds.
func (a *Actions) Activity(ctx context.Context, p Project, since, until time.Time) (bool, error) {
	q := url.Values{"sha": {p.Ref}, "since": {since.UTC().Format(time.RFC3339)}, "until": {until.Add(-time.Nanosecond).UTC().Format(time.RFC3339)}}
	if p.Host == "github.com" {
		q.Set("per_page", "1")
	} else {
		q.Set("limit", "1")
	}
	b, err := a.call(ctx, p, "GET", "/commits?"+q.Encode(), nil)
	if err != nil {
		return false, err
	}
	var commits []json.RawMessage
	if json.Unmarshal(b, &commits) != nil || commits == nil {
		return false, errors.New("expected a commit list from provider")
	}
	return len(commits) > 0, nil
}

// Match the fleet hook's full marker. A human's dispatch with a similar
// title is never a target for the cutoff sweep.
var nightlyTitle = regexp.MustCompile(`^nexus-nightly [0-9]+-[0-9]+-[a-f0-9]{16}$`)
var nightlyJob = regexp.MustCompile(`^  [A-Za-z_][A-Za-z0-9_-]*:$`)
var nightlyRunner = regexp.MustCompile(`^    runs-on: *\[([A-Za-z0-9_,. -]+)\]$`)

// The SHA-256 pin is the trust boundary. Require an intentionally narrow,
// reviewable spelling as a second check. Every job must declare its own
// static labels. Reusable workflow jobs and dynamic runner choices fail closed.
func reviewedWorkflow(raw []byte, w Workflow) error {
	if fmt.Sprintf("%x", sha256.Sum256(raw)) != w.SHA256 {
		return errors.New("workflow digest changed, review and pin the new bytes before dispatch")
	}
	invalid := errors.New("use nexus-nightly run-name, nexus_nightly string input and explicit [self-hosted, nexus-owned] labels on every job")
	var stack [5]string
	var named, typed, inJobs, hasRunner bool
	jobs := 0
	for _, line := range strings.Split(string(raw), "\n") {
		line, _, _ = strings.Cut(line, "#")
		line = strings.TrimRight(line, " \r")
		if line == "" {
			continue
		}
		if strings.Contains(line, "\t") {
			return invalid
		}
		indent := len(line) - len(strings.TrimLeft(line, " "))
		// A concurrency key shared with a push or PR can block it at the
		// provider, even on entirely separate machines. Reserve scheduling
		// for this queue alone, at both workflow and job level.
		if indent == 0 || inJobs && indent == 4 {
			key, _, _ := strings.Cut(strings.TrimSpace(line), ":")
			if strings.EqualFold(strings.Trim(strings.TrimSpace(key), "'\""), "concurrency") {
				return errors.New("nightly workflows cannot use concurrency groups")
			}
		}
		if indent == 2 && stack[0] == "on:" && line != "  workflow_dispatch:" {
			return errors.New("nightly workflows must be dispatch-only")
		}
		if indent <= 8 && indent%2 == 0 {
			stack[indent/2] = strings.TrimSpace(line)
			if stack == [5]string{"on:", "workflow_dispatch:", "inputs:", "nexus_nightly:", "type: string"} {
				typed = true
			}
		}
		if indent == 0 {
			if line == "run-name: nexus-nightly ${{ inputs.nexus_nightly }}" {
				named = true
			}
			if line == "jobs:" && jobs > 0 {
				return invalid
			}
			inJobs = line == "jobs:"
			continue
		}
		if !inJobs {
			continue
		}
		if indent <= 2 {
			if !nightlyJob.MatchString(line) || jobs > 0 && !hasRunner {
				return invalid
			}
			jobs++
			hasRunner = false
			continue
		}
		if jobs == 0 || indent == 3 {
			return invalid
		}
		if indent != 4 {
			continue
		}
		key, _, ok := strings.Cut(strings.TrimSpace(line), ":")
		if !ok || strings.ContainsAny(key, "'\"<&* ") || key == "uses" {
			return invalid
		}
		if key != "runs-on" {
			continue
		}
		match := nightlyRunner.FindStringSubmatch(line)
		if match == nil || hasRunner {
			return invalid
		}
		labels := map[string]bool{}
		for _, label := range strings.Split(match[1], ",") {
			labels[strings.TrimSpace(label)] = true
		}
		if !labels["self-hosted"] || !labels["nexus-owned"] {
			return invalid
		}
		hasRunner = true
	}
	if !named || !typed || !hasRunner {
		return invalid
	}
	return nil
}

func (a *Actions) preflight(ctx context.Context, p Project, w Workflow) error {
	folder := ".github"
	if p.Host != "github.com" {
		folder = ".forgejo"
	}
	b, err := a.call(ctx, p, "GET", "/contents/"+folder+"/workflows/"+url.PathEscape(w.File)+"?ref="+url.QueryEscape(p.Ref), nil)
	if err != nil {
		return err
	}
	var file struct{ Type, Encoding, Content string }
	if json.Unmarshal(b, &file) != nil || file.Type != "file" || file.Encoding != "base64" {
		return errors.New("expected base64 workflow file from provider")
	}
	raw, err := base64.StdEncoding.DecodeString(file.Content)
	if err != nil {
		return errors.New("invalid workflow encoding")
	}
	return reviewedWorkflow(raw, w)
}

func (a *Actions) Start(ctx context.Context, p Project, w Workflow, marker string) (int64, error) {
	if marker == "" {
		return 0, fmt.Errorf("%w: missing nightly marker", errNotSubmitted)
	}
	if err := a.preflight(ctx, p, w); err != nil {
		return 0, fmt.Errorf("%w: %w", errNotSubmitted, err)
	}
	if err := ctx.Err(); err != nil {
		return 0, fmt.Errorf("%w: %w", errNotSubmitted, err)
	}
	// Dispatch accepts a branch or tag, so keep that ref protected.
	body := map[string]any{"ref": p.Ref, "inputs": map[string]string{"nexus_nightly": marker}}
	if p.Host != "github.com" {
		body["return_run_info"] = true
	}
	b, err := a.call(ctx, p, "POST", "/actions/workflows/"+url.PathEscape(w.File)+"/dispatches", body)
	if err != nil {
		return 0, err
	}
	// Recover a 204 by its marker.
	if len(bytes.TrimSpace(b)) == 0 {
		return 0, nil
	}
	var response struct {
		ID            int64
		WorkflowRunID int64 `json:"workflow_run_id"`
	}
	if json.Unmarshal(b, &response) != nil {
		return 0, errors.New("invalid dispatch response, reconcile by marker")
	}
	if p.Host == "github.com" {
		return response.WorkflowRunID, nil
	}
	return response.ID, nil
}

// The workflow run records differ from Forgejo's job-level task records.
// Forgejo puts the conclusion directly in status, and calls its title "title".
type providerRun struct {
	ID                               int64
	Event, Title, Status, Conclusion string
	DisplayTitle                     string    `json:"display_title"`
	CreatedAt                        time.Time `json:"created_at"`
	Created                          time.Time
	WorkflowID                       json.RawMessage `json:"workflow_id"`
}

func (row providerRun) normalize(github bool) Run {
	r := Run{ID: row.ID, Event: row.Event, Title: row.Title, Created: row.Created, Status: "active"}
	if github {
		r.Title = row.DisplayTitle
		r.Created = row.CreatedAt
	}
	conclusion := ""
	if github {
		if row.Status == "completed" {
			conclusion = row.Conclusion
		}
	} else {
		switch row.Status {
		case "success", "failure", "skipped", "cancelled", "canceled":
			conclusion = row.Status
		}
	}
	if conclusion != "" {
		r.Status = "completed"
		switch conclusion {
		case "success", "skipped":
			r.Conclusion = conclusion
		case "cancelled", "canceled":
			r.Conclusion = "cancelled"
		default:
			r.Conclusion = "failure"
		}
	}
	return r
}

// Only recover scheduled or tagged dispatches on this workflow. In particular,
// a manual dispatch of the same file must survive a nightly cutoff.
func (a *Actions) Runs(ctx context.Context, p Project, w Workflow, since time.Time) ([]Run, error) {
	github := p.Host == "github.com"
	path := "/actions/runs"
	q := url.Values{}
	if github {
		path = "/actions/workflows/" + url.PathEscape(w.File) + "/runs"
		q.Set("per_page", "100")
	} else {
		q.Set("workflow_id", w.File)
		q.Set("limit", "50")
	}
	var runs []Run
	seen := map[int64]bool{}
	for page := 1; ; page++ {
		q.Set("page", strconv.Itoa(page))
		b, err := a.call(ctx, p, "GET", path+"?"+q.Encode(), nil)
		if err != nil {
			return nil, err
		}
		var list struct {
			Total int           `json:"total_count"`
			Rows  []providerRun `json:"workflow_runs"`
		}
		if json.Unmarshal(b, &list) != nil || list.Rows == nil {
			return nil, errors.New("expected a workflow run list from provider")
		}
		if len(list.Rows) == 0 {
			return runs, nil
		}
		previous := len(seen)
		// Both providers list newest runs first. Finish the current page
		// even when it straddles the boundary, then stop at that page.
		reachedSince := false
		for _, row := range list.Rows {
			if row.ID <= 0 {
				return nil, errors.New("missing workflow run ID")
			}
			if seen[row.ID] {
				continue
			}
			seen[row.ID] = true
			r := row.normalize(github)
			if !r.Created.IsZero() && r.Created.Before(since) {
				reachedSince = true
				continue
			}
			if !github {
				var file string
				if json.Unmarshal(row.WorkflowID, &file) != nil {
					return nil, errors.New("missing Forgejo workflow ID")
				}
				if file != w.File {
					continue
				}
			}
			if !managed(r) {
				continue
			}
			if r.Created.IsZero() || row.Status == "" {
				return nil, errors.New("incomplete workflow run metadata")
			}
			runs = append(runs, r)
		}
		if reachedSince || (len(seen) >= list.Total && list.Total > 0) {
			return runs, nil
		}
		if len(seen) == previous {
			return nil, errors.New("provider repeated a page of workflow runs")
		}
	}
}

func (a *Actions) Cancel(ctx context.Context, p Project, id int64) error {
	if id <= 0 {
		return errors.New("a positive workflow run ID is required")
	}
	operation := "cancel"
	if p.Host == "github.com" {
		operation = "force-cancel"
	}
	_, err := a.call(ctx, p, "POST", fmt.Sprintf("/actions/runs/%d/%s", id, operation), nil)
	return err
}
