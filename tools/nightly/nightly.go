// The scheduler owns only the nightly runs in its reviewed inventory.
// Every other trigger, including an ordinary manual dispatch, belongs to CI.
package main

import (
	"context"
	"errors"
	"fmt"
	"math/rand"
	"sort"
	"strings"
	"time"
	_ "time/tzdata"
)

type Project struct {
	Host      string     `json:"host"`
	Repo      string     `json:"repo"`
	Ref       string     `json:"ref"`
	Workflows []Workflow `json:"workflows,omitempty"`
}
type Workflow struct {
	File   string `json:"file"`
	SHA256 string `json:"sha256"`
}
type Config struct {
	Projects []Project `json:"projects"`
	Parallel int       `json:"parallel"`
}
type Run struct {
	ID                               int64
	Event, Title, Status, Conclusion string
	Created                          time.Time
}
type provider interface {
	Activity(context.Context, Project, time.Time, time.Time) (bool, error)
	Start(context.Context, Project, Workflow, string) (int64, error)
	Runs(context.Context, Project, Workflow, time.Time) ([]Run, error)
	Cancel(context.Context, Project, int64) error
}

var eastern = func() *time.Location {
	loc, err := time.LoadLocation("America/New_York")
	if err != nil {
		panic(err)
	}
	return loc
}()

// A night is identified by its opening instant, even on a repeated 1 AM.
// Construct both wall times separately for the short and long Sundays.
func window(now time.Time) (time.Time, time.Time) {
	t := now.In(eastern)
	if t.Hour() < 1 {
		t = t.AddDate(0, 0, -1)
	}
	y, m, d := t.Date()
	return time.Date(y, m, d, 1, 0, 0, 0, eastern), time.Date(y, m, d, 7, 0, 0, 0, eastern)
}

func tier(changed, unfinished bool) int {
	if changed {
		return 0
	}
	if unfinished {
		return 1
	}
	return 2
}

func directive(inWindow, active, pending bool) string {
	if !inWindow && active {
		return "stop"
	}
	if inWindow && !active && pending {
		return "start"
	}
	return "wait"
}

type entry struct {
	Project  Project
	Workflow Workflow
	Tier     int
	Due      time.Time
	Result   string
}

func (e entry) key() string { return e.Project.Host + "/" + e.Project.Repo + "/" + e.Workflow.File }

type attempt struct {
	Entry    entry
	Marker   string
	ID       int64
	Started  time.Time
	Deadline time.Time
}
type state struct {
	Night     time.Time
	Queue     []entry
	Active    []attempt
	LastSweep time.Time
}
type scheduler struct {
	API  provider
	Now  func() time.Time
	Save func(state) error
	Seed func() int64
}

// Keep the original due date when a workflow misses several nights.
// On enrollment pick up missed work from the provider, too.
func (s scheduler) plan(ctx context.Context, cfg Config, prev state, start time.Time) ([]entry, error) {
	debt := map[string]time.Time{}
	known := map[string]bool{}
	for _, e := range prev.Queue {
		known[e.key()] = true
		if e.Result != "success" && e.Result != "failure" {
			debt[e.key()] = e.Due
		}
	}
	var q []entry
	for _, p := range cfg.Projects {
		changed, err := s.API.Activity(ctx, p, start.AddDate(0, 0, -1), start)
		if err != nil {
			return nil, fmt.Errorf("%s activity: %w", p.Repo, err)
		}
		workflows := p.Workflows
		p.Workflows = nil
		for _, w := range workflows {
			e := entry{Project: p, Workflow: w, Due: start}
			if !known[e.key()] {
				runs, err := s.API.Runs(ctx, p, w, start.AddDate(0, 0, -7))
				if err != nil {
					return nil, fmt.Errorf("history %s: %w", e.key(), err)
				}
				var latest Run
				for _, r := range runs {
					if managed(r) && r.Created.After(latest.Created) && r.Created.Before(start) {
						latest = r
					}
				}
				if latest.ID > 0 && latest.Conclusion != "success" && latest.Conclusion != "failure" {
					debt[e.key()] = latest.Created
				}
			}
			due, missed := debt[e.key()]
			if missed {
				e.Due = due
			}
			e.Tier = tier(changed, missed)
			q = append(q, e)
		}
	}
	rng := rand.New(rand.NewSource(s.Seed()))
	rng.Shuffle(len(q), func(i, j int) { q[i], q[j] = q[j], q[i] })
	sort.SliceStable(q, func(i, j int) bool {
		a, b := q[i], q[j]
		if a.Tier != b.Tier {
			return a.Tier < b.Tier
		}
		return a.Due.Before(b.Due)
	})
	// Sample projects without replacement within a tier, then take a
	// second turn for projects that own multiple workflows. Otherwise a
	// repository with many workflows has more chances to win the first slot.
	type turn struct {
		tier       int
		host, repo string
	}
	turns := map[turn]int{}
	index := map[string]int{}
	for _, e := range q {
		k := turn{e.Tier, e.Project.Host, e.Project.Repo}
		index[e.key()] = turns[k]
		turns[k]++
	}
	rng.Shuffle(len(q), func(i, j int) { q[i], q[j] = q[j], q[i] })
	sort.SliceStable(q, func(i, j int) bool {
		a, b := q[i], q[j]
		if a.Tier != b.Tier {
			return a.Tier < b.Tier
		}
		if index[a.key()] != index[b.key()] {
			return index[a.key()] < index[b.key()]
		}
		return a.Due.Before(b.Due)
	})
	return q, nil
}

