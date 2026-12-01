package main

// The walk whose traces models/SprintDetachTrace.tla checks against models/SprintDetach.tla: one AI's calls of up
// through call, the helper's own code, its run files in a directory of the test's own, with a detacher whose runs end,
// or whose runners are ended, when the walk says (no process, no real time). The state after each step is read off
// the files (run) and the calls' answers (open, ends, told, last).
//
// ctest's model tests run it with NEXUS_SPRINT_WALK_SEED, _STEPS, _OUT and _FAULTY (twice: a helper that starts a
// run on every call; told: one that keeps an ended run's files once told), through tests/model/tlc.cmake GOTESTWALK.
// Run plainly, it walks seed 1 and checks the model's invariants on the walk itself.

import (
	"context"
	"fmt"
	"math/rand/v2"
	"os"
	"strconv"
	"strings"
	"testing"
	"time"
)

type detachState struct {
	run              string
	open, ends, told int
	last             string
	n                int
}

func (s detachState) tla() string {
	return fmt.Sprintf(`[run |-> %q, open |-> %d, ends |-> %d, told |-> %d, last |-> %q, n |-> %d]`, s.run, s.open, s.ends, s.told, s.last, s.n)
}

func detachWalk(t *testing.T, seed uint64, steps int, faulty string) []detachState {
	oldDetach, oldKnown, oldClear := detach, runKnown, clearEnded
	t.Cleanup(func() { detach, runKnown, clearEnded = oldDetach, oldKnown, oldClear })
	switch faulty {
	case "":
	case "twice":
		runKnown = func(runFiles) bool { return false }
	case "told":
		clearEnded = func(runFiles) {}
	default:
		t.Fatalf("unknown fault %q", faulty)
	}
	rng := rand.New(rand.NewPCG(seed, 0xde7ac4))
	c := withRuns(t, "emma")
	f := runFiles{base: c.Runs + "/emma.up"}
	living := map[int]bool{}
	next, started, endsNow := 100, false, false
	detach = detacher{
		start: func(f runFiles, _, _ []string, _ string) (int, error) {
			next++
			started = true
			living[next] = true
			_ = os.WriteFile(f.log(), []byte("step 1: ok\n"), 0o600)
			return next, os.WriteFile(f.pid(), []byte(strconv.Itoa(next)+"\n"), 0o600)
		},
		alive: func(pid int) bool { return living[pid] },
		wait: func(_ context.Context, f runFiles, _ time.Duration) bool {
			if !endsNow {
				return false
			}
			_ = os.WriteFile(f.log(), []byte("UP 10/10\n"), 0o600)
			return os.WriteFile(f.exit(), []byte("0\n"), 0o600) == nil
		},
	}
	pidOf := func() int {
		b, _ := os.ReadFile(f.pid())
		p, _ := strconv.Atoi(strings.TrimSpace(string(b)))
		return p
	}
	s := detachState{run: "none", last: "none"}
	look := func() {
		_, exitErr := os.Stat(f.exit())
		_, pidErr := os.Stat(f.pid())
		switch {
		case exitErr == nil:
			s.run = "ended"
		case pidErr == nil && living[pidOf()]:
			s.run = "running"
		case pidErr == nil:
			s.run = "gone"
		default:
			s.run = "none"
		}
	}
	states := []detachState{s}
	for s.n < steps {
		look()
		s.n++
		s.last = "none"
		switch k := rng.IntN(4); {
		case k <= 1: // Call
			started, endsNow = false, rng.IntN(2) == 0
			r, err := call(context.Background(), c, strings.NewReader(`{"action":"up"}`), testLauncher(t), (&fake{}).run)
			if err != nil {
				t.Fatal(err)
			}
			out := string(r.Output)
			switch {
			case started && strings.Contains(out, "still running after"):
				s.last, s.open = "started-running", s.open+1
			case started:
				s.last, s.ends, s.told = "started-ended", s.ends+1, s.told+1
			case strings.Contains(out, "is still running"):
				s.last = "running"
			case strings.Contains(out, "has ended"):
				s.last, s.open, s.told = "ended", s.open-1, s.told+1
			case strings.Contains(out, "ended with no exit status"):
				s.last, s.open = "gone", s.open-1
			default:
				t.Fatalf("an answer the walk does not know:\n%s", out)
			}
		case k == 2 && s.run == "running": // End
			_ = os.WriteFile(f.exit(), []byte("0\n"), 0o600)
			s.ends++
		case k == 3 && s.run == "running": // Die
			living[pidOf()] = false
		default:
			s.n--
			continue
		}
		look()
		states = append(states, s)
	}
	return states
}

func TestSprintDetachWalk(t *testing.T) {
	seed, steps, out, faulty := uint64(1), 200, t.TempDir()+"/SprintDetachTraceData.tla", ""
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
	states := detachWalk(t, seed, steps, faulty)
	var b strings.Builder
	fmt.Fprintf(&b, "---- MODULE SprintDetachTraceData ----\nEXTENDS Integers\n\\* Written by tools/sprint/walk_detach_test.go (seed %d, steps %d%s).\n", seed, steps, map[bool]string{true: ", faulty " + faulty, false: ""}[faulty != ""])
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
	seen := map[string]bool{}
	for _, s := range states {
		if s.open > 1 || (s.open == 1) != (s.run != "none") || s.told > s.ends {
			t.Fatalf("a state the model forbids: %+v", s)
		}
		seen[s.last] = true
	}
	for _, want := range []string{"started-ended", "started-running", "running", "ended", "gone"} {
		if !seen[want] {
			t.Fatalf("the walk never reached %s: %v", want, seen)
		}
	}
}
