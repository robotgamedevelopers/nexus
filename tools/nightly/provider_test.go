package main

import (
	"context"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"net/url"
	"strings"
	"testing"
	"time"
)

const workflowFixture = `name: Long checks
run-name: nexus-nightly ${{ inputs.nexus_nightly }}
on:
  workflow_dispatch:
    inputs:
      nexus_nightly:
        description: Nightly attempt
        type: string
jobs:
  first:
    runs-on: [self-hosted, Linux, nexus-owned]
    steps:
      - run: make check
  second:
    runs-on: [self-hosted, nexus-owned]
    steps:
      - run: make verify
`

func pinnedFixture(raw string) Workflow {
	return Workflow{File: "nightly.yml", SHA256: fmt.Sprintf("%x", sha256.Sum256([]byte(raw)))}
}

func fixtureContents(raw string) []byte {
	return []byte(fmt.Sprintf(`{"encoding":"base64","type":"file","content":"%s"}`, base64.StdEncoding.EncodeToString([]byte(raw))))
}

func TestProviderDispatch(t *testing.T) {
	t.Parallel()
	for _, host := range []string{"github.com", "forge.example"} {
		t.Run(host, func(t *testing.T) {
			p := Project{Host: host, Repo: "owner/project", Ref: "main"}
			folder, cancel := ".forgejo", "cancel"
			if host == "github.com" {
				folder, cancel = ".github", "force-cancel"
			}
			step := 0
			a := Actions{request: func(ctx context.Context, h, m, path string, body []byte) ([]byte, error) {
				step++
				if h != host {
					t.Fatal(h)
				}
				switch step {
				case 1:
					if m != "GET" || path != "/repos/owner/project/contents/"+folder+"/workflows/nightly.yml?ref=main" {
						t.Fatal(m, path)
					}
					return fixtureContents(workflowFixture), nil
				case 2:
					if m != "POST" || path != "/repos/owner/project/actions/workflows/nightly.yml/dispatches" {
						t.Fatal(m, path)
					}
					var d struct {
						Ref    string
						Inputs map[string]string
						Info   bool `json:"return_run_info"`
					}
					if json.Unmarshal(body, &d) != nil || d.Ref != "main" || len(d.Inputs) != 1 || d.Inputs["nexus_nightly"] != "attempt-1" || d.Info != (host != "github.com") {
						t.Fatalf("bad dispatch %s", body)
					}
					if host == "github.com" {
						return []byte(`{"workflow_run_id":123}`), nil
					}
					return []byte(`{"id":123,"run_number":55}`), nil
				case 3:
					if m != "POST" || path != "/repos/owner/project/actions/runs/123/"+cancel || len(body) > 0 {
						t.Fatal(m, path)
					}
					return nil, nil
				default:
					t.Fatal("unexpected call")
				}
				return nil, nil
			}}
			id, err := a.Start(context.Background(), p, pinnedFixture(workflowFixture), "attempt-1")
			if err != nil || id != 123 {
				t.Fatal(id, err)
			}
			if err = a.Cancel(context.Background(), p, id); err != nil || step != 3 {
				t.Fatal(err, step)
			}
		})
	}
}

