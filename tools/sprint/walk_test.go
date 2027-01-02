package main

// The walk that binds call and rehook to models/SprintHook.tla: a seeded random walk of one AI's calls through the
// helper, of the server starting the AI's bus hook again, and of the rehook the server runs when the new hook claims
// the name (rehook.go), against a nova-sprint that keeps the AI's row as nova-sprint does (modules/verbs/hooked.go: a
// row is hooked while its role is set and its session is the bus hook's id now). Each step's state is written as one
// record of SprintHookTraceData.tla, which SprintHookTrace.tla checks is a behaviour of the model
// (tests/model/CMakeLists.txt, tlc_sprint_hook_trace_*). Run alone, the test walks five seeds and checks
// OnlyTheAIHooks and HookSurvivesRestart on its own; with NEXUS_SPRINT_HOOK_TRACE set it writes that file instead
// (NEXUS_TRACE_SEED, NEXUS_TRACE_STEPS, and NEXUS_TRACE_FAULTY=autohook for the helper before 2026-12-01, norehook
// for the server before 2026-12-01, or once for the rehook before 2027-01-02, each of which TLC must reject).

import (
	"context"
	"fmt"
	"math/rand"
	"os"
	"path/filepath"
	"regexp"
	"slices"
	"strconv"
	"strings"
	"testing"
	"time"
)

const walkAI = "rowan"

// kMaxRestarts is the most times the walk starts the AI's bus hook again.
const kMaxRestarts = 8

// sprintRow is nova-sprint's state for the walk's one AI: the bus hook's id now, and the row's role and session; and
// whether the server's new bus hook has yet to claim the name (the server runs the rehook at the claim).
type sprintRow struct {
	bus, session int
	role         string // "none" when unhooked
	claiming     bool
	losing       int // how many of the next hooks lose to another row's write
}

func (s *sprintRow) hooked() bool { return s.role != "none" && s.session == s.bus }

// verbs of the walk: what the AI may ask for, and the model's op for each.
var walkVerbs = []struct{ verb, op, need string }{
	{"show", "read", ""}, {"queue", "read", ""}, {"check", "read", ""}, {"next", "read", ""},
	{"take", "act-worker", "worker"}, {"hold", "act-coordinator", "coordinator"}, {"judge", "act-coordinator", "coordinator"},
}

// run is nova-sprint, for argv as the launcher makes it.
func (s *sprintRow) run(_ context.Context, argv, _ []string, _ string, _ []byte) (result, error) {
	i := slices.IndexFunc(argv, func(a string) bool { return filepath.Base(a) == "nova-sprint" })
	words := argv[i+1:]
	if j := slices.Index(words, "--as"); j >= 0 {
		words = words[:j]
	}
	verb := words[0]
	refuse := func(why string) (result, error) {
		return result{Output: []byte("SPRINT REFUSED " + verb + ": " + why + "\n"), Code: 1}, nil
	}
	hookIn := func(need string) (result, error) {
		named := s.role
		if named == "none" {
			named = need
		}
		return refuse("hook in first: nova-sprint hook --as " + walkAI + " --role " + named)
	}
	switch verb {
	case "help":
		switch words[1] {
		case "take":
			return result{Output: []byte("who: worker or coordinator\n")}, nil
		case "hold", "judge":
			return result{Output: []byte("who: coordinator\n")}, nil
		}
		return result{Output: []byte("who: cold (no sprint hook needed)\n")}, nil
	case "show":
		if len(words) > 1 { // a row, as nova-sprint shows one: no session and no role when not hooked
			role, session := s.role, fmt.Sprintf("bus-%d", s.session)
			if role == "none" {
				role, session = "", ""
			}
			return result{Output: []byte(fmt.Sprintf("{\n  \"name\": %q,\n  \"session\": %q,\n  \"role\": %q\n}\nnext: nova-sprint next --as %s\n", words[1], session, role, walkAI))}, nil
		}
		return result{Output: []byte(verb + ": nothing\n")}, nil
	case "queue", "check", "next":
		return result{Output: []byte(verb + ": nothing\n")}, nil
	case "take":
		if !s.hooked() {
			return hookIn("worker")
		}
		return result{Output: []byte("TAKEN c1@1\n")}, nil
	case "hold", "judge":
		if !s.hooked() {
			return hookIn("coordinator")
		}
		if s.role != "coordinator" {
			return refuse("you are not the coordinator")
		}
		return result{Output: []byte(strings.ToUpper(verb) + " done\n")}, nil
	case "hook":
		r := words[slices.Index(words, "--role")+1]
		if s.role != "none" && s.role != r {
			return refuse("hooked in in another role: unhook first")
		}
		if s.role == r && s.hooked() {
			return refuse("already hooked in on the bus hook you have now")
		}
		if s.losing > 0 {
			s.losing--
			return refuse("the store changed since seq 7: seq 8 wrote row stella's hook: nova-sprint hook --as " + walkAI + " --role " + r + " again")
		}
		s.role, s.session = r, s.bus
		return result{Output: []byte("HOOKED " + walkAI + " role=" + r + "\n")}, nil
	case "unhook":
		if s.role == "none" {
			return refuse("not hooked: nothing to unhook")
		}
		s.role, s.session = "none", 0
		return result{Output: []byte("UNHOOKED " + walkAI + "\n")}, nil
	}
	return refuse("unknown verb")
}

