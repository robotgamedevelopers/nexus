package main

// The AI's own sprint hook, kept across a new bus hook (models/SprintHook.tla, Rehook and HookSurvivesRestart).
//
// nova-sprint binds a row's sprint hook to the bus hook it was made on (modules/verbs/hooked.go): the row records the
// session id nova-bus who showed for the name at the hook, and once the bus hook is started again (the Nexus server
// restarted, or the hook process ended and was started again) the row is no longer hooked, whatever its role says. The
// Nexus server keeps an AI's bus hook, not the AI, so before this every server restart unhooked every AI in the sprint:
// next said "not hooked in", no deal reached it, and each AI had to hook in again by hand (Emma and Stella,
// 2026-12-01, after the 0.2.17 install).
//
// So when the server's bus hook for an AI claims its name (nova-bus's HOOK OK, server/bus_listener.h setClaimed), the
// server runs `nexus-sprint rehook <ai> <services.json>`: the AI's row is read (show <ai>, which needs no hook), and
// only a row the AI hooked and has not unhooked since (a role, and a session from an earlier bus hook) is hooked again,
// in the role it holds. A row the AI unhooked has no role and no session (nova-sprint's unhook clears both, as
// functional_test.go TestFunctionalRehookKeepsEachAIsOwnHook shows on a real store; a take-over that moved the seat
// clears the session) and is left alone, as is a row never hooked: Nexus never picks a role or takes a seat for an AI; it
// only keeps the one the AI took.
//
// A coordinator's hook is fenced: nova-sprint refuses it, changing no row, when another row was written since it
// read the store ("the store changed since seq"). A server's swap starts every AI's bus hook at once, so their rehooks
// run together and the coordinator's lost to a worker's at most deploys, leaving the coordinator unhooked until hooked
// in by hand (Studio, 2026-12-12 to 2027-01-01, 42 times). So a hook refused for that alone is run again, from the
// row as it then stands: an AI that unhooked meanwhile is left alone.

import (
	"context"
	"encoding/json"
	"fmt"
	"strings"
	"time"
)

// kRehookDeadline bounds show and the hook together: the hook reads every stream's origin (nova-sprint hook.go
// originsReadable). The server's own wait is longer (server/bus_sprint.h kRehookSeconds).
const kRehookDeadline = 90 * time.Second

// kRehookTries is the most times the hook is run when other rows' writes keep coming first. A swap's other rehooks are
// one a worker, each written once.
const kRehookTries = 8

// kRehookPause is the wait before the second try; each later one waits that much longer than the last.
const kRehookPause = 250 * time.Millisecond

// storeMoved is nova-sprint's refusal of a hook planned on a store another write has changed since (store/apply.go).
const storeMoved = "SPRINT REFUSED hook: the store changed since seq "

// pauser waits d, or returns an error when there is no time left to; the seam the unit tests replace.
type pauser func(ctx context.Context, d time.Duration) error

func sleepFor(ctx context.Context, d time.Duration) error {
	t := time.NewTimer(d)
	defer t.Stop()
	select {
	case <-ctx.Done():
		return ctx.Err()
	case <-t.C:
		return nil
	}
}

// shownRow is the part of `nova-sprint show <row>` the rehook reads (store.Row: role and session, "" when not hooked).
type shownRow struct {
	Name    string `json:"name"`
	Role    string `json:"role"`
	Session string `json:"session"`
}

// rehook hooks ai in again in the role its row holds, when the AI's own hook is still on its row but was made on an
// earlier bus hook. Its output is one line saying what it did and why; a non-zero code is nova-sprint's refusal of the
// hook (one already current is refused as such, and changes nothing). A hook that lost to another row's write is tried
// again, row and all, up to kRehookTries times while pause allows it.
func rehook(ctx context.Context, ai string, l launcher, run runner, pause pauser) (result, error) {
	for try := 1; ; try++ {
		r, moved, err := rehookOnce(ctx, ai, l, run)
		if err != nil && try > 1 {
			return r, fmt.Errorf("try %d, after another row was written first at each one before: %w", try, err)
		}
		if err != nil || !moved {
			return r, err
		}
		if try == kRehookTries || pause(ctx, time.Duration(try)*kRehookPause) != nil {
			// Before the refusal, which the server's log may cut short.
			r.Output = []byte(strings.Replace(string(r.Output), ": ", fmt.Sprintf(" (tries: %d): ", try), 1))
			return r, nil
		}
	}
}

// rehookOnce reads the row and runs its hook once; moved is true when the hook was refused only because another write
// came first.
func rehookOnce(ctx context.Context, ai string, l launcher, run runner) (r result, moved bool, err error) {
	if !aiName.MatchString(ai) {
		return result{}, false, fmt.Errorf("%q is not a nova-bus name", ai)
	}
	env := actingEnv(l, ai)
	shown, err := run(ctx, l.argv(ai, "show", []string{ai}), env, l.Dir, nil)
	if err != nil {
		return result{}, false, err
	}
	if shown.Code != 0 {
		return result{Output: []byte("REHOOK NONE " + ai + ": its sprint row does not read (" + firstLine(shown.Output) + ")\n")}, false, nil
	}
	_, object, _ := body(shown.Output)
	var row shownRow
	if object == nil || json.Unmarshal(object, &row) != nil || row.Name != ai {
		return result{Output: []byte("REHOOK NONE " + ai + ": show printed no row of " + ai + "\n")}, false, nil
	}
	if row.Role != "worker" && row.Role != "coordinator" {
		return result{Output: []byte("REHOOK NONE " + ai + ": not hooked in to the sprint\n")}, false, nil
	}
	if row.Session == "" {
		return result{Output: []byte("REHOOK NONE " + ai + ": unhooked (role " + row.Role + " kept, no session)\n")}, false, nil
	}
	hooked, err := run(ctx, l.argv(ai, "hook", []string{"--role", row.Role}), env, l.Dir, nil)
	if err != nil {
		return result{}, false, err
	}
	if hooked.Code != 0 {
		return result{Output: []byte("REHOOK REFUSED " + ai + " role=" + row.Role + ": " + firstLine(hooked.Output) + "\n"), Code: hooked.Code}, lostRace(hooked.Output), nil
	}
	return result{Output: []byte("REHOOKED " + ai + " role=" + row.Role + " (its own hook, on the bus hook started again)\n")}, false, nil
}

// lostRace says whether a refused hook's output is storeMoved.
func lostRace(out []byte) bool {
	for _, l := range strings.Split(string(out), "\n") {
		if strings.HasPrefix(strings.TrimSpace(l), storeMoved) {
			return true
		}
	}
	return false
}

// actingEnv is the launcher's environment with ai as the acting name, its bus hook kept by the Nexus server.
func actingEnv(l launcher, ai string) []string {
	return append(append([]string(nil), l.Env...), "NOVA_SPRINT_AS="+ai, "NOVA_SPRINT_BUS_OWNER=nexus-server")
}

// firstLine is out's first non-empty line, at most 200 bytes.
func firstLine(out []byte) string {
	for _, l := range strings.Split(string(out), "\n") {
		if l = strings.TrimSpace(l); l != "" {
			if len(l) > 200 {
				l = l[:200]
			}
			return l
		}
	}
	return "no output"
}