func TestProviderRefusesUnreviewedOrUnownedJobs(t *testing.T) {
	t.Parallel()
	for name, pair := range map[string][2]string{
		"digest":          {"", ""},
		"missing marker":  {"run-name:", "name:"},
		"wrong type":      {"type: string", "type: boolean"},
		"legacy trigger":  {"on:\n", "on:\n  schedule:\n    - cron: '0 8 * * *'\n"},
		"workflow lock":   {"jobs:", "concurrency: ci\njobs:"},
		"job lock":        {"  second:", "  second:\n    concurrency: ci"},
		"unrelated input": {"nexus_nightly:", "other:"},
		"hosted first":    {"[self-hosted, Linux, nexus-owned]", "ubuntu-latest # [self-hosted, nexus-owned]"},
		"shared second":   {"[self-hosted, nexus-owned]", "[self-hosted, fleet]"},
		"dynamic":         {"[self-hosted, nexus-owned]", "[self-hosted, nexus-owned, ${{ matrix.label }}]"},
		"reusable":        {"runs-on: [self-hosted, nexus-owned]", "uses: org/repo/.github/workflows/other.yml@main"},
		"inline":          {"  second:\n    runs-on: [self-hosted, nexus-owned]", "  second: {runs-on: ubuntu-latest}"},
	} {
		t.Run(name, func(t *testing.T) {
			raw := strings.Replace(workflowFixture, pair[0], pair[1], 1)
			w := pinnedFixture(raw)
			if name == "digest" {
				raw += "\n"
			}
			a := Actions{request: func(_ context.Context, _, method, _ string, _ []byte) ([]byte, error) {
				if method != "GET" {
					t.Fatal("unsafe dispatch")
				}
				return fixtureContents(raw), nil
			}}
			if _, err := a.Start(context.Background(), Project{Host: "github.com"}, w, "attempt-1"); !errors.Is(err, errNotSubmitted) {
				t.Fatalf("expected preflight refusal, got %v", err)
			}
		})
	}
}

func TestProviderActivity(t *testing.T) {
	t.Parallel()
	start := time.Date(2026, 12, 17, 5, 0, 0, 0, time.UTC)
	for _, host := range []string{"github.com", "forge.example"} {
		a := Actions{request: func(_ context.Context, h, method, path string, _ []byte) ([]byte, error) {
			u, err := url.Parse(path)
			if err != nil {
				t.Fatal(err)
			}
			q := u.Query()
			field := "limit"
			if h == "github.com" {
				field = "per_page"
			}
			if method != "GET" || u.Path != "/repos/org/repo/commits" || q.Get("sha") != "next/branch" || q.Get("since") != "2026-12-17T05:00:00Z" || q.Get("until") != "2026-12-18T04:59:59Z" || q.Get(field) != "1" {
				t.Fatal(path)
			}
			if h == "github.com" {
				return []byte(`[{"sha":"0123"}]`), nil
			}
			return []byte("[]"), nil
		}}
		active, err := a.Activity(context.Background(), Project{Host: host, Repo: "org/repo", Ref: "next/branch"}, start, start.Add(24*time.Hour))
		if err != nil || active != (host == "github.com") {
			t.Fatal(active, err)
		}
	}
}

