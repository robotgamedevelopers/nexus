package main

import (
	"context"
	"errors"
	"slices"
	"strings"
	"testing"
	"time"
)

// shownRowOut is nova-sprint show <row> as it prints a row: an UNSEEN line for a coordinator, the row as JSON, the
// next line.
func shownRowOut(name, role, session string) result {
	return result{Output: []byte("UNSEEN 2 judgements open, oldest 3h: " + kUnseenUpstreamFix + "\n{\n  \"name\": \"" + name +
		"\",\n  \"state\": \"idle\",\n  \"session\": \"" + session + "\",\n  \"role\": \"" + role + "\",\n  \"held\": false\n}\nnext: nova-sprint next --as " + name + "\n")}
}

func rehookWith(t *testing.T, f *fake, ai string) (result, error) {
	t.Helper()
	r, err, _ := rehookPausing(t, f, ai, nil)
	return r, err
}

// rehookPausing is the rehook with its pauses recorded, none of them waited; refusePause ends them as a deadline would.
func rehookPausing(t *testing.T, f *fake, ai string, refusePause error) (result, error, []time.Duration) {
	t.Helper()
	var pauses []time.Duration
	r, err := rehook(context.Background(), ai, testLauncher(t), f.run, func(_ context.Context, d time.Duration) error {
		pauses = append(pauses, d)
		return refusePause
	})
	return r, err, pauses
}

// lostTo is nova-sprint's refusal of emma's hook when another row was written first, as the Studio's log has it.
func lostTo(row string) result {
	return result{Output: []byte("SPRINT REFUSED hook: the store changed since seq 712995: seq 712996 wrote row " + row +
		"'s hook: nova-sprint hook --as emma --role coordinator again\n"), Code: 1}
}

// Emma, 2027-01-01: after a swap every AI's rehook ran at once, a worker's was written first, and hers was refused and
// never run again.
func TestRehookRunsAgainWhenAnotherRowWasWrittenFirst(t *testing.T) {
	row := shownRowOut("emma", "coordinator", "bus-old")
	f := &fake{answers: []result{row, lostTo("johnny"), row, lostTo("stella"), row, {Output: []byte("HOOKED emma role=coordinator\n")}}}
	r, err, pauses := rehookPausing(t, f, "emma", nil)
	if err != nil || r.Code != 0 || !strings.HasPrefix(string(r.Output), "REHOOKED emma role=coordinator") {
		t.Fatalf("rehook: %q %d %v", r.Output, r.Code, err)
	}
	if len(f.calls) != 6 || !slices.Equal(pauses, []time.Duration{kRehookPause, 2 * kRehookPause}) {
		t.Fatalf("%d calls, pauses %v", len(f.calls), pauses)
	}
}

// An AI that unhooked between two tries stays unhooked.
func TestRehookRunsNoSecondHookForAnAIThatUnhookedMeanwhile(t *testing.T) {
	f := &fake{answers: []result{shownRowOut("emma", "coordinator", "bus-old"), lostTo("johnny"), shownRowOut("emma", "", "")}}
	r, err := rehookWith(t, f, "emma")
	if err != nil || r.Code != 0 || !strings.HasPrefix(string(r.Output), "REHOOK NONE emma") || len(f.calls) != 3 {
		t.Fatalf("rehook: %q %d %v, %d calls", r.Output, r.Code, err, len(f.calls))
	}
}

// A try that cannot run ends the rehook, and its error says the earlier tries were lost.
func TestRehookSaysWhatCameBeforeATryThatCouldNotRun(t *testing.T) {
	f := &fake{answers: []result{shownRowOut("emma", "coordinator", "bus-old"), lostTo("johnny")}}
	ended := errors.New("nova-sprint did not finish within 80s and was ended")
	calls := 0
	run := func(ctx context.Context, argv, env []string, dir string, stdin []byte) (result, error) {
		if calls++; calls > 2 {
			return result{}, ended
		}
		return f.run(ctx, argv, env, dir, stdin)
	}
	_, err := rehook(context.Background(), "emma", testLauncher(t), run, func(context.Context, time.Duration) error { return nil })
	if !errors.Is(err, ended) || !strings.HasPrefix(err.Error(), "try 2, after another row was written first") {
		t.Fatalf("err %v", err)
	}
}

// A store that never stands still, or a deadline, ends the tries, and the refusal is said with how many there were.
func TestRehookGivesUpSayingHowOftenItTried(t *testing.T) {
	var answers []result
	for range kRehookTries {
		answers = append(answers, shownRowOut("emma", "coordinator", "bus-old"), lostTo("johnny"))
	}
	f := &fake{answers: answers}
	r, err, pauses := rehookPausing(t, f, "emma", nil)
	if err != nil || r.Code != 1 || !strings.HasPrefix(string(r.Output), "REHOOK REFUSED emma role=coordinator (tries: 8): SPRINT REFUSED hook: the store changed") || len(f.calls) != 2*kRehookTries || len(pauses) != kRehookTries-1 {
		t.Fatalf("rehook: %q %d %v, %d calls, %d pauses", r.Output, r.Code, err, len(f.calls), len(pauses))
	}
	f = &fake{answers: answers[:2]}
	r, err, _ = rehookPausing(t, f, "emma", context.DeadlineExceeded)
	if err != nil || r.Code != 1 || !strings.HasPrefix(string(r.Output), "REHOOK REFUSED emma role=coordinator (tries: 1): ") || len(f.calls) != 2 {
		t.Fatalf("rehook at its deadline: %q %d %v, %d calls", r.Output, r.Code, err, len(f.calls))
	}
}

