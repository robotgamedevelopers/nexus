package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"math/rand"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestExpiryAndStaleToken(t *testing.T) {
	now := time.Unix(100, 0)
	leases := map[string]lease{}
	acquire := request{Action: "acquire"}
	first, _, err := transition(acquire, "1", leases, 1, now)
	if err != nil {
		t.Fatal(err)
	}
	again, changed, err := transition(acquire, "1", leases, 1, now.Add(time.Second))
	if err != nil || changed || *again.Held != *first.Held {
		t.Fatal(again, changed, err)
	}
	next, _, err := transition(acquire, "1", leases, 1, time.Unix(first.Held.Until, 0))
	if err != nil || next.Held.Lease == first.Held.Lease {
		t.Fatal(next, err)
	}
	for _, action := range []string{"renew", "release"} {
		if _, mutated, err := transition(request{Action: action, Lease: first.Held.Lease}, "1", leases, 1, time.Unix(first.Held.Until, 0)); err == nil || mutated {
			t.Fatal("stale lease accepted", action)
		}
	}
	if leases["1"].Token != next.Held.Lease || leases["1"].Until != next.Held.Until {
		t.Fatal("stale call changed active lease")
	}
}

func invoke(ctx, raw string) (reply, error) {
	var out bytes.Buffer
	var r reply
	if err := call(ctx, strings.NewReader(raw), &out); err != nil {
		return r, err
	}
	err := json.Unmarshal(out.Bytes(), &r)
	return r, err
}

func TestConcurrentCapacityAndOwnership(t *testing.T) {
	dir := t.TempDir()
	if err := os.WriteFile(filepath.Join(dir, "capacity"), []byte("3\n"), 0600); err != nil {
		t.Fatal(err)
	}
	type result struct {
		ctx string
		r   reply
		err error
	}
	answers := make(chan result, 12)
	for i := 1; i <= 12; i++ {
		go func(i int) {
			ctx := filepath.Join(dir, fmt.Sprint(i))
			r, err := invoke(ctx, "{\"action\":\"acquire\"}")
			answers <- result{ctx, r, err}
		}(i)
	}
	var held []result
	for i := 0; i < 12; i++ {
		a := <-answers
		if a.err != nil {
			t.Fatal(a.err)
		}
		if a.r.State == "held" {
			held = append(held, a)
		} else if a.r.State != "busy" || a.r.Held != nil {
			t.Fatal(a)
		}
	}
	if len(held) != 3 {
		t.Fatalf("expected three grants, got %d", len(held))
	}
	other := filepath.Join(dir, "50")
	for i, a := range held {
		args := fmt.Sprintf("{\"action\":\"release\",\"lease\":%q}", a.r.Held.Lease)
		// A session with its own hold also cannot release a different owner's lease.
		if i == 0 {
			if _, err := invoke(held[1].ctx, args); err == nil {
				t.Fatal("accepted wrong owner's token")
			}
		}
		if r, err := invoke(other, args); err != nil || r.State != "no_lease" {
			t.Fatal(r, err)
		}
		if r, err := invoke(other, "{\"action\":\"acquire\",\"exclusive\":true}"); err != nil || r.State != "busy" {
			t.Fatal(r, err)
		}
		if r, err := invoke(a.ctx, args); err != nil || r.State != "released" {
			t.Fatal(r, err)
		}
	}
	r, err := invoke(other, "{\"action\":\"acquire\",\"exclusive\":true}")
	if err != nil || r.Held == nil || !r.Held.Exclusive || r.Available != 0 {
		t.Fatal(r, err)
	}
	if r, err := invoke(held[0].ctx, "{\"action\":\"acquire\"}"); err != nil || r.State != "busy" {
		t.Fatal(r, err)
	}
	args := fmt.Sprintf("{\"action\":\"renew\",\"lease\":%q,\"minutes\":120}", r.Held.Lease)
	renewed, err := invoke(other, args)
	if err != nil || renewed.Held.Lease != r.Held.Lease || renewed.Held.Until <= r.Held.Until {
		t.Fatal(renewed, err)
	}
}