// Stop known IDs before fetching a single page of runs. Keep them until
// the provider reports a terminal result, including after a process restart.
func (s scheduler) stop(ctx context.Context, st *state, sent map[string]bool) error {
	type result struct{ err error }
	var targets []attempt
	for _, a := range st.Active {
		k := fmt.Sprintf("%s/%d", a.Entry.key(), a.ID)
		in := s.Now().Before(a.Deadline) && !s.Now().Before(a.Started)
		if a.ID != 0 && directive(in, true, false) == "stop" && !sent[k] {
			sent[k] = true
			targets = append(targets, a)
		}
	}
	done := make(chan result, len(targets))
	for _, a := range targets {
		go func() {
			err := s.API.Cancel(ctx, a.Entry.Project, a.ID)
			if err != nil {
				err = fmt.Errorf("cancel %s run %d: %w", a.Entry.key(), a.ID, err)
			}
			done <- result{err}
		}()
	}
	var errs []error
	for range targets {
		errs = append(errs, (<-done).err)
	}
	return errors.Join(errs...)
}

func (st *state) result(key, result string) {
	for i, e := range st.Queue {
		if e.key() == key {
			st.Queue[i].Result = result
			return
		}
	}
}

func managed(r Run) bool {
	return r.Event == "schedule" || (r.Event == "workflow_dispatch" &&
		strings.HasPrefix(r.Title, "nexus-nightly ") && len(r.Title) > len("nexus-nightly "))
}

// Adopt strays from a previous process or the old cron. Ordinary PR, push
// and manual workflow runs can never enter the cancellation set.
func (st *state) observe(e entry, runs []Run, now time.Time) {
	key := e.key()
	for _, r := range runs {
		if !managed(r) || r.ID <= 0 {
			continue
		}
		idx := -1
		for i, a := range st.Active {
			if a.Entry.key() == key && (a.ID == r.ID || a.ID == 0 && r.Event == "workflow_dispatch" && r.Title == "nexus-nightly "+a.Marker) {
				idx = i
				break
			}
		}
		if r.Status == "completed" {
			if idx >= 0 {
				if st.Active[idx].Marker != "" {
					st.result(key, r.Conclusion)
				}
				st.Active = append(st.Active[:idx], st.Active[idx+1:]...)
			}
			continue
		}
		if idx >= 0 {
			st.Active[idx].ID = r.ID
			continue
		}
		// Only a recorded dispatch may run. This also drains a stale cron
		// during migration without allowing it to jump the priority queue.
		st.Active = append(st.Active, attempt{Entry: e, ID: r.ID, Started: r.Created, Deadline: now})
	}
}

