package main

import (
	"bytes"
	"encoding/json"
	"fmt"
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
	if err != nil || next.Held.Token == first.Held.Token {
		t.Fatal(next, err)
	}
	for _, action := range []string{"renew", "release"} {
		if _, mutated, err := transition(request{Action: action, Lease: first.Held.Token}, "1", leases, 1, time.Unix(first.Held.Until, 0)); err == nil || mutated {
			t.Fatal("stale lease accepted", action)
		}
	}
	if leases["1"] != *next.Held {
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
		args := fmt.Sprintf("{\"action\":\"release\",\"lease\":%q}", a.r.Held.Token)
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
	args := fmt.Sprintf("{\"action\":\"renew\",\"lease\":%q,\"minutes\":120}", r.Held.Token)
	renewed, err := invoke(other, args)
	if err != nil || renewed.Held.Token != r.Held.Token || renewed.Held.Until <= r.Held.Until {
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
	if set("builder") == nil {
		t.Fatal("implicit grant")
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
