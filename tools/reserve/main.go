// nexus-reserve implements cooperative host reservations for Nexus MCP sessions.
// Its sole positional context is a server-selected path ending in the session ID.
package main

import (
	"bytes"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"nexus.local/capabilities"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"time"
)

type request struct {
	Argv        []string
	WaitSeconds *int
	Seconds     *int
	job         bool

	Slots     *int
	Action    string
	Minutes   *int
	Lease     string
	Exclusive *bool
}

type lease struct {
	Job       bool   `json:"job,omitempty"`
	Token     string `json:"token"`
	Until     int64  `json:"expires_unix"`
	Exclusive bool   `json:"exclusive"`
	// The slots the lease takes: the request's slots, 1 unless given. 0 (a ledger written before slots were the
	// number to take) reads 1. An exclusive lease takes every slot, whatever this says.
	Slots int `json:"slots,omitempty"`
}

// taken is the slots l holds on a host of capacity slots.
func (l lease) taken(capacity int) int {
	if l.Exclusive {
		return capacity
	}
	return max(1, l.Slots)
}

// noSlotExit is the helper's exit when a run found no slot within its wait: neither 0 (the command ran, its own exit
// is in the answer) nor 1 (the request was refused or could not run). 75 is sysexits' EX_TEMPFAIL, "try again later".
const noSlotExit = 75

// noSlot is a run that found too few free slots within its wait.
type noSlot struct {
	want, free, capacity, waited int
}

func (e noSlot) Error() string {
	return fmt.Sprintf("no slot: the run asked for %d of this host's %d slots, %d were free after waiting %d s; "+
		"the command did not run. Try again later, or give waitSeconds to wait longer", e.want, e.capacity, e.free, e.waited)
}

// held is a lease as an answer shows it: its token under "lease", the argument renew and release take it back in, so
// the handle is passed back under the name it came with (Emma, 2026-12-02: "token" out, "lease" in). The ledger keeps
// its own "token" (lease), unchanged.
type held struct {
	Lease     string `json:"lease"`
	Until     int64  `json:"expires_unix"`
	Exclusive bool   `json:"exclusive"`
	Slots     int    `json:"slots,omitempty"`
	Job       bool   `json:"job,omitempty"`
}

// pool says which reservations these are, on every answer: this nexus server's own, which nova-reserve in a shell
// does not see (Emma, 2026-12-02: capacity 1 here, 8 in the shell, and neither excluded the other).
const pool = "this nexus server's reservations, for nexus_reserve calls only; nova-reserve in a shell keeps the " +
	"machine's separate pool (/var/tmp/nova-reserve) and the two do not exclude each other"

type reply struct {
	State     string `json:"state"`
	Pool      string `json:"pool"`
	Capacity  int    `json:"capacity"`
	Available int    `json:"available"`
	Held      *held  `json:"your_lease,omitempty"`
}

