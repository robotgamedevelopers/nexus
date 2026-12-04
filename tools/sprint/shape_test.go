package main

import (
	"encoding/json"
	"fmt"
	"slices"
	"strings"
	"testing"

	"nexus.local/capabilities"
)

// bigSnapshot is show's whole snapshot as nova-sprint prints it (store.Snapshot with each card's brief), with cards
// cards of about 2 KB each, behind an unseen-messages line and before the next line.
func bigSnapshot(cards int) string {
	snap := map[string]any{
		"Seq": 912, "Epoch": 3, "Policy": 2, "Stopped": false, "StopReason": "",
		"Identity": map[string]string{"name": "sprint-bot", "email": "bot@example.invalid"},
		"Streams":  map[string]any{"nexus": map[string]any{"name": "nexus", "pos": 1}, "schema": map[string]any{"name": "schema", "pos": 0, "held": true}},
		"Rows": map[string]any{
			"stella": map[string]any{"name": "stella", "state": "up", "role": "worker"},
			"emma":   map[string]any{"name": "emma", "state": "up", "role": "coordinator"},
		},
		"Judgements": map[string]any{"j1": map[string]any{"id": "j1", "state": "open"}, "j2": map[string]any{"id": "j2", "state": "answered"}},
	}
	all := map[string]any{}
	for i := range cards {
		state := []string{"ready", "working", "landed"}[i%3]
		all[fmt.Sprintf("c%d", i)] = map[string]any{"id": fmt.Sprintf("c%d", i), "stream": "nexus", "state": state, "brief": strings.Repeat("x", 2000)}
		all[fmt.Sprintf("c%d.r", i)] = map[string]any{"id": fmt.Sprintf("c%d.r", i), "of": fmt.Sprintf("c%d", i), "stream": "nexus", "state": "done"}
	}
	snap["Cards"] = all
	b, _ := json.MarshalIndent(snap, "", "  ")
	return "UNSEEN 2 messages: nova-sprint next\n" + string(b) + "\nnext: nova-sprint next --as stella\n"
}

func bigQueue(n int) string {
	var b strings.Builder
	for i := range n {
		fmt.Fprintf(&b, "c%d stream=%s state=%s priority=normal tier=pro needs=- holders=-\n", i, []string{"nexus", "schema"}[i%2], []string{"ready", "waiting"}[i%3/2])
	}
	return b.String() + "next: nova-sprint show <card>\n"
}

