package main

// The walk whose traces models/SprintRehookTrace.tla checks against models/SprintRehook.tla: one AI's calls through
// call, the helper's own code, with its record in a directory of the test's own, over a fake nova-sprint that keeps
// the row's hook as nova-sprint does (and answers a row with no hook as nova-sprint before #865 did, or after), and the
// server's bus restarts and the coordinator's changes around them. Each state is written as the spec's variables.
//
// ctest's model tests run it with NEXUS_SPRINT_WALK_SEED, _STEPS, _OUT (the TLA+ module to write) and _FAULTY (any:
// a helper that hooks in on any "hook in first", read: one that hooks in for reads too), through tests/model/tlc.cmake
// GOTESTWALK. Run plainly (go test), it walks seed 1 and checks the model's invariants on the walk itself.

import (
	"context"
	"fmt"
	"math/rand/v2"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"testing"
)

type walkState struct {
	sprint, record, own string
	fresh               bool
	kind, said, role    string
	ran                 bool
	n                   int
}

func (s walkState) tla() string {
	return fmt.Sprintf(`[sprint |-> %q, fresh |-> %s, record |-> %q, own |-> %q, last |-> [kind |-> %q, said |-> %q, role |-> %q, ran |-> %s], n |-> %d]`,
		s.sprint, tlaBool(s.fresh), s.record, s.own, s.kind, s.said, s.role, tlaBool(s.ran), s.n)
}

func tlaBool(b bool) string {
	if b {
		return "TRUE"
	}
	return "FALSE"
}

type walker struct {
	t      *testing.T
	rng    *rand.Rand
	c      caller
	s      walkState
	states []walkState
}

const walkAI = "ai"

func (w *walker) pick(n int) int { return w.rng.IntN(n) }

func (w *walker) recorded() string {
	if r := recordedRole(w.c.Hooks, walkAI); r != "" {
		return r
	}
	return "none"
}

// do runs one call through the helper; answer is the fake nova-sprint's first answer to the verb.
func (w *walker) do(body string, answer func() result) {
	w.t.Helper()
	verbRuns := 0
	f := func(_ context.Context, argv, _ []string, _ string, _ []byte) (result, error) {
		i := slices.Index(argv, "/h/.local/bin/nova-sprint")
		switch argv[i+1] {
		case "help":
			if slices.Contains(argv, "hold") {
				return result{Output: []byte("who: coordinator\n")}, nil
			}
			return result{Output: []byte("who: worker or coordinator\n")}, nil
		case "hook":
			if w.s.kind == "hook" {
				return answer(), nil
			}
			// The helper's own hook, after "hook in first": taken or refused.
			w.s.ran = true
			if w.pick(4) == 0 {
				return result{Output: []byte("SPRINT REFUSED hook: ai is not on the bus\n"), Code: 1}, nil
			}
			w.s.sprint, w.s.fresh = roleArg(argv), true
			return result{Output: []byte("HOOKED ai\n")}, nil
		}
		verbRuns++
		if verbRuns == 1 {
			return answer(), nil
		}
		return result{Output: []byte("ok\n")}, nil
	}
	detach = inProcessDetacher(f)
	if _, err := call(context.Background(), w.c, strings.NewReader(body), testLauncher(w.t), f); err != nil {
		w.t.Fatalf("%s: %v", body, err)
	}
}