// A lost reply can be retried. A stale release or renewal cannot touch a replacement lease.
func transition(r request, owner string, leases map[string]lease, capacity int, now time.Time) (reply, bool, error) {
	out := reply{State: "status", Pool: pool, Capacity: capacity}
	minutes := 15
	if r.Minutes != nil {
		if r.Action != "acquire" && r.Action != "renew" {
			return out, false, errors.New("minutes applies to acquire or renew")
		}
		minutes = *r.Minutes
	}
	if minutes < 1 || minutes > 120 {
		return out, false, errors.New("minutes must be between 1 and 120")
	}
	if r.Exclusive != nil && r.Action != "acquire" {
		return out, false, errors.New("exclusive applies to acquire")
	}
	if (r.Action == "renew" || r.Action == "release") != (r.Lease != "") {
		return out, false, errors.New("supply the lease token only for renew or release")
	}
	// The slots to take (models/Reserve.tla Acquire): 1 unless given, never more than the host has.
	want := 1
	if r.Slots != nil {
		if r.Action != "acquire" {
			return out, false, errors.New("slots applies to set, acquire or run")
		}
		if r.Exclusive != nil && *r.Exclusive {
			return out, false, errors.New("exclusive takes every slot; give slots or exclusive, not both")
		}
		want = *r.Slots
		if want < 1 || want > capacity {
			return out, false, fmt.Errorf("slots is the number of slots to take, 1 to this host's capacity, %d; %d asked", capacity, want)
		}
	}
	for key, l := range leases {
		if l.Until <= now.Unix() {
			delete(leases, key)
		}
	}
	// Free is the truth of the ledger an answer leaves (models/Reserve.tla SaidTrue).
	free := func() int {
		used := 0
		for _, l := range leases {
			used += l.taken(capacity)
		}
		return max(0, capacity-used)
	}
	out.Available = free()
	mine, exists := leases[owner]
	changed := false
	switch r.Action {
	case "status":
	case "acquire":
		exclusive := r.Exclusive != nil && *r.Exclusive
		if exists {
			if r.job || mine.Job {
				out.State = "busy"
				return out, false, nil
			}
			if r.Exclusive != nil && exclusive != mine.Exclusive {
				return out, false, errors.New("release your current reservation before changing its mode")
			}
			if r.Slots != nil && !mine.Exclusive && want != mine.taken(capacity) {
				return out, false, errors.New("release your current reservation before changing its slots")
			}
		} else {
			if out.Available < want || (exclusive && out.Available != capacity) {
				out.State = "busy"
				return out, false, nil
			}
			var token [16]byte
			if _, err := rand.Read(token[:]); err != nil {
				return out, false, err
			}
			mine = lease{Token: hex.EncodeToString(token[:]), Until: now.Unix() + int64(minutes*60), Exclusive: exclusive, Job: r.job}
			if !exclusive && want > 1 {
				mine.Slots = want
			}
			leases[owner] = mine
			exists, changed = true, true
			out.Available = free()
		}
		out.State = "held"
	case "renew", "release":
		if exists && mine.Job && !r.job {
			return out, false, errors.New("the command owns this lease")
		}
		if !exists {
			if r.Action == "release" {
				out.State = "no_lease"
				return out, false, nil
			}
			return out, false, errors.New("no active reservation to renew")
		}
		if mine.Token != r.Lease {
			return out, false, errors.New("lease token does not match the active reservation")
		}
		changed = true
		if r.Action == "release" {
			delete(leases, owner)
			exists = false
			out.State = "released"
			out.Available = free()
		} else {
			mine.Until = now.Unix() + int64(minutes*60)
			leases[owner] = mine
			out.State = "held"
		}
	default:
		return out, false, errors.New("unknown reservation action")
	}
	if exists {
		out.Held = &held{Lease: mine.Token, Until: mine.Until, Exclusive: mine.Exclusive, Slots: mine.Slots, Job: mine.Job}
	}
	return out, changed, nil
}

// Rename and sync under a separate, stable lock inode. No writer exposes a partial snapshot.
func replaceFile(dir, name string, data []byte) error {
	f, err := os.CreateTemp(dir, ".replace-*")
	if err != nil {
		return err
	}
	defer os.Remove(f.Name())
	_, err = f.Write(data)
	if err == nil {
		err = f.Sync()
	}
	closeErr := f.Close()
	if err != nil {
		return err
	}
	if closeErr != nil {
		return closeErr
	}
	if err = os.Rename(f.Name(), filepath.Join(dir, name)); err != nil {
		return err
	}
	d, err := os.Open(dir)
	if err != nil {
		return err
	}
	defer d.Close()
	return d.Sync()
}

