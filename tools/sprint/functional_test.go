//go:build functional

// The functional test: a scratch sprint (its own PostgreSQL, Redis, origin and `nova-sprint run`, never the fleet's)
// in which a card is dealt to an AI whose bus presence is a nova-bus hook kept for it as the Nexus server keeps one,
// and the AI hooks in, takes the card and finishes it only through this helper. Its bus hook is started again between
// the deal and the take, as a server restart or handover does, and the take is refused with the hook it needs, which the AI then runs itself. It needs nova-sprint,
// nova-bus, initdb, pg_ctl, psql, redis-server and git on the PATH (a fleet bench has them), and fails, never skips,
// without one.
//
//	go test -tags functional -count=1 -run Functional ./...
package main

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
)

type scratch struct {
	t      *testing.T
	dir    string
	env    []string
	tools  map[string]string
	l      launcher
	origin string
}

func freePort(t *testing.T) int {
	t.Helper()
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer ln.Close()
	return ln.Addr().(*net.TCPAddr).Port
}

func (s *scratch) find(name string) string {
	s.t.Helper()
	if p, err := exec.LookPath(name); err == nil {
		return p
	}
	matches, _ := filepath.Glob("/usr/lib/postgresql/*/bin/" + name)
	if len(matches) > 0 {
		return matches[len(matches)-1]
	}
	s.t.Fatalf("%s is needed and is not on the PATH (a fleet bench has it)", name)
	return ""
}

// sh runs a tool with the scratch environment and fails the test on a non-zero exit.
func (s *scratch) sh(name string, args ...string) string {
	s.t.Helper()
	cmd := exec.Command(s.tools[name], args...)
	cmd.Env, cmd.Dir = s.env, s.dir
	out, err := cmd.CombinedOutput()
	if err != nil {
		s.t.Fatalf("%s %s: %v\n%s", name, strings.Join(args, " "), err, out)
	}
	return strings.TrimSpace(string(out))
}

// sprint runs nova-sprint directly, as the test's own coordinator (carol), never through the helper.
func (s *scratch) sprint(extra []string, args ...string) (int, string) {
	s.t.Helper()
	cmd := exec.Command(s.tools["nova-sprint"], args...)
	cmd.Env, cmd.Dir = append(append([]string{}, s.env...), extra...), s.dir
	out, err := cmd.CombinedOutput()
	code := 0
	if ee, ok := err.(*exec.ExitError); ok {
		code = ee.ExitCode()
	} else if err != nil {
		s.t.Fatal(err)
	}
	return code, string(out)
}

func (s *scratch) must(args ...string) string {
	s.t.Helper()
	code, out := s.sprint(nil, args...)
	if code != 0 {
		s.t.Fatalf("nova-sprint %s: exit %d\n%s", strings.Join(args, " "), code, out)
	}
	return out
}

// mcp is one tool call through the helper, as the AI ai.
func (s *scratch) mcp(ai string, req map[string]any) result {
	s.t.Helper()
	body, _ := json.Marshal(req)
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Minute)
	defer cancel()
	r, err := call(ctx, caller{Name: ai, Project: s.dir}, bytes.NewReader(body), s.l, execRun)
	if err != nil {
		s.t.Fatalf("the tool call %s: %v", body, err)
	}
	return r
}

// busHook keeps name on the bus as the Nexus server keeps an AI's hook; the stop ends it as a session's end does.
func (s *scratch) busHook(name string) func() {
	s.t.Helper()
	cmd := exec.Command(s.tools["nova-bus"], "hook", "--as", name, "--exec", "cat >/dev/null")
	cmd.Env = s.env
	if err := cmd.Start(); err != nil {
		s.t.Fatal(err)
	}
	stopped := false
	stop := func() {
		if !stopped {
			stopped = true
			_ = cmd.Process.Signal(os.Interrupt)
			_ = cmd.Wait()
		}
	}
	s.t.Cleanup(stop)
	for deadline := time.Now().Add(15 * time.Second); time.Now().Before(deadline); time.Sleep(100 * time.Millisecond) {
		if strings.Contains(s.sh("nova-bus", "who"), name+"\t") {
			return stop
		}
	}
	s.t.Fatalf("%s never showed in nova-bus who", name)
	return nil
}