func (w *walker) step() {
	s := &w.s
	s.n++
	s.ran = false
	s.role = "none"
	s.said = "ok"
	roles := []string{"worker", "coordinator"}
	switch w.pick(9) {
	case 0, 1: // Hook(r)
		r := roles[w.pick(2)]
		s.kind, s.role = "hook", r
		w.do(`{"action":"hook","args":["--role","`+r+`"]}`, func() result {
			switch {
			case w.pick(5) == 0:
				s.said = "other"
				return result{Output: []byte("SPRINT REFUSED hook: ai is not on the bus\n"), Code: 1}
			case s.sprint == "none" || s.sprint == r && !s.fresh:
				s.sprint, s.fresh, s.own = r, true, r
				return result{Output: []byte("HOOKED ai role=" + r + "\n")}
			case s.sprint == r:
				s.said, s.own = "already", r
				return result{Output: []byte("SPRINT REFUSED hook: ai is already hooked in as " + r + ": nova-sprint next --as ai\n"), Code: 1}
			}
			s.said = "other"
			return result{Output: []byte("SPRINT REFUSED hook: hooked in in another role\n"), Code: 1}
		})
	case 2: // Unhook
		s.kind = "unhook"
		w.do(`{"action":"unhook"}`, func() result {
			s.own = "none"
			if s.sprint != "none" && w.pick(4) != 0 {
				s.sprint = "none"
				return result{Output: []byte("UNHOOKED ai\n")}
			}
			s.said = "other"
			return result{Output: []byte("SPRINT REFUSED unhook: no hook\n"), Code: 1}
		})
	case 3: // Up
		s.kind = "up"
		w.do(`{"action":"up"}`, func() result {
			if w.pick(2) == 0 {
				s.said = "other"
				return result{Output: []byte("SPRINT REFUSED up: step 1\n"), Code: 1}
			}
			s.role, s.sprint, s.fresh, s.own = "coordinator", "coordinator", true, "coordinator"
			return result{Output: []byte("UP\n")}
		})
	case 4, 5, 6: // Call(k)
		kinds := []struct{ kind, body string }{
			{"read", `{"action":"policy show"}`}, {"read", `{"action":"identity"}`}, {"read", `{"action":"next"}`},
			{"act", `{"action":"take","args":["c1@1"]}`}, {"act", `{"action":"finish","args":["c1@1"]}`},
			{"coord", `{"action":"hold","args":["kim","--reason","y"]}`},
		}
		k := kinds[w.pick(len(kinds))]
		s.kind = k.kind
		w.do(k.body, func() result {
			switch {
			case s.sprint == "none" && w.pick(2) == 0:
				s.said = "not"
				return result{Output: []byte("SPRINT REFUSED x: ai is not hooked in to the sprint: nova-sprint hook --as ai --role worker\n"), Code: 1}
			case s.sprint == "none":
				s.said, s.role = "first", roles[w.pick(2)]
			case !s.fresh:
				s.said, s.role = "first", s.sprint
			default:
				return result{Output: []byte("ok\n")}
			}
			return result{Output: []byte("SPRINT REFUSED x: hook in first: nova-sprint hook --as ai --role " + s.role + "\n"), Code: 1}
		})
	case 7: // BusRestart, Removed, or Elsewhere(r) when neither can happen
		s.kind = "env"
		switch {
		case s.fresh && (s.sprint == "none" || w.pick(2) == 0):
			s.fresh = false
		case s.sprint != "none":
			s.sprint = "none"
		default:
			r := roles[w.pick(2)]
			s.role, s.sprint, s.fresh = r, r, true
		}
	case 8: // Elsewhere(r)
		r := roles[w.pick(2)]
		s.kind, s.role, s.sprint, s.fresh = "env", r, r, true
	}
	s.record = w.recorded()
	w.states = append(w.states, *s)
}

func rehookWalk(t *testing.T, seed uint64, steps int, faulty string) []walkState {
	switch faulty {
	case "":
	case "any":
		decide = func(string, []string, string, string) string { return "" }
	case "read":
		decide = func(verb string, args []string, recorded, role string) string {
			return rehookRefusal("take", nil, recorded, role)
		}
	default:
		t.Fatalf("unknown fault %q", faulty)
	}
	old := detach
	t.Cleanup(func() { decide, detach = rehookRefusal, old })
	w := &walker{t: t, rng: rand.New(rand.NewPCG(seed, 0x5eed)), c: withRuns(t, walkAI)}
	w.s = walkState{sprint: "none", record: "none", own: "none", fresh: true, kind: "start", said: "ok", role: "none"}
	w.states = []walkState{w.s}
	for w.s.n < steps {
		w.step()
	}
	return w.states
}

func TestSprintRehookWalk(t *testing.T) {
	seed, steps, out, faulty := uint64(1), 200, filepath.Join(t.TempDir(), "SprintRehookTraceData.tla"), ""
	if v := os.Getenv("NEXUS_SPRINT_WALK_SEED"); v != "" {
		var err error
		if seed, err = strconv.ParseUint(v, 10, 64); err != nil {
			t.Fatal(err)
		}
		if steps, err = strconv.Atoi(os.Getenv("NEXUS_SPRINT_WALK_STEPS")); err != nil {
			t.Fatal(err)
		}
		out, faulty = os.Getenv("NEXUS_SPRINT_WALK_OUT"), os.Getenv("NEXUS_SPRINT_WALK_FAULTY")
	}
	states := rehookWalk(t, seed, steps, faulty)
	var b strings.Builder
	fmt.Fprintf(&b, "---- MODULE SprintRehookTraceData ----\nEXTENDS Naturals\n\\* Written by tools/sprint/walk_test.go (seed %d, steps %d%s).\n", seed, steps, map[bool]string{true: ", faulty " + faulty, false: ""}[faulty != ""])
	fmt.Fprintf(&b, "TraceSteps == %d\nTrace == <<\n", steps)
	for i, s := range states {
		if i > 0 {
			b.WriteString(",\n")
		}
		b.WriteString(s.tla())
	}
	b.WriteString("\n>>\n====\n")
	if err := os.WriteFile(out, []byte(b.String()), 0o644); err != nil {
		t.Fatal(err)
	}
	if faulty != "" {
		return
	}
	// The model's invariants, on the walk itself.
	seen := map[string]bool{}
	for _, s := range states {
		if s.ran && (s.own == "none" || s.own != s.role || s.kind == "read" || s.role == "worker" && s.kind == "coord") {
			t.Fatalf("a hook the model forbids: %+v", s)
		}
		if s.record != s.own {
			t.Fatalf("the record is not the AI's own choice: %+v", s)
		}
		seen[s.kind+"/"+s.said+"/"+tlaBool(s.ran)] = true
	}
	for _, want := range []string{"act/first/TRUE", "read/first/FALSE", "act/not/FALSE", "hook/already/FALSE"} {
		if !seen[want] {
			t.Fatalf("the walk never reached %s: %v", want, seen)
		}
	}
}