func call(context string, in io.Reader, out io.Writer, principal ...string) error {
	dir, owner := filepath.Dir(context), filepath.Base(context)
	if _, err := strconv.ParseUint(owner, 10, 64); err != nil || !filepath.IsAbs(context) {
		return errors.New("invalid reservation context")
	}
	raw, err := io.ReadAll(io.LimitReader(in, 65537))
	if err != nil || len(raw) > 65536 || !json.Valid(raw) {
		return errors.New("invalid reservation request")
	}
	var r request
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.DisallowUnknownFields()
	if err = dec.Decode(&r); err != nil {
		return errors.New("invalid reservation arguments")
	}
	if r.Action == "run" || r.Action == "sandbox" {
		if len(principal) != 2 {
			return errors.New("missing bound project")
		}
		return runProject(dir, owner, principal[1], r, out)
	}
	if len(r.Argv) > 0 || r.WaitSeconds != nil || r.Seconds != nil {
		return errors.New("execution arguments apply only to a job")
	}
	if len(principal) > 1 {
		principal = principal[:1]
	}
	return operate(dir, owner, r, out, principal...)
}
func operate(dir, owner string, r request, out io.Writer, principal ...string) error {
	var err error
	if err = os.MkdirAll(dir, 0700); err != nil {
		return err
	}
	f, err := os.OpenFile(filepath.Join(dir, "lock"), os.O_CREATE|os.O_RDWR, 0600)
	if err != nil {
		return err
	}
	defer f.Close()
	if err = syscall.Flock(int(f.Fd()), syscall.LOCK_EX); err != nil {
		return err
	}
	capacity := 1
	data, err := os.ReadFile(filepath.Join(dir, "capacity"))
	if err == nil {
		capacity, err = strconv.Atoi(strings.TrimSpace(string(data)))
		if err != nil || capacity < 1 || capacity > 1024 {
			return errors.New("server reservation capacity must be 1 to 1024")
		}
	} else if !errors.Is(err, os.ErrNotExist) {
		return err
	}
	leases := map[string]lease{}
	data, err = os.ReadFile(filepath.Join(dir, "leases.json"))
	if err == nil {
		if json.Unmarshal(data, &leases) != nil || leases == nil {
			return errors.New("unreadable reservation ledger")
		}
		for id, l := range leases {
			_, idErr := strconv.ParseUint(id, 10, 64)
			token, err := hex.DecodeString(l.Token)
			if idErr != nil || err != nil || len(token) != 16 || l.Until <= 0 {
				return errors.New("invalid lease in reservation ledger")
			}
		}
	} else if !errors.Is(err, os.ErrNotExist) {
		return err
	}
	set := r.Action == "set"
	if set {
		if len(principal) != 1 || !capabilities.Granted(filepath.Dir(dir), principal[0], "reserve.set") {
			who := ""
			if len(principal) == 1 {
				who = principal[0]
			}
			return capabilities.Refusal(filepath.Dir(dir), who, "reserve.set")
		}
		if r.Slots == nil || *r.Slots < 1 || *r.Slots > 1024 {
			return errors.New("slots must be between 1 and 1024")
		}
		capacity = *r.Slots
		r.Action = "status"
		r.Slots = nil
	}
	// Otherwise slots is the number to take, on acquire and run (transition); the capacity is this host's own.
	ans, changed, err := transition(r, owner, leases, capacity, time.Now())
	if err != nil {
		return err
	}
	if set {
		if err = replaceFile(dir, "capacity", []byte(strconv.Itoa(capacity)+"\n")); err != nil {
			return err
		}
		ans.State = "configured"
	}
	if changed {
		data, err := json.Marshal(leases)
		if err != nil {
			return err
		}
		if err = replaceFile(dir, "leases.json", data); err != nil {
			return err
		}
	}
	return json.NewEncoder(out).Encode(ans)
}

func main() {
	if (len(os.Args) < 3 || len(os.Args) > 5) || os.Args[1] != "mcp-call" {
		fmt.Fprintln(os.Stderr, "expected mcp-call and session context")
		os.Exit(2)
	}
	if err := call(os.Args[2], os.Stdin, os.Stdout, os.Args[3:]...); err != nil {
		fmt.Fprintln(os.Stderr, err)
		var none noSlot
		if errors.As(err, &none) {
			os.Exit(noSlotExit)
		}
		os.Exit(1)
	}
}