type walkStep struct {
	bus, session         int
	role, op, asked, out string
	claiming             bool
}

var namedHook = regexp.MustCompile(`hook in first: nova-sprint hook --as \S+ --role (worker|coordinator)`)

// oldHelper is the helper before 2026-12-01, the walk's faulty mode: on "hook in first" it ran the hook nova-sprint
// named for the AI (but a worker's for a coordinator's verb) and the verb once more.
func oldHelper(ctx context.Context, s *sprintRow, l launcher, verb, need string, first result) result {
	m := namedHook.FindSubmatch(first.Output)
	if m == nil || (string(m[1]) == "worker" && need == "coordinator") {
		return first
	}
	if hooked, _ := s.run(ctx, l.argv(walkAI, "hook", []string{"--role", string(m[1])}), nil, "", nil); hooked.Code != 0 {
		return hooked
	}
	again, _ := s.run(ctx, l.argv(walkAI, verb, nil), nil, "", nil)
	return again
}

// walk is steps steps from seed; faulty "autohook" runs the helper before 2026-12-01, and "norehook" the server before
// 2026-12-01, which ran no rehook when its new bus hook claimed the name; "once" the rehook before 2027-01-02, which ran
// the hook once, however it was refused.
func walk(t *testing.T, seed int64, steps int, faulty string) []walkStep {
	t.Helper()
	rng := rand.New(rand.NewSource(seed))
	l := testLauncher(t)
	s := &sprintRow{role: "none"}
	trace := []walkStep{{op: "read", asked: "none", out: "ok", role: "none"}}
	for range steps {
		step := walkStep{asked: "none", out: "ok"}
		switch k := rng.Intn(20); {
		case k == 0:
			if s.bus == kMaxRestarts {
				continue
			}
			s.bus++
			s.claiming = true
			step.op = "restart"
		case k < 3:
			if !s.claiming {
				continue
			}
			// The new bus hook claims the name (HOOK OK), and the server runs the rehook as it does (server/bus_sprint.h).
			step.op = "rehook"
			if faulty != "norehook" {
				// Other rows' writes come first up to all but the last try; the AI may unhook between two tries.
				s.losing = rng.Intn(kRehookTries)
				pause := func(context.Context, time.Duration) error {
					trace = append(trace, walkStep{bus: s.bus, session: s.session, role: s.role, op: "lost", asked: "none", out: "refused", claiming: true})
					if faulty == "once" {
						return context.DeadlineExceeded
					}
					if rng.Intn(8) == 0 {
						out := outOf(t, s, l, `{"action":"unhook"}`)
						trace = append(trace, walkStep{bus: s.bus, session: s.session, role: s.role, op: "unhook", asked: "none", out: out, claiming: true})
					}
					return nil
				}
				if _, err := rehook(context.Background(), walkAI, l, s.run, pause); err != nil {
					t.Fatalf("rehook: %v", err)
				}
				s.losing = 0
			}
			s.claiming = false
		case k < 6:
			step.op = "hook"
			step.asked = []string{"worker", "coordinator"}[rng.Intn(2)]
			step.out = outOf(t, s, l, `{"action":"hook","args":["--role","`+step.asked+`"]}`)
		case k < 8:
			step.op = "unhook"
			step.out = outOf(t, s, l, `{"action":"unhook"}`)
		default:
			v := walkVerbs[rng.Intn(len(walkVerbs))]
			step.op = v.op
			body := `{"action":"` + v.verb + `"}`
			r, err := call(context.Background(), caller{Name: walkAI}, strings.NewReader(body), l, s.run)
			if err != nil {
				t.Fatalf("%s: %v", body, err)
			}
			if faulty == "autohook" && r.Code == 1 {
				r = oldHelper(context.Background(), s, l, v.verb, v.need, r)
			}
			if r.Code != 0 {
				step.out = "refused"
			}
			if faulty != "autohook" && r.Code != 0 && namedHook.Match(r.Output) && !strings.Contains(string(r.Output), `nexus_sprint {"action":"hook"`) {
				t.Fatalf("%s: a hook refusal without the AI's own fix:\n%s", body, r.Output)
			}
		}
		step.bus, step.role, step.session, step.claiming = s.bus, s.role, s.session, s.claiming
		trace = append(trace, step)
	}
	return trace
}