func (s *scratch) setUp() {
	t := s.t
	s.dir = t.TempDir()
	s.tools = map[string]string{}
	for _, name := range []string{"nova-sprint", "nova-bus", "initdb", "pg_ctl", "psql", "redis-server", "git"} {
		s.tools[name] = s.find(name)
	}
	home := filepath.Join(s.dir, "home")
	if err := os.MkdirAll(home, 0o755); err != nil {
		t.Fatal(err)
	}
	pg, redis := freePort(t), freePort(t)
	admin := fmt.Sprintf("postgres://nova_admin@127.0.0.1:%d/postgres?sslmode=disable", pg)
	s.env = []string{"HOME=" + home, "PATH=" + os.Getenv("PATH"), "LC_ALL=C",
		"XDG_STATE_HOME=" + filepath.Join(s.dir, "state"), "XDG_CONFIG_HOME=" + filepath.Join(s.dir, "config"),
		fmt.Sprintf("NOVA_BUS_REDIS=127.0.0.1:%d", redis), "NOVA_PG_DSN=" + admin,
		"NOVA_SPRINT_PG_PASSWORD=scratch-sprint", "NOVA_SPRINT_BACKUP_DIR=" + filepath.Join(s.dir, "backups"),
		"GIT_CONFIG_NOSYSTEM=1", "GIT_TERMINAL_PROMPT=0",
		"GIT_AUTHOR_NAME=scratch", "GIT_AUTHOR_EMAIL=scratch@sprint.test",
		"GIT_COMMITTER_NAME=scratch", "GIT_COMMITTER_EMAIL=scratch@sprint.test"}

	data := filepath.Join(s.dir, "pg")
	s.sh("initdb", "-D", data, "-U", "nova_admin", "--auth=trust", "-E", "UTF8", "--no-locale")
	t.Cleanup(func() { _ = exec.Command(s.tools["pg_ctl"], "-D", data, "-m", "immediate", "-w", "stop").Run() })
	s.sh("pg_ctl", "-D", data, "-w", "-l", filepath.Join(s.dir, "pg.log"), "-o",
		fmt.Sprintf("-p %d -k %s -c listen_addresses=127.0.0.1 -c fsync=off", pg, s.dir), "start")

	server := exec.Command(s.tools["redis-server"], "--bind", "127.0.0.1", "--port", fmt.Sprint(redis), "--save", "", "--appendonly", "no", "--dir", s.dir)
	if err := server.Start(); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = server.Process.Kill(); _ = server.Wait() })
	for deadline := time.Now().Add(10 * time.Second); ; time.Sleep(50 * time.Millisecond) {
		if c, err := net.Dial("tcp", fmt.Sprintf("127.0.0.1:%d", redis)); err == nil {
			c.Close()
			break
		}
		if time.Now().After(deadline) {
			t.Fatal("redis never listened")
		}
	}

	// The sprint's role and store, by nova-sprint's own setup steps (as up's step 4 runs them).
	if code, out := s.sprint([]string{"NOVA_PG_ADMIN_PASSWORD=scratch-admin"}, "--internal-setup-role-fresh"); code != 0 {
		t.Fatalf("the sprint role: exit %d\n%s", code, out)
	}
	if code, out := s.sprint(nil, "--internal-store-setup"); code != 0 || !strings.Contains(out, `"ready":true`) {
		t.Fatalf("the sprint store: exit %d\n%s", code, out)
	}
	// nova-config's records (Nexus's port of its schema) with the AI, stella, as a friend.
	schema, err := filepath.Abs(filepath.Join("..", "config", "schema.sql"))
	if err != nil {
		t.Fatal(err)
	}
	s.sh("psql", admin, "-v", "ON_ERROR_STOP=1", "-q", "-f", schema)
	s.sh("psql", admin, "-v", "ON_ERROR_STOP=1", "-q", "-c", `GRANT USAGE ON SCHEMA config TO nova_sprint; GRANT SELECT ON ALL TABLES IN SCHEMA config TO nova_sprint;
		INSERT INTO config.machines (name, "user", roles, cores, os, arch) VALUES ('scratch', 'scratch', 'bench', 1, 'linux', 'amd64');
		INSERT INTO config.friends (name, harness, model, width, tiers, enabled) VALUES ('stella', 'claude', 'm-stella', 1, 'flash,frontier,heavy,pro', true)`)

	// The helper runs nova-sprint as the server's sprint service would: here with no secrets prefix, the scratch
	// environment and directory.
	s.l = launcher{Sprint: s.tools["nova-sprint"], Env: s.env, Dir: s.dir}
}