// Poll every outstanding workflow. A full scan also discovers forgotten
// runs, including cancelled-on-restart misses and legacy scheduled work.
func (s scheduler) reconcile(ctx context.Context, cfg Config, st *state, full bool) error {
	entries := map[string]entry{}
	since := s.Now().AddDate(0, 0, -7)
	if full {
		for _, p := range cfg.Projects {
			workflows := p.Workflows
			p.Workflows = nil
			for _, w := range workflows {
				e := entry{Project: p, Workflow: w}
				entries[e.key()] = e
			}
		}
	}
	for _, a := range st.Active {
		entries[a.Entry.key()] = a.Entry
		if a.Started.Before(since) {
			since = a.Started.Add(-time.Minute)
		}
	}
	var errs []error
	for _, e := range entries {
		if err := ctx.Err(); err != nil {
			return err
		}
		runs, err := s.API.Runs(ctx, e.Project, e.Workflow, since)
		if err != nil {
			errs = append(errs, fmt.Errorf("runs %s: %w", e.key(), err))
			continue
		}
		st.observe(e, runs, s.Now())
	}
	// An unacknowledged request occupies a slot until observed. After the
	// window a successful scan can retire a missing marker. Keep scanning
	// the inventory for late arrivals outside the window.
	if len(errs) == 0 {
		active := st.Active[:0]
		for _, a := range st.Active {
			if a.ID == 0 && !s.Now().Before(a.Deadline.Add(time.Minute)) {
				st.result(a.Entry.key(), "unconfirmed")
				continue
			}
			active = append(active, a)
		}
		st.Active = active
		if full {
			st.LastSweep = s.Now()
		}
	}
	return errors.Join(errs...)
}

func (c Config) includes(e entry) bool {
	for _, p := range c.Projects {
		if p.Host == e.Project.Host && p.Repo == e.Project.Repo && p.Ref == e.Project.Ref {
			for _, w := range p.Workflows {
				if w == e.Workflow {
					return true
				}
			}
		}
	}
	return false
}

func (s scheduler) tick(parent context.Context, cfg Config, st *state) error {
	now := s.Now()
	start, end := window(now)
	inside := now.Before(end)
	sent := map[string]bool{}
	stopErr := s.stop(parent, st, sent)
	// In-flight discovery, activity and dispatch calls must yield to cutoff.
	next := end
	if !inside {
		next = start.AddDate(0, 0, 1)
	}
	ctx, cancel := context.WithTimeout(parent, next.Sub(now))
	defer cancel()
	boundary := start
	if !inside {
		boundary = end
	}
	full := st.LastSweep.Before(boundary) || now.Sub(st.LastSweep) >= 10*time.Minute
	hadActive := len(st.Active) > 0
	pollErr := s.reconcile(ctx, cfg, st, full)
	if full || hadActive || len(st.Active) > 0 {
		if err := s.Save(*st); err != nil {
			return errors.Join(err, s.stop(parent, st, sent))
		}
	}
	err := errors.Join(stopErr, pollErr, s.stop(parent, st, sent))
	if err != nil || !inside || !s.Now().Before(end) {
		return err
	}
	for _, a := range st.Active {
		if !a.Deadline.Equal(end) {
			return fmt.Errorf("waiting for previous nightly %s to stop", a.Entry.key())
		}
	}
	if !st.Night.Equal(start) {
		q, err := s.plan(ctx, cfg, *st, start)
		if err != nil {
			return err
		}
		st.Night, st.Queue = start, q
		if err = s.Save(*st); err != nil {
			return err
		}
	}
	var errs []error
	for i, e := range st.Queue {
		// An edited or removed pin must never dispatch from yesterday's snapshot.
		if e.Result == "" && !cfg.includes(e) {
			st.Queue[i].Result = "withdrawn"
			if err = s.Save(*st); err != nil {
				return err
			}
			continue
		}
		if len(st.Active) >= cfg.Parallel {
			break
		}
		now = s.Now()
		if directive(!now.Before(start) && now.Before(end), false, e.Result == "") != "start" {
			continue
		}
		a := attempt{Entry: e, Started: now, Deadline: end, Marker: fmt.Sprintf("%d-%d-%016x", start.Unix(), i, uint64(s.Seed()))}
		st.Active = append(st.Active, a)
		st.Queue[i].Result = "dispatching"
		if err = s.Save(*st); err != nil {
			return err
		}
		if ctx.Err() != nil || !s.Now().Before(end) {
			break
		}
		id, err := s.API.Start(ctx, e.Project, e.Workflow, a.Marker)
		if err != nil {
			errs = append(errs, fmt.Errorf("dispatch %s: %w", e.key(), err))
			if errors.Is(err, errNotSubmitted) {
				st.Active = st.Active[:len(st.Active)-1]
				st.Queue[i].Result = "refused"
			}
		} else {
			st.Active[len(st.Active)-1].ID = id
			st.Queue[i].Result = "submitted"
		}
		if err = s.Save(*st); err != nil {
			return errors.Join(err, s.stop(parent, st, sent))
		}
	}
	return errors.Join(errors.Join(errs...), s.stop(parent, st, sent))
}