// show and queue come back as a summary under the cap by default, and whole with full (the 2026-12-01 dogfood: show
// about 1 MB and queue about 210 KB, from Muse and Codex alike).
func TestShowAndQueueAreSummariesUnlessFull(t *testing.T) {
	snap, queue := bigSnapshot(500), bigQueue(3000)
	if len(snap) < 1<<20 || len(queue) < 200<<10 {
		t.Fatalf("fixtures too small: %d %d", len(snap), len(queue))
	}
	for _, c := range []struct {
		body, out string
		want      []string
	}{
		{`{"action":"show"}`, snap, []string{"UNSEEN 2 messages", "sprint epoch=3 seq=912", "identity: sprint-bot <bot@example.invalid>",
			"streams (2): schema(held) nexus", "rows (2): emma:coordinator/up stella:worker/up", "cards (1000): producers ready=167 working=167 landed=166; consumers done=500",
			"judgements (2): answered=1 open=1", "full: true", "next: nexus_sprint {\"action\":\"next\"}"}},
		{`{"action":"queue"}`, queue, []string{"queue: 3000 producers", "by state: ready=2000 waiting=1000", "by stream: nexus=1500 schema=1500",
			"first 40 in deal order:", "c39 stream=schema", "full: true", "--stream", "next: nexus_sprint {\"action\":\"show\",\"args\":[\"<card>\"]}"}},
	} {
		f := &fake{answers: []result{{Output: []byte(c.out)}}}
		r, err := callWith(t, f, "stella", c.body)
		if err != nil || r.Code != 0 {
			t.Fatalf("%s: %v %+v", c.body, err, r.Code)
		}
		if len(r.Output) > kSummaryCap {
			t.Errorf("%s: %d bytes, over the %d cap", c.body, len(r.Output), kSummaryCap)
		}
		for _, w := range c.want {
			if !strings.Contains(string(r.Output), w) {
				t.Errorf("%s: lacks %q:\n%s", c.body, w, r.Output)
			}
		}
		if strings.Contains(string(r.Output), "c40 stream=") {
			t.Errorf("%s: lists more than the first 40", c.body)
		}
		// The verb ran as nova-sprint has it: no argument added or taken away.
		if got := f.calls[0].argv[len(f.calls[0].argv)-3:]; got[0] != strings.Fields(c.body[11:])[0][:len(got[0])] || !slices.Equal(got[1:], []string{"--as", "stella"}) {
			t.Errorf("%s: argv %q", c.body, f.calls[0].argv)
		}
		full := strings.Replace(c.body, "}", `,"full":true}`, 1)
		f = &fake{answers: []result{{Output: []byte(c.out)}}}
		if r, err := callWith(t, f, "stella", full); err != nil || string(r.Output) != inNexusHints(c.out) {
			t.Errorf("%s: not whole (%d of %d bytes), %v", full, len(r.Output), len(c.out), err)
		}
	}

	// A small answer, and one record, come back as nova-sprint printed them.
	for _, c := range []struct{ body, out string }{
		{`{"action":"queue"}`, bigQueue(3)},
		{`{"action":"show","args":["c1"]}`, "{\n  \"id\": \"c1\"\n}\nnext: nova-sprint next --as stella\n"},
	} {
		f := &fake{answers: []result{{Output: []byte(c.out)}}}
		if r, _ := callWith(t, f, "stella", c.body); string(r.Output) != inNexusHints(c.out) {
			t.Errorf("%s: changed:\n%s", c.body, r.Output)
		}
	}
	// A queue under the cap but longer than the summary's list is a summary too: the full list only when asked.
	f := &fake{answers: []result{{Output: []byte(bigQueue(kQueueLines + 1))}}}
	if r, _ := callWith(t, f, "stella", `{"action":"queue"}`); !strings.Contains(string(r.Output), fmt.Sprintf("queue: %d producers", kQueueLines+1)) ||
		strings.Contains(string(r.Output), fmt.Sprintf("c%d stream=", kQueueLines)) {
		t.Errorf("a queue of %d producers is not a summary:\n%s", kQueueLines+1, r.Output)
	}
	f = &fake{answers: []result{{Output: []byte(bigQueue(kQueueLines))}}}
	if r, _ := callWith(t, f, "stella", `{"action":"queue"}`); string(r.Output) != inNexusHints(bigQueue(kQueueLines)) {
		t.Errorf("a queue of %d producers changed:\n%s", kQueueLines, r.Output)
	}
	// One record over the cap is cut at a line, saying so; other verbs are never shaped.
	huge := "{\n" + strings.Repeat("  \"x\": 1,\n", 5000) + "}\n"
	f = &fake{answers: []result{{Output: []byte(huge)}}}
	if r, _ := callWith(t, f, "stella", `{"action":"show","args":["c1"]}`); len(r.Output) > kSummaryCap+200 || !strings.Contains(string(r.Output), "full: true returns all of it") {
		t.Errorf("one record over the cap: %d bytes", len(r.Output))
	}
	f = &fake{answers: []result{{Output: []byte(huge)}}}
	if r, _ := callWith(t, f, "stella", `{"action":"check"}`); string(r.Output) != huge {
		t.Errorf("check was shaped")
	}
}