func (s *scratch) origin0() string {
	s.origin = filepath.Join(s.dir, "origin.git")
	s.sh("git", "init", "-q", "--bare", "-b", "main", s.origin)
	seed := filepath.Join(s.dir, "seed")
	s.sh("git", "clone", "-q", s.origin, seed)
	if err := os.WriteFile(filepath.Join(seed, "README"), []byte("scratch\n"), 0o644); err != nil {
		s.t.Fatal(err)
	}
	s.sh("git", "-C", seed, "add", "README")
	s.sh("git", "-C", seed, "commit", "-q", "-m", "base")
	s.sh("git", "-C", seed, "push", "-q", "origin", "HEAD:main")
	return s.origin
}

// coordinator is carol, the test's own coordinator, run directly: hooked, started, an identity, a policy whose bench
// tiers name a model, one stream on the scratch origin with no forge, and one card.
func (s *scratch) coordinator() {
	t := s.t
	s.busHook("carol")
	s.must("hook", "--as", "carol", "--role", "coordinator")
	s.must("start", "--reason", "scratch", "--as", "carol")
	s.must("identity", "--name", "scratch", "--email", "scratch@sprint.test", "--reason", "scratch", "--as", "carol")
	body := s.must("policy", "show", "default", "--as", "carol")
	bench := `return {"bench": {"flash": "m/m", "pro": "m/m", "heavy": "m/m", "frontier": "m/m"}`
	if edited := strings.Replace(body, `return {"bench": {}`, bench, 1); edited != body {
		body = edited
	}
	file := filepath.Join(s.dir, "policy.star")
	if err := os.WriteFile(file, []byte(body), 0o644); err != nil {
		t.Fatal(err)
	}
	// The first policy stored is the active one.
	s.must("policy", "set", file, "--reason", "scratch", "--as", "carol")
	s.must("stream", "add", "s", "--repo", s.origin0(), "--forge", "none", "--as", "carol")
	brief := filepath.Join(s.dir, "c1.md")
	if err := os.WriteFile(brief, []byte("tier: pro\nPATHS: done.txt\nTEST: test -f done.txt\nDONE-WHEN: test -f done.txt\n\nWrite done.txt containing the word done.\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	s.must("add", "--stream", "s", "--brief-file", brief, "--as", "carol")
}

// run is `nova-sprint run`, the chooser that deals, over the scratch store.
func (s *scratch) run() {
	cmd := exec.Command(s.tools["nova-sprint"], "run", "--listen", fmt.Sprintf("127.0.0.1:%d", freePort(s.t)))
	cmd.Env, cmd.Dir = append(append([]string{}, s.env...), "NOVA_SPRINT_MACHINE=scratch"), s.dir
	log, err := os.Create(filepath.Join(s.dir, "run.log"))
	if err != nil {
		s.t.Fatal(err)
	}
	cmd.Stdout, cmd.Stderr = log, log
	if err := cmd.Start(); err != nil {
		s.t.Fatal(err)
	}
	s.t.Cleanup(func() { _ = cmd.Process.Signal(os.Interrupt); _ = cmd.Wait(); log.Close() })
}

func (s *scratch) runLog() string {
	b, _ := os.ReadFile(filepath.Join(s.dir, "run.log"))
	if len(b) > 8000 {
		b = b[len(b)-8000:]
	}
	return string(b)
}

func TestFunctionalAnAITakesAndFinishesThroughTheTool(t *testing.T) {
	s := &scratch{t: t}
	s.setUp()
	s.coordinator()
	s.run()

	// stella is on the bus as Nexus keeps her, and hooks in to the sprint only through the tool.
	stop := s.busHook("stella")
	if r := s.mcp("stella", map[string]any{"action": "hook", "args": []string{"--role", "worker"}}); r.Code != 0 || !strings.Contains(string(r.Output), "HOOKED stella role=worker") {
		t.Fatalf("hook through the tool: exit %d\n%s", r.Code, r.Output)
	}

	// A refusal passes through with nova-sprint's own exit status and text.
	if r := s.mcp("stella", map[string]any{"action": "take", "args": []string{"nothing@1"}}); r.Code != 1 || !strings.Contains(string(r.Output), "SPRINT REFUSED take") {
		t.Fatalf("a take of no card: exit %d\n%s", r.Code, r.Output)
	}

	// The deal, seen through the tool's next.
	var ref string
	for deadline := time.Now().Add(90 * time.Second); ref == ""; time.Sleep(500 * time.Millisecond) {
		if time.Now().After(deadline) {
			r := s.mcp("stella", map[string]any{"action": "next"})
			t.Fatalf("no card was dealt to stella; next says:\n%s\nrun's log:\n%s", r.Output, s.runLog())
		}
		r := s.mcp("stella", map[string]any{"action": "next", "args": []string{"--json"}})
		var v struct {
			Ready, Working []struct {
				ID, Kind string
				Gen      int
			}
		}
		if r.Code != 0 || json.Unmarshal(r.Output, &v) != nil {
			continue
		}
		for _, c := range append(v.Ready, v.Working...) {
			if c.Kind == "work" {
				ref = fmt.Sprintf("%s@%d", c.ID, c.Gen)
			}
		}
	}

	// Her bus hook starts again (a server restart or handover): the take is refused with the call that fixes it, and
	// the tool hooks no one in (models/SprintHook.tla); she hooks in herself, and the take works.
	stop()
	s.busHook("stella")
	r := s.mcp("stella", map[string]any{"action": "take", "args": []string{ref, "--json"}})
	out := string(r.Output)
	if r.Code != 1 || !strings.Contains(out, "hook in first") || !strings.Contains(out, `nexus_sprint {"action":"hook","args":["--role","worker"]}`) {
		t.Fatalf("take after the bus hook started again: exit %d\n%s", r.Code, out)
	}
	if r := s.mcp("stella", map[string]any{"action": "hook", "args": []string{"--role", "worker"}}); r.Code != 0 || !strings.Contains(string(r.Output), "HOOKED stella role=worker") {
		t.Fatalf("hook again through the tool: exit %d\n%s", r.Code, r.Output)
	}
	r = s.mcp("stella", map[string]any{"action": "take", "args": []string{ref, "--json"}})
	out = string(r.Output)
	if r.Code != 0 {
		t.Fatalf("take after hooking in again: exit %d\n%s", r.Code, out)
	}
	var receipt struct {
		Branch  string `json:"branch"`
		BaseSHA string `json:"base_sha"`
		Epoch   int    `json:"epoch"`
	}
	if i := strings.Index(out, "{"); i < 0 || json.NewDecoder(strings.NewReader(out[i:])).Decode(&receipt) != nil || receipt.Branch == "" || receipt.BaseSHA == "" {
		t.Fatalf("the take receipt does not read:\n%s", out)
	}

	// The work, pushed to the dealt branch, and the finish through the tool.
	clone := filepath.Join(s.dir, "stella")
	s.sh("git", "clone", "-q", s.origin, clone)
	s.sh("git", "-C", clone, "checkout", "-q", "-b", receipt.Branch, receipt.BaseSHA)
	if err := os.WriteFile(filepath.Join(clone, "done.txt"), []byte("done\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	s.sh("git", "-C", clone, "add", "done.txt")
	s.sh("git", "-C", clone, "commit", "-q", "-m", "write done.txt")
	s.sh("git", "-C", clone, "push", "-q", "origin", receipt.Branch)
	head := s.sh("git", "-C", clone, "rev-parse", "HEAD")
	id := strings.SplitN(ref, "@", 2)[0]
	r = s.mcp("stella", map[string]any{"action": "finish", "args": []string{ref, "--head", head, "--epoch", fmt.Sprint(receipt.Epoch)}})
	if r.Code != 0 || !strings.Contains(string(r.Output), "FINISHED "+id) {
		t.Fatalf("finish through the tool: exit %d\n%s", r.Code, r.Output)
	}
	// The store says so, read directly by the coordinator.
	if show := s.must("show", id, "--as", "carol"); !strings.Contains(show, head) {
		t.Fatalf("the card does not hold the finished head %s:\n%s", head, show)
	}
}

// hookedNow is a take of a card that does not exist, as ai: nova-sprint refuses it either way, and says "hook in
// first", or "not hooked in" to one that unhooked, only when ai's sprint hook is not current, so its words say whether ai
// is hooked in now.
func (s *scratch) hookedNow(ai string) bool {
	s.t.Helper()
	r := s.mcp(ai, map[string]any{"action": "take", "args": []string{"nothing@1"}})
	out := string(r.Output)
	if r.Code == 0 {
		s.t.Fatalf("a take of no card as %s succeeded:\n%s", ai, out)
	}
	return !strings.Contains(out, "hook in first") && !strings.Contains(out, "not hooked in")
}

// rehookNow is the server's rehook for ai (nexus-sprint rehook, run at its bus hook's HOOK OK), on the scratch sprint.
func (s *scratch) rehookNow(ai string) result {
	s.t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), kRehookDeadline)
	defer cancel()
	r, err := rehook(ctx, ai, s.l, execRun, sleepFor)
	if err != nil {
		s.t.Fatalf("rehook %s: %v", ai, err)
	}
	return r
}

// The AI's own hook kept across a new bus hook, on a real nova-sprint store and real nova-bus hooks
// (models/SprintHook.tla HookSurvivesRestart; tests/server/bus_chat_functional.py sprint-rehook runs the same across
// a real server restart): each AI's bus hook is started again, as a server restart or handover does, which leaves
// every sprint hook stale; the rehook then hooks stella in again as a worker and carol as coordinator, each in the
// role it took, and leaves dave, who unhooked (nova-sprint's unhook clears the row's role and session), unhooked.
func TestFunctionalRehookKeepsEachAIsOwnHook(t *testing.T) {
	s := &scratch{t: t}
	s.setUp()
	// dave, a second friend, beside stella.
	for _, kv := range s.env {
		if dsn, ok := strings.CutPrefix(kv, "NOVA_PG_DSN="); ok {
			s.sh("psql", dsn, "-v", "ON_ERROR_STOP=1", "-q", "-c", `INSERT INTO config.friends (name, harness, model, width, tiers, enabled) VALUES ('dave', 'claude', 'm-dave', 1, 'flash,frontier,heavy,pro', true)`)
		}
	}
	stopCarol := s.busHook("carol")
	s.must("hook", "--as", "carol", "--role", "coordinator")
	s.must("start", "--reason", "scratch", "--as", "carol")
	s.must("identity", "--name", "scratch", "--email", "scratch@sprint.test", "--reason", "scratch", "--as", "carol")
	stops := map[string]func(){"carol": stopCarol}
	for _, ai := range []string{"stella", "dave"} {
		stops[ai] = s.busHook(ai)
		if r := s.mcp(ai, map[string]any{"action": "hook", "args": []string{"--role", "worker"}}); r.Code != 0 || !strings.Contains(string(r.Output), "HOOKED "+ai+" role=worker") {
			t.Fatalf("hook %s through the tool: exit %d\n%s", ai, r.Code, r.Output)
		}
	}
	if r := s.mcp("dave", map[string]any{"action": "unhook"}); r.Code != 0 {
		t.Fatalf("unhook dave through the tool: exit %d\n%s", r.Code, r.Output)
	}
	if !s.hookedNow("stella") || s.hookedNow("dave") {
		t.Fatal("before the new bus hooks: stella should be hooked in and dave not")
	}

	// Every bus hook starts again: nova-sprint now holds each sprint hook stale.
	for _, ai := range []string{"carol", "stella", "dave"} {
		stops[ai]()
		stops[ai] = s.busHook(ai)
	}
	if s.hookedNow("stella") {
		t.Fatal("stella's sprint hook outlived her bus hook with no rehook: the test no longer shows a restart")
	}

	for ai, want := range map[string]string{"stella": "REHOOKED stella role=worker", "carol": "REHOOKED carol role=coordinator", "dave": "REHOOK NONE dave: "} {
		if r := s.rehookNow(ai); r.Code != 0 || !strings.HasPrefix(string(r.Output), want) {
			t.Fatalf("rehook %s: exit %d\n%s", ai, r.Code, r.Output)
		}
	}
	if !s.hookedNow("stella") || s.hookedNow("dave") {
		t.Fatal("after the rehook: stella should be hooked in again and dave still not")
	}
	// Each in its own role: the store's rows, read by carol.
	for ai, role := range map[string]string{"stella": "worker", "carol": "coordinator"} {
		if show := s.must("show", ai, "--as", "carol"); !strings.Contains(show, `"role": "`+role+`"`) {
			t.Fatalf("%s's row does not hold the role %s:\n%s", ai, role, show)
		}
	}
	// A second claim on the same bus hook changes nothing: the hook is current, and nova-sprint says so.
	if r := s.rehookNow("stella"); !strings.HasPrefix(string(r.Output), "REHOOK") || !s.hookedNow("stella") {
		t.Fatalf("a rehook on a current hook: exit %d\n%s", r.Code, r.Output)
	}
}

// A server's swap claims every AI's name at once, so every rehook runs at once, and nova-sprint refuses the
// coordinator's when a worker's is written first (Studio, 2026-12-12 to 2027-01-01): in each of three swaps every AI is
// hooked in again, in its own role.
func TestFunctionalRehookKeepsEveryHookWhenAllRunAtOnce(t *testing.T) {
	s := &scratch{t: t}
	s.setUp()
	workers := []string{"stella", "dave", "erin", "frank"}
	for _, kv := range s.env {
		if dsn, ok := strings.CutPrefix(kv, "NOVA_PG_DSN="); ok {
			for _, w := range workers[1:] {
				s.sh("psql", dsn, "-v", "ON_ERROR_STOP=1", "-q", "-c", `INSERT INTO config.friends (name, harness, model, width, tiers, enabled) VALUES ('`+w+`', 'claude', 'm-`+w+`', 1, 'flash,frontier,heavy,pro', true)`)
			}
		}
	}
	roles := map[string]string{"carol": "coordinator"}
	stops := map[string]func(){"carol": s.busHook("carol")}
	s.must("hook", "--as", "carol", "--role", "coordinator")
	s.must("start", "--reason", "scratch", "--as", "carol")
	s.must("identity", "--name", "scratch", "--email", "scratch@sprint.test", "--reason", "scratch", "--as", "carol")
	for _, w := range workers {
		roles[w], stops[w] = "worker", s.busHook(w)
		if r := s.mcp(w, map[string]any{"action": "hook", "args": []string{"--role", "worker"}}); r.Code != 0 {
			t.Fatalf("hook %s through the tool: exit %d\n%s", w, r.Code, r.Output)
		}
	}
	for swap := 1; swap <= 3; swap++ {
		for ai := range roles {
			stops[ai]()
			stops[ai] = s.busHook(ai)
		}
		var all sync.WaitGroup
		for ai, role := range roles {
			all.Add(1)
			go func() {
				defer all.Done()
				ctx, cancel := context.WithTimeout(context.Background(), kRehookDeadline)
				defer cancel()
				r, err := rehook(ctx, ai, s.l, execRun, sleepFor)
				if err != nil || r.Code != 0 || !strings.HasPrefix(string(r.Output), "REHOOKED "+ai+" role="+role) {
					t.Errorf("swap %d, rehook %s: exit %d, %v\n%s", swap, ai, r.Code, err, r.Output)
				}
			}()
		}
		all.Wait()
	}
}
