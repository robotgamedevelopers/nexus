package roadmap

import (
	"os"
	"strings"
	"testing"
)

func TestRoadmapCall(t *testing.T) {
	read := func(path string) string {
		b, err := os.ReadFile("testdata/fixture/" + path)
		if err != nil {
			t.Fatal(err)
		}
		return string(b)
	}
	r := request{Action: "render", Data: read("docs/roadmap.sexp"), Evidence: map[string]string{"go.sexp": read("docs/roadmap-evidence/go.sexp")}}
	page, err := r.result()
	if err != nil || page != read("ROADMAP.golden.md") {
		t.Fatalf("fixture parity: %v", err)
	}
	page = "Hand-written introduction.\n" + page
	r.Page = &page
	r.Action = "check"
	if _, err = r.result(); err != nil {
		t.Fatal(err)
	}
	lines := strings.Split(page, "\n")
	for i, line := range lines {
		if strings.HasPrefix(line, "|") {
			lines[i] += " stale"
			break
		}
	}
	stale := strings.Join(lines, "\n")
	r.Page = &stale
	if _, err = r.result(); err == nil || !strings.Contains(err.Error(), "DRIFT") {
		t.Fatal("missed table drift", err)
	}
	r.Action = "render"
	if got, err := r.result(); err != nil || got != page {
		t.Fatal("lost prose on render", err)
	}
}

func TestMCPManualAndVersion(t *testing.T) {
	for _, topic := range []string{"", "example", "render", "check", "form"} {
		r := request{Action: "help", Topic: topic}
		args := []string{"help"}
		if topic != "" {
			args = append(args, topic)
		}
		var want, diag strings.Builder
		run("", args, &want, &diag)
		got, err := r.result()
		if err != nil || got != want.String() {
			t.Fatalf("help %q: %v", topic, err)
		}
	}
	if _, err := (request{Action: "help", Topic: "../private"}).result(); err == nil {
		t.Fatal("unknown topic accepted")
	}
	got, err := (request{Action: "version"}).result()
	if err != nil || got != "nova-roadmap "+versionString()+"\n" {
		t.Fatal(got, err)
	}
}