// identity with no flags works for an AI whose sprint row is a worker's: nova-sprint refuses it with "hook in first"
// (it is the coordinator's verb), and the answer is read from show's snapshot, which needs no hook. No hook is run and
// nothing asks the AI to hook in by hand (the 2026-12-01 dogfood: "SPRINT REFUSED identity: hook in first: nova-sprint
// hook --as stella --role worker", on Muse and on Codex alike).
func TestIdentityNeedsNoManualHook(t *testing.T) {
	refused := result{Output: []byte("SPRINT REFUSED identity: hook in first: nova-sprint hook --as stella --role worker\n"), Code: 1}
	help := result{Output: []byte("nova-sprint identity [--name <n> --email <e> --reason <why>]\nwho: coordinator\n")}
	f := &fake{answers: []result{refused, {Output: []byte(bigSnapshot(3))}}}
	r, err := callWith(t, f, "stella", `{"action":"identity"}`)
	if err != nil || r.Code != 0 || !strings.HasPrefix(string(r.Output), "IDENTITY sprint-bot <bot@example.invalid>\n") {
		t.Fatalf("%v %d %q", err, r.Code, r.Output)
	}
	for _, c := range f.calls {
		if slices.Contains(c.argv, "hook") {
			t.Fatalf("a hook was run: %q", c.argv)
		}
	}
	if show := f.calls[1].argv; len(f.calls) != 2 || !slices.Contains(show, "show") || !slices.Contains(show, "stella") {
		t.Fatalf("not read from show as stella: %q", show)
	}
	// No identity set: nova-sprint identity's own refusal, never a hook.
	empty := strings.Replace(bigSnapshot(1), `"name": "sprint-bot"`, `"name": ""`, 1)
	empty = strings.Replace(empty, `"email": "bot@example.invalid"`, `"email": ""`, 1)
	f = &fake{answers: []result{refused, {Output: []byte(empty)}}}
	if r, _ := callWith(t, f, "stella", `{"action":"identity"}`); r.Code != 1 || !strings.Contains(string(r.Output), "no commit identity") || strings.Contains(string(r.Output), "hook") {
		t.Fatalf("unset: %d %q", r.Code, r.Output)
	}
	// Setting it stays the coordinator's: refused in words that ask for no hook.
	f = &fake{answers: []result{refused, help}}
	r, _ = callWith(t, f, "stella", `{"action":"identity","args":["--name","x","--email","x@y.z","--reason","r"]}`)
	if r.Code != 1 || !strings.Contains(string(r.Output), "coordinator's verb") || strings.Contains(string(r.Output), "hook in first") {
		t.Fatalf("set: %d %q", r.Code, r.Output)
	}
}

// identity with no flags on a coordinator's row is a read too: nova-sprint asks for a coordinator's hook, which the bus
// hook Nexus keeps would have refused, and the identity is read from show's snapshot with no hook run (the 2026-12-01
// dogfood: a coordinator's identity call answered by a refused hook).
func TestIdentityOnCoordinatorRowNeedsNoHook(t *testing.T) {
	coordRefused := result{Output: []byte("SPRINT REFUSED identity: hook in first: nova-sprint hook --as coord --role coordinator\n"), Code: 1}
	hookRefused := result{Output: []byte("SPRINT REFUSED hook: the bus hook for coord is held by nexus-server\n"), Code: 1}
	f := &fake{answers: []result{coordRefused, {Output: []byte(bigSnapshot(3))}, hookRefused}}
	r, err := callWith(t, f, "coord", `{"action":"identity"}`)
	if err != nil || r.Code != 0 || !strings.HasPrefix(string(r.Output), "IDENTITY sprint-bot <bot@example.invalid>\n") {
		t.Fatalf("%v %d %q", err, r.Code, r.Output)
	}
	if len(f.calls) != 2 || !slices.Contains(f.calls[1].argv, "show") || !slices.Contains(f.calls[1].argv, "coord") {
		t.Fatalf("not read from show alone: %+v", f.calls)
	}
}

// inNexusHints is out as an AI in Nexus is given it: whole, its nova-* hints as the nexus_* calls (capabilities.NexusHints).
func inNexusHints(out string) string { return string(capabilities.NexusHints([]byte(out))) }