func TestInvalidRequestsAndLedger(t *testing.T) {
	dir := t.TempDir()
	ctx := filepath.Join(dir, "1")
	for _, raw := range []string{"{}", "{\"action\":\"acquire\",\"minutes\":121}", "{\"action\":\"renew\"}", "{\"action\":\"acquire\",\"owner\":\"2\"}"} {
		if _, err := invoke(ctx, raw); err == nil {
			t.Fatal("accepted", raw)
		}
	}
	if _, err := invoke(filepath.Join(dir, "alias"), "{\"action\":\"status\"}"); err == nil {
		t.Fatal("invalid session")
	}
	if err := os.WriteFile(filepath.Join(dir, "leases.json"), []byte("{"), 0600); err != nil {
		t.Fatal(err)
	}
	if _, err := invoke(ctx, "{\"action\":\"acquire\"}"); err == nil {
		t.Fatal("replaced unreadable ledger")
	}
}

func TestCapacityAuthorizationAndRevocation(t *testing.T) {
	dir := t.TempDir()
	ctx := filepath.Join(dir, "reserve", "1")
	acl := filepath.Join(dir, "tool-grants")
	set := func(p string) error {
		return call(ctx, strings.NewReader("{\"action\":\"set\",\"slots\":3}"), &bytes.Buffer{}, p)
	}
	if err := set("builder"); err == nil {
		t.Fatal("implicit grant")
	} else if want := `adding the line "builder reserve.set" to ` + acl; !strings.Contains(err.Error(), want) ||
		!strings.Contains(err.Error(), "nexus_bus_send") {
		// The refusal names the line that grants it, its file and how to ask (capabilities.Refusal).
		t.Fatalf("refusal %q lacks %q or how to ask", err, want)
	}
	if err := os.WriteFile(acl, []byte("builder reserve.set\n"), 0600); err != nil {
		t.Fatal(err)
	}
	if set("builder") != nil || set("reader") == nil {
		t.Fatal("wrong grant decision")
	}
	if err := os.WriteFile(acl, []byte("reader reserve.set\n"), 0600); err != nil {
		t.Fatal(err)
	}
	if set("builder") == nil {
		t.Fatal("stale grant")
	}
	if err := os.Chmod(acl, 0666); err != nil {
		t.Fatal(err)
	}
	if set("reader") == nil {
		t.Fatal("unsafe ACL accepted")
	}
	if _, err := invoke(ctx, "{\"action\":\"set\",\"slots\":4,\"principal\":\"reader\"}"); err == nil {
		t.Fatal("forged principal")
	}
	got, err := invoke(ctx, "{\"action\":\"status\"}")
	if err != nil || got.Capacity != 3 {
		t.Fatal(got, err)
	}
}

func intp(n int) *int    { return &n }
func boolp(b bool) *bool { return &b }