func TestProviderRecovery(t *testing.T) {
	t.Parallel()
	for _, host := range []string{"github.com", "forge.example"} {
		t.Run(host, func(t *testing.T) {
			p := Project{Host: host, Repo: "org/repo", Ref: "main"}
			github := host == "github.com"
			a := Actions{request: func(_ context.Context, _, method, path string, _ []byte) ([]byte, error) {
				u, err := url.Parse(path)
				if err != nil {
					t.Fatal(err)
				}
				q := u.Query()
				if method != "GET" {
					t.Fatal(method)
				}
				if github {
					if u.Path != "/repos/org/repo/actions/workflows/nightly.yml/runs" || q.Get("per_page") != "100" {
						t.Fatal(path)
					}
				} else if u.Path != "/repos/org/repo/actions/runs" || q.Get("workflow_id") != "nightly.yml" || q.Get("limit") != "50" {
					t.Fatal(path)
				}
				var rows string
				switch q.Get("page") {
				case "1":
					rows = `{"id":9,"workflow_id":"nightly.yml","event":"push"},{"id":8,"workflow_id":"nightly.yml","event":"pull_request"},{"id":7,"workflow_id":"nightly.yml","event":"workflow_dispatch","title":"nexus-nightly manual"},{"id":6,"workflow_id":"nightly.yml","event":"workflow_dispatch","title":"nexus-nightly 1797487200-0-0123456789abcdef","status":"running","created":"2026-12-16T00:00:00Z"}`
				case "2":
					rows = `{"id":5,"workflow_id":"nightly.yml","event":"schedule","status":"cancelled","created":"2026-12-15T00:00:00Z"},{"id":4,"workflow_id":"nightly.yml","event":"schedule","status":"waiting","created":"2026-12-14T00:00:00Z"}`
				default:
					t.Fatal("extra page")
				}
				if github {
					rows = strings.NewReplacer(`"title":`, `"display_title":`, `"created":`, `"created_at":`, `"status":"cancelled"`, `"status":"completed","conclusion":"cancelled"`, `"workflow_id":"nightly.yml"`, `"workflow_id":12`).Replace(rows)
				}
				return []byte(`{"total_count":6,"workflow_runs":[` + rows + `]}`), nil
			}}
			got, err := a.Runs(context.Background(), p, Workflow{File: "nightly.yml"}, time.Time{})
			if err != nil || len(got) != 3 || got[0].ID != 6 || got[0].Title != "nexus-nightly 1797487200-0-0123456789abcdef" || got[0].Status != "active" || got[1].Status != "completed" || got[1].Conclusion != "cancelled" || got[2].ID != 4 || got[2].Status != "active" {
				t.Fatal(got, err)
			}
			got, err = a.Runs(context.Background(), p, Workflow{File: "nightly.yml"}, time.Date(2026, 12, 16, 0, 0, 0, 0, time.UTC))
			if err != nil || len(got) != 1 || got[0].ID != 6 {
				t.Fatal(got, err)
			}
		})
	}
}

func TestProviderDoesNotRetryAmbiguousDispatch(t *testing.T) {
	t.Parallel()
	posts := 0
	a := Actions{request: func(_ context.Context, _, method, _ string, _ []byte) ([]byte, error) {
		if method == "GET" {
			return fixtureContents(workflowFixture), nil
		}
		posts++
		return nil, errors.New("reply lost")
	}}
	if _, err := a.Start(context.Background(), Project{Host: "github.com"}, pinnedFixture(workflowFixture), "marker"); err == nil || errors.Is(err, errNotSubmitted) || posts != 1 {
		t.Fatal(posts, err)
	}
}

func TestProviderRejectsBeforeDispatch(t *testing.T) {
	t.Parallel()
	a := Actions{request: func(_ context.Context, _, method, _ string, _ []byte) ([]byte, error) {
		if method != "GET" {
			t.Fatal(method)
		}
		return nil, errors.New("access denied")
	}}
	_, err := a.Start(context.Background(), Project{Host: "forge.example"}, pinnedFixture(workflowFixture), "attempt-1")
	if !errors.Is(err, errNotSubmitted) {
		t.Fatalf("unrecognized preflight failure: %v", err)
	}
}

func TestProviderStopsAtSince(t *testing.T) {
	t.Parallel()
	for _, host := range []string{"github.com", "forge.example"} {
		a := Actions{request: func(_ context.Context, _, _, path string, _ []byte) ([]byte, error) {
			u, err := url.Parse(path)
			if err != nil || u.Query().Get("page") != "1" {
				t.Fatal(path, err)
			}
			return []byte(`{"total_count":999,"workflow_runs":[
				{"id":4,"workflow_id":"nightly.yml","event":"schedule","status":"running","created":"2026-12-16T00:00:00Z","created_at":"2026-12-16T00:00:00Z"},
				{"id":3,"workflow_id":"nightly.yml","event":"push","status":"success","created":"2026-12-15T00:00:00Z","created_at":"2026-12-15T00:00:00Z"}
			]}`), nil
		}}
		got, err := a.Runs(context.Background(), Project{Host: host}, Workflow{File: "nightly.yml"}, time.Date(2026, 12, 16, 0, 0, 0, 0, time.UTC))
		if err != nil || len(got) != 1 || got[0].ID != 4 {
			t.Fatal(got, err)
		}
	}
}