func outOf(t *testing.T, s *sprintRow, l launcher, body string) string {
	t.Helper()
	r, err := call(context.Background(), caller{Name: walkAI}, strings.NewReader(body), l, s.run)
	if err != nil {
		t.Fatalf("%s: %v", body, err)
	}
	if r.Code != 0 {
		return "refused"
	}
	return "ok"
}

// changedUnasked is the first step whose row changed on a step that is not the AI's own hook or unhook, nor the
// server's rehook binding the role the row holds to the bus hook now, or -1.
func changedUnasked(trace []walkStep) int {
	for i := 1; i < len(trace); i++ {
		a, b := trace[i-1], trace[i]
		rebound := b.op == "rehook" && a.role == b.role && a.role != "none"
		if (a.role != b.role || a.session != b.session) && b.op != "hook" && b.op != "unhook" && !rebound {
			return i
		}
	}
	return -1
}

// lostHook is the first step after which the new bus hook has claimed the name and a row the AI hooked, and has not
// unhooked, is not hooked (HookSurvivesRestart), or -1.
func lostHook(trace []walkStep) int {
	for i, s := range trace {
		if !s.claiming && s.role != "none" && s.session != s.bus {
			return i
		}
	}
	return -1
}

func traceData(trace []walkStep) string {
	var b strings.Builder
	most := 0
	for _, s := range trace {
		most = max(most, s.bus)
	}
	fmt.Fprintf(&b, "---- MODULE SprintHookTraceData ----\n\\* Written by tools/sprint/walk_test.go TestTraceWalk.\nTraceMaxBus == %d\nTrace == <<\n", most)
	for i, s := range trace {
		sep := ","
		if i == len(trace)-1 {
			sep = ""
		}
		claiming := "FALSE"
		if s.claiming {
			claiming = "TRUE"
		}
		fmt.Fprintf(&b, "  [bus |-> %d, role |-> %q, session |-> %d, op |-> %q, asked |-> %q, out |-> %q, claiming |-> %s]%s\n",
			s.bus, s.role, s.session, s.op, s.asked, s.out, claiming, sep)
	}
	b.WriteString(">>\n====\n")
	return b.String()
}

func TestTraceWalk(t *testing.T) {
	if out := os.Getenv("NEXUS_SPRINT_HOOK_TRACE"); out != "" {
		seed, err1 := strconv.ParseInt(os.Getenv("NEXUS_TRACE_SEED"), 10, 64)
		steps, err2 := strconv.Atoi(os.Getenv("NEXUS_TRACE_STEPS"))
		faulty := os.Getenv("NEXUS_TRACE_FAULTY")
		if err1 != nil || err2 != nil || !slices.Contains([]string{"", "autohook", "norehook", "once"}, faulty) {
			t.Fatalf("NEXUS_TRACE_SEED and NEXUS_TRACE_STEPS are numbers, NEXUS_TRACE_FAULTY empty, autohook, norehook or once")
		}
		if err := os.WriteFile(out, []byte(traceData(walk(t, seed, steps, faulty))), 0o644); err != nil {
			t.Fatal(err)
		}
		return
	}
	for seed := int64(1); seed <= 5; seed++ {
		trace := walk(t, seed, 400, "")
		if i := changedUnasked(trace); i >= 0 {
			t.Fatalf("seed %d: the row changed at step %d, which was not the AI's own hook or unhook", seed, i)
		}
		if i := lostHook(trace); i >= 0 {
			t.Fatalf("seed %d: the AI's own hook was lost at step %d, after the new bus hook claimed its name", seed, i)
		}
		if !slices.ContainsFunc(trace, func(s walkStep) bool { return s.op == "rehook" }) {
			t.Fatalf("seed %d: the walk never started the bus hook again and claimed the name", seed)
		}
		// The reversed walks: the helper before 2026-12-01 changes the row on a step the AI did not ask for, and the
		// server before 2026-12-01 loses the AI's hook with a new bus hook.
		if i := changedUnasked(walk(t, seed, 400, "autohook")); i < 0 {
			t.Fatalf("seed %d: the old helper's walk never hooked the AI in unasked", seed)
		}
		if i := lostHook(walk(t, seed, 400, "norehook")); i < 0 {
			t.Fatalf("seed %d: the old server's walk never lost the AI's hook", seed)
		}
		// The rehook before 2027-01-02 loses it to another row's write.
		if !slices.ContainsFunc(trace, func(s walkStep) bool { return s.op == "lost" }) {
			t.Fatalf("seed %d: no rehook of the walk lost to another row's write", seed)
		}
		if i := lostHook(walk(t, seed, 400, "once")); i < 0 {
			t.Fatalf("seed %d: the walk of the rehook that ran once never lost the AI's hook", seed)
		}
	}
}
