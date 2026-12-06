package main

// nexus_roadmap with the data and the page named by path in the AI's project (Rowan, 2026-12-02: whole contents as
// arguments were impractical for a 335 KB roadmap and its 61 KB page). Runs in the test's own directory: no clock,
// process or network.

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestRoadmapPathsInTheProject(t *testing.T) {
	fixture := func(path string) string {
		b, err := os.ReadFile("testdata/fixture/" + path)
		if err != nil {
			t.Fatal(err)
		}
		return string(b)
	}
	project := t.TempDir()
	if err := os.MkdirAll(filepath.Join(project, "docs"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(project, "docs/roadmap.sexp"), []byte(fixture("docs/roadmap.sexp")), 0o644); err != nil {
		t.Fatal(err)
	}
	evidence := map[string]string{"go.sexp": fixture("docs/roadmap-evidence/go.sexp")}
	// render writes the page in the project and answers one line.
	r := request{Action: "render", DataPath: "docs/roadmap.sexp", PagePath: "ROADMAP.md", Evidence: evidence, project: project}
	said, err := r.result()
	if err != nil || !strings.HasPrefix(said, "OK: wrote ROADMAP.md") {
		t.Fatalf("render: %q, %v", said, err)
	}
	if got, _ := os.ReadFile(filepath.Join(project, "ROADMAP.md")); string(got) != fixture("ROADMAP.golden.md") {
		t.Fatalf("the written page is not the golden render")
	}
	r.Action = "check"
	if said, err = r.result(); err != nil || said != "Up to date" {
		t.Fatalf("check: %q, %v", said, err)
	}
	// Contents still work, and a document given both ways is refused.
	data := fixture("docs/roadmap.sexp")
	if _, err = (request{Action: "render", Data: data, Evidence: evidence}).result(); err != nil {
		t.Fatalf("contents: %v", err)
	}
	if _, err = (request{Action: "render", Data: data, DataPath: "docs/roadmap.sexp", project: project}).result(); err == nil {
		t.Fatal("data given twice was accepted")
	}
	// Nothing outside the project, and nothing in a .git, by name or by link; no project, no paths.
	outside := filepath.Join(t.TempDir(), "secret.sexp")
	if err = os.WriteFile(outside, []byte(data), 0o644); err != nil {
		t.Fatal(err)
	}
	if err = os.Symlink(outside, filepath.Join(project, "link.sexp")); err != nil {
		t.Fatal(err)
	}
	for _, bad := range []request{
		{Action: "check", DataPath: "../" + filepath.Base(filepath.Dir(outside)) + "/secret.sexp", project: project},
		{Action: "check", DataPath: outside, project: project},
		{Action: "check", DataPath: "link.sexp", project: project},
		{Action: "check", DataPath: ".git/config", project: project},
		{Action: "check", DataPath: ".GIT/config", project: project},
		{Action: "render", DataPath: "docs/roadmap.sexp", PagePath: ".mcp.json", project: project},
		{Action: "render", DataPath: "docs/roadmap.sexp", PagePath: ".MCP.JSON", project: project},
		{Action: "render", DataPath: "docs/roadmap.sexp", PagePath: ".claude/settings.json", project: project},
		{Action: "render", DataPath: "docs/roadmap.sexp", PagePath: ".CLAUDE/settings.json", project: project},
		{Action: "render", DataPath: "docs/roadmap.sexp", PagePath: "../escaped.md", project: project},
		{Action: "check", DataPath: "docs/roadmap.sexp"},
	} {
		if said, err := bad.result(); err == nil {
			t.Errorf("%+v accepted: %q", bad, said)
		}
	}

	// Process wall: read-only project forbids render PagePath, allows check; keep_out (NEXUS_WALL_DENY) forbids read and write.
	keepDir := filepath.Join(project, "keep")
	if err := os.MkdirAll(keepDir, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(keepDir, "roadmap.sexp"), []byte(data), 0o644); err != nil {
		t.Fatal(err)
	}
	readOnlyEnv := []string{"HOME=/nonexistent", "NEXUS_WALL_READ=" + project, "NEXUS_WALL_WRITE=" + t.TempDir(), "NEXUS_WALL_DENY=" + keepDir}
	if _, err := (request{Action: "check", DataPath: "docs/roadmap.sexp", PagePath: "ROADMAP.md", Evidence: evidence, project: project}).fromPathsWithEnv(readOnlyEnv); err != nil {
		t.Fatalf("read-only check refused: %v", err)
	}
	if _, err := (request{Action: "render", DataPath: "docs/roadmap.sexp", PagePath: "ROADMAP.md", Evidence: evidence, project: project}).fromPathsWithEnv(readOnlyEnv); err == nil {
		t.Fatal("render wrote PagePath in read-only project")
	}
	writableEnv := []string{"HOME=/nonexistent", "NEXUS_WALL_READ=" + project, "NEXUS_WALL_WRITE=" + project, "NEXUS_WALL_DENY=" + keepDir}
	if _, err := (request{Action: "check", DataPath: "keep/roadmap.sexp", Evidence: evidence, project: project}).fromPathsWithEnv(writableEnv); err == nil {
		t.Fatal("check read inside NEXUS_WALL_DENY")
	}
	if _, err := (request{Action: "render", DataPath: "docs/roadmap.sexp", PagePath: "keep/ROADMAP.md", Evidence: evidence, project: project}).fromPathsWithEnv(writableEnv); err == nil {
		t.Fatal("render wrote inside NEXUS_WALL_DENY")
	}
	if _, err := (request{Action: "render", DataPath: "docs/roadmap.sexp", PagePath: "ROADMAP.md", Evidence: evidence, project: project}).fromPathsWithEnv(writableEnv); err != nil {
		t.Fatalf("writable render inside wall refused: %v", err)
	}
}

// A field nexus_roadmap does not take is refused with the ones it does, the project among the refused: it is the
// driver's, never the request's.
func TestRoadmapRefusesAFieldItDoesNotTake(t *testing.T) {
	for _, body := range []string{`{"action":"render","file":"docs/roadmap.sexp"}`, `{"action":"check","dataPath":"x","project":"/"}`} {
		var out, diag strings.Builder
		if code := mcpCall(strings.NewReader(body), &out, &diag, ""); code != exitRefused || !strings.Contains(diag.String(), "takes action, topic, data, dataPath") {
			t.Errorf("%s: exit %d, %q", body, code, diag.String())
		}
	}
}