// Emma, 2026-12-01: the 0.2.17 install restarted the server, her bus hook's session changed, and next said she was
// not hooked in until she hooked in again by hand. Her row still holds her role and the old session: the rehook hooks
// her in again in that role, as her, with nothing from her.
func TestRehookKeepsTheAIsOwnHookAcrossANewBusHook(t *testing.T) {
	f := &fake{answers: []result{shownRowOut("emma", "coordinator", "bus-old"), {Output: []byte("HOOKED emma role=coordinator\n")}}}
	r, err := rehookWith(t, f, "emma")
	if err != nil || r.Code != 0 || !strings.HasPrefix(string(r.Output), "REHOOKED emma role=coordinator") {
		t.Fatalf("rehook: %q %d %v", r.Output, r.Code, err)
	}
	if len(f.calls) != 2 {
		t.Fatalf("calls %d, want show then hook", len(f.calls))
	}
	show, hook := f.calls[0], f.calls[1]
	if !slices.Equal(show.argv[len(show.argv)-4:], []string{"show", "emma", "--as", "emma"}) {
		t.Fatalf("show argv %q", show.argv)
	}
	if !slices.Equal(hook.argv[len(hook.argv)-5:], []string{"hook", "--role", "coordinator", "--as", "emma"}) {
		t.Fatalf("hook argv %q", hook.argv)
	}
	for _, c := range f.calls {
		if !slices.Contains(c.env, "NOVA_SPRINT_AS=emma") || !slices.Contains(c.env, "NOVA_SPRINT_BUS_OWNER=nexus-server") {
			t.Fatalf("env %q", c.env)
		}
	}
}

// A worker is hooked in again as a worker, never as anything else.
func TestRehookKeepsAWorkersRole(t *testing.T) {
	f := &fake{answers: []result{shownRowOut("stella", "worker", "bus-old"), {Output: []byte("HOOKED stella role=worker\n")}}}
	if r, err := rehookWith(t, f, "stella"); err != nil || r.Code != 0 {
		t.Fatalf("rehook: %q %v", r.Output, err)
	}
	if hook := f.calls[1].argv; !slices.Contains(hook, "worker") || slices.Contains(hook, "coordinator") {
		t.Fatalf("hook argv %q", hook)
	}
}

// Nexus never hooks in an AI that unhooked (its row keeps the role, with no session: nova-sprint's unhook and a
// take-over clear it; Rowan, 2026-12-01, retaken as coordinator mid-handover), nor one never hooked in.
func TestRehookLeavesAnUnhookedOrNeverHookedRowAlone(t *testing.T) {
	for _, row := range []result{shownRowOut("rowan", "coordinator", ""), shownRowOut("rowan", "", ""), shownRowOut("rowan", "", "bus-old")} {
		f := &fake{answers: []result{row}}
		r, err := rehookWith(t, f, "rowan")
		if err != nil || r.Code != 0 || !strings.HasPrefix(string(r.Output), "REHOOK NONE rowan") {
			t.Fatalf("rehook of %q: %q %d %v", row.Output, r.Output, r.Code, err)
		}
		if len(f.calls) != 1 {
			t.Fatalf("rehook of %q ran %d calls, want show alone", row.Output, len(f.calls))
		}
	}
}

// A show that is refused, or prints no row of this AI, hooks no one.
func TestRehookHooksNoOneWithoutTheRow(t *testing.T) {
	for _, shown := range []result{
		{Output: []byte("SPRINT REFUSED show: no card, stream or row emma\n"), Code: 1},
		{Output: []byte("{\n  \"epoch\": 8\n}\nnext: x\n")},
		shownRowOut("stella", "worker", "bus-old"),
		{Output: []byte("not json\n")},
	} {
		f := &fake{answers: []result{shown}}
		r, err := rehookWith(t, f, "emma")
		if err != nil || r.Code != 0 || !strings.HasPrefix(string(r.Output), "REHOOK NONE emma") || len(f.calls) != 1 {
			t.Fatalf("rehook on %q: %q %d %v, %d calls", shown.Output, r.Output, r.Code, err, len(f.calls))
		}
	}
}

// nova-sprint's refusal of the hook (a hook already current, another coordinator seated) is said, with its status.
func TestRehookSaysARefusedHook(t *testing.T) {
	f := &fake{answers: []result{shownRowOut("emma", "coordinator", "bus-old"),
		{Output: []byte("SPRINT REFUSED hook: the sprint has a coordinator, rowan\n"), Code: 1}}}
	r, err := rehookWith(t, f, "emma")
	if err != nil || r.Code != 1 || len(f.calls) != 2 || !strings.Contains(string(r.Output), "REHOOK REFUSED emma role=coordinator: SPRINT REFUSED hook: the sprint has a coordinator") {
		t.Fatalf("rehook: %q %d %v", r.Output, r.Code, err)
	}
}

func TestRehookRefusesANameNotOnTheBus(t *testing.T) {
	f := &fake{}
	if _, err := rehookWith(t, f, "--as=x"); err == nil || len(f.calls) != 0 {
		t.Fatalf("err %v, %d calls", err, len(f.calls))
	}
}