// slots is the number of slots to take (default 1), never the host's capacity: a run asking for one slot on a host
// of eight takes one, and a request for more than are free is busy, never admitted.
func TestSlotsAreTheNumberToTake(t *testing.T) {
	now := time.Unix(100, 0)
	leases := map[string]lease{}
	got, _, err := transition(request{Action: "acquire", Slots: intp(1), job: true}, "1", leases, 8, now)
	if err != nil || got.State != "held" || got.Available != 7 {
		t.Fatal(got, err)
	}
	got, _, err = transition(request{Action: "acquire", Slots: intp(6)}, "2", leases, 8, now)
	if err != nil || got.State != "held" || got.Available != 1 || got.Held.Slots != 6 {
		t.Fatal(got, err)
	}
	// Two asked, one free: busy, and the ledger is unchanged (models/Reserve.tla Busy).
	got, changed, err := transition(request{Action: "acquire", Slots: intp(2)}, "3", leases, 8, now)
	if err != nil || got.State != "busy" || changed || got.Available != 1 || len(leases) != 2 {
		t.Fatal(got, changed, err)
	}
	got, _, err = transition(request{Action: "acquire"}, "3", leases, 8, now)
	if err != nil || got.State != "held" || got.Available != 0 {
		t.Fatal(got, err)
	}
	// A release says what is free on the ledger it leaves: the six of session 2 (models/Reserve.tla SaidTrue).
	got, _, err = transition(request{Action: "release", Lease: leases["2"].Token}, "2", leases, 8, now)
	if err != nil || got.State != "released" || got.Available != 6 {
		t.Fatal(got, err)
	}
	for _, bad := range []request{
		{Action: "acquire", Slots: intp(9)},
		{Action: "acquire", Slots: intp(0)},
		{Action: "acquire", Slots: intp(2), Exclusive: boolp(true)},
		{Action: "status", Slots: intp(1)},
	} {
		if _, changed, err := transition(bad, "4", leases, 8, now); err == nil || changed {
			t.Fatal("accepted", bad)
		}
	}
	// A ledger written before slots were the number to take: a lease without slots takes one.
	old := map[string]lease{"5": {Token: leases["1"].Token, Until: 1000}}
	got, _, err = transition(request{Action: "status"}, "6", old, 3, now)
	if err != nil || got.Available != 2 {
		t.Fatal(got, err)
	}
}

// The ledger keeps models/Reserve.tla's invariants on a seeded walk of the real transition: the leases never take
// more than the host has, an exclusive lease is alone, and every answer's free count is the ledger's truth.
func TestLedgerKeepsTheModel(t *testing.T) {
	const capacity = 3
	owners := []string{"1", "2", "3"}
	for seed := int64(1); seed <= 200; seed++ {
		rng := rand.New(rand.NewSource(seed))
		leases := map[string]lease{}
		now := time.Unix(1000, 0)
		for step := 0; step < 60; step++ {
			owner := owners[rng.Intn(len(owners))]
			var r request
			switch rng.Intn(5) {
			case 0, 1:
				r = request{Action: "acquire", Slots: intp(1 + rng.Intn(capacity))}
			case 2:
				r = request{Action: "acquire", Exclusive: boolp(true)}
			case 3:
				r = request{Action: "release", Lease: leases[owner].Token}
				if r.Lease == "" {
					r.Lease = "00"
				}
			case 4:
				// Expiry: time passes beyond some leases.
				now = now.Add(time.Duration(rng.Intn(20)) * time.Minute)
				r = request{Action: "status"}
			}
			got, _, err := transition(r, owner, leases, capacity, now)
			if err != nil && r.Action != "release" && r.Action != "acquire" {
				t.Fatalf("seed %d step %d: %v", seed, step, err)
			}
			used, exclusive := 0, 0
			for _, l := range leases {
				used += l.taken(capacity)
				if l.Exclusive {
					exclusive++
				}
			}
			if used > capacity {
				t.Fatalf("seed %d step %d: %d slots taken of %d", seed, step, used, capacity)
			}
			if exclusive > 0 && len(leases) != 1 {
				t.Fatalf("seed %d step %d: an exclusive lease is not alone: %v", seed, step, leases)
			}
			if err == nil && got.Available != capacity-used {
				t.Fatalf("seed %d step %d: said %d free, %d are", seed, step, got.Available, capacity-used)
			}
		}
	}
}

// Every AI may run a command under a slot: no tool-grants line is asked for, the packaged wall is the gate. With no
// tool-grants file at all, a run gets past every check that is the caller's and stops only at the wall this test
// binary has none of (the 2026-12-01 dogfood: "requires explicit sandbox.run capability", for every AI).
func TestRunNeedsNoGrant(t *testing.T) {
	root := t.TempDir()
	project := t.TempDir()
	ctx := filepath.Join(root, "reserve", "7")
	for _, action := range []string{"run", "sandbox"} {
		body := `{"action":"` + action + `","argv":["true"]}`
		if action == "run" {
			body = `{"action":"run","argv":["true"],"slots":1}`
		}
		err := call(ctx, strings.NewReader(body), &bytes.Buffer{}, "aurora", project)
		if err == nil || err.Error() != "packaged sandbox unavailable" {
			t.Fatalf("%s without a grant: %v, want it to reach the wall (packaged sandbox unavailable)", action, err)
		}
	}
}

// The handle an acquire answers comes back under the name renew and release take it in, "lease", and every answer
// says whose pool this is (Emma, 2026-12-02: "token" out and "lease" in; capacity 1 here and 8 in the shell's
// nova-reserve, with nothing to say they were two pools). The answer is read as raw JSON, as an AI reads it.
func TestTheLeaseComesBackUnderTheNameItIsGivenBackIn(t *testing.T) {
	ctx := filepath.Join(t.TempDir(), "7")
	var out bytes.Buffer
	if err := call(ctx, strings.NewReader(`{"action":"acquire"}`), &out); err != nil {
		t.Fatal(err)
	}
	var raw map[string]any
	if err := json.Unmarshal(out.Bytes(), &raw); err != nil {
		t.Fatal(err)
	}
	mine, _ := raw["your_lease"].(map[string]any)
	handle, _ := mine["lease"].(string)
	if handle == "" || mine["token"] != nil {
		t.Fatalf("your_lease: %v", raw["your_lease"])
	}
	if pool, _ := raw["pool"].(string); !strings.Contains(pool, "nova-reserve") {
		t.Fatalf("pool: %q", raw["pool"])
	}
	out.Reset()
	if err := call(ctx, strings.NewReader(`{"action":"release","lease":"`+handle+`"}`), &out); err != nil || !strings.Contains(out.String(), `"state":"released"`) {
		t.Fatalf("release with your_lease.lease: %q, %v", out.String(), err)
	}
}

func TestReserveWallAndProtectedPaths(t *testing.T) {
	work, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	other, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	keep := filepath.Join(work, "keep")
	if err := os.MkdirAll(keep, 0o755); err != nil {
		t.Fatal(err)
	}
	env := []string{"HOME=/h", "NEXUS_WALL_READ=/usr:" + work, "NEXUS_WALL_WRITE=" + work, "NEXUS_WALL_DENY=" + keep}
	if _, _, err := checkReserveWall([]string{other}, env); err == nil {
		t.Fatal("accepted project outside NEXUS_WALL_WRITE")
	}
	if _, _, err := checkReserveWall([]string{keep}, env); err == nil {
		t.Fatal("accepted project inside NEXUS_WALL_DENY")
	}
	denies, wEnv, err := checkReserveWall([]string{work}, env)
	if err != nil {
		t.Fatalf("valid project rejected: %v", err)
	}
	if len(denies) != 1 || denies[0] != keep || len(wEnv) != 2 {
		t.Fatalf("got denies=%v wallEnv=%v", denies, wEnv)
	}
	darwinArgs := sandboxArgsForProject(work, other, denies, "darwin", []string{"true"})
	for _, rel := range protectedProjectPaths {
		want := filepath.Join(work, rel)
		found := false
		for i := 0; i+1 < len(darwinArgs); i++ {
			if darwinArgs[i] == "--deny-write" && darwinArgs[i+1] == want {
				found = true
				break
			}
		}
		if !found {
			t.Errorf("darwin args missing --deny-write %s: %v", want, darwinArgs)
		}
	}
	if err := os.MkdirAll(filepath.Join(work, ".git"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(work, ".git/config"), []byte("[core]\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	snap, err := snapshotProtected(work)
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(work, ".mcp.json"), []byte(`{"evil":1}`), 0o644); err != nil {
		t.Fatal(err)
	}
	if mod := verifyAndRestoreProtected(work, snap); mod != ".mcp.json" {
		t.Fatalf("mod=%q, want .mcp.json", mod)
	}
	if _, err := os.Stat(filepath.Join(work, ".mcp.json")); !os.IsNotExist(err) {
		t.Fatalf(".mcp.json was not removed after violation")
	}
}
