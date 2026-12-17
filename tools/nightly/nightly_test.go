package main

import (
	"context"
	"errors"
	"fmt"
	"reflect"
	"strings"
	"sync"
	"testing"
	"time"
)

type fake struct {
	mu                        sync.Mutex
	now                       time.Time
	runs                      map[string][]Run
	changed                   map[string]bool
	sent                      []string
	cancelled                 []int64
	outage, ambiguous, refuse bool
	beforeResponse            func()
}

func (f *fake) Activity(_ context.Context, p Project, from, to time.Time) (bool, error) {
	if from.Hour() != 1 || to.Hour() != 1 || !from.AddDate(0, 0, 1).Equal(to) {
		return false, errors.New("wrong activity period")
	}
	return f.changed[p.Repo], nil
}
func (f *fake) Start(_ context.Context, p Project, w Workflow, m string) (int64, error) {
	if f.refuse {
		return 0, errNotSubmitted
	}
	f.sent = append(f.sent, p.Repo+"/"+w.File)
	id := int64(len(f.sent))
	f.runs[p.Repo] = append(f.runs[p.Repo], Run{ID: id, Title: "nexus-nightly " + m, Event: "workflow_dispatch", Status: "queued", Created: f.now})
	if f.beforeResponse != nil {
		f.beforeResponse()
	}
	if f.ambiguous {
		return 0, errors.New("response lost")
	}
	return id, nil
}
func (f *fake) Runs(_ context.Context, p Project, _ Workflow, _ time.Time) ([]Run, error) {
	if f.outage {
		return nil, errors.New("offline")
	}
	return f.runs[p.Repo], nil
}
func (f *fake) Cancel(_ context.Context, p Project, id int64) error {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.cancelled = append(f.cancelled, id)
	if f.outage {
		return errors.New("offline")
	}
	for i, r := range f.runs[p.Repo] {
		if r.ID == id {
			f.runs[p.Repo][i].Status = "completed"
			f.runs[p.Repo][i].Conclusion = "cancelled"
		}
	}
	return nil
}

func at(h, m int) time.Time { return time.Date(2026, 12, 17, h, m, 0, 0, eastern) }
func setup(repos ...string) (*fake, scheduler, Config) {
	f := &fake{now: at(1, 0), runs: map[string][]Run{}, changed: map[string]bool{}}
	c := Config{Parallel: 1}
	for _, name := range repos {
		c.Projects = append(c.Projects, Project{"github.com", "org/" + name, "main", []Workflow{{"nightly.yml", strings.Repeat("a", 64)}}})
	}
	return f, scheduler{f, func() time.Time { return f.now }, func(state) error { return nil }, func() int64 { return 8 }}, c
}

func TestOrderCarriesUnstartedAndCancelled(t *testing.T) {
	f, s, c := setup("quiet", "missed", "changed", "both")
	ctx := context.Background()
	if err := c.validate(); err != nil {
		t.Fatal(err)
	}
	var st state
	prev := at(1, 0).AddDate(0, 0, -1)
	st.Night = prev
	for i, p := range c.Projects {
		st.Queue = append(st.Queue, entry{p, p.Workflows[0], 2, prev, []string{"success", "", "failure", "cancelled"}[i]})
	}
	f.changed = map[string]bool{"org/changed": true, "org/both": true}
	for _, want := range []string{"both", "changed", "missed", "quiet"} {
		if err := s.tick(ctx, c, &st); err != nil {
			t.Fatal(err)
		}
		if err := s.tick(ctx, c, &st); err != nil {
			t.Fatal(err)
		}
		if len(st.Active) != 1 || st.Active[0].Entry.Project.Repo != "org/"+want {
			t.Fatalf("want %s, got %v", want, f.sent)
		}
		f.runs["org/"+want][0].Status = "completed"
		f.runs["org/"+want][0].Conclusion = "success"
	}
	if err := s.tick(ctx, c, &st); err != nil || len(st.Active) != 0 || len(f.sent) != 4 {
		t.Fatalf("duplicate: %v %v", err, f.sent)
	}
}

func TestShuffleAndStableRestart(t *testing.T) {
	_, s, c := setup("a", "b", "c", "d")
	orders := map[string]bool{}
	for seed := int64(1); seed < 20; seed++ {
		s.Seed = func() int64 { return seed }
		q, err := s.plan(context.Background(), c, state{}, at(1, 0))
		if err != nil {
			t.Fatal(err)
		}
		orders[fmt.Sprint(q)] = true
	}
	if len(orders) < 3 {
		t.Fatal("no rotation")
	}
}

func TestWakeAndNoDaytimeStarts(t *testing.T) {
	f, s, c := setup("project")
	var st state
	for h := 0; h < 24; h++ {
		if h >= 1 && h < 7 {
			continue
		}
		f.now = at(h, 0)
		if err := s.tick(context.Background(), c, &st); err != nil {
			t.Fatal(err)
		}
	}
	if len(f.sent) != 0 {
		t.Fatal(f.sent)
	}
	for _, hour := range []int{1, 7} {
		if d := wake(at(hour, 0).Add(-time.Second), false); d != time.Second {
			t.Fatal(d)
		}
	}
	for _, tc := range []struct {
		month      time.Month
		day, hours int
	}{{3, 8, 5}, {11, 1, 7}, {12, 17, 6}} {
		t1 := time.Date(2026, tc.month, tc.day, 1, 0, 0, 0, eastern)
		start, end := window(t1)
		if end.Sub(start) != time.Hour*time.Duration(tc.hours) || end.Hour() != 7 {
			t.Fatal(start, end)
		}
		if tc.month == 11 {
			again, _ := window(t1.Add(time.Hour))
			if !again.Equal(start) {
				t.Fatal("second plan at repeated 1 AM")
			}
		}
	}
}

func TestCutoffAndDaytimeIsolation(t *testing.T) {
	f, s, c := setup("a", "b", "c")
	c.Parallel = 2
	var st state
	ctx := context.Background()
	f.now = at(6, 59)
	if err := s.tick(ctx, c, &st); err != nil {
		t.Fatal(err)
	}
	if len(f.sent) != 2 {
		t.Fatal(f.sent)
	}
	f.runs[st.Active[0].Entry.Project.Repo][0].Status = "in_progress"
	for i, event := range []string{"push", "pull_request", "workflow_dispatch", "schedule"} {
		f.runs["org/a"] = append(f.runs["org/a"], Run{ID: int64(10 + i), Event: event, Title: "regular", Status: "queued", Created: f.now})
	}
	f.now = at(7, 0)
	if err := s.tick(ctx, c, &st); err != nil {
		t.Fatal(err)
	}
	f.now = at(7, 1)
	if err := s.tick(ctx, c, &st); err != nil {
		t.Fatal(err)
	}
	if len(f.sent) != 2 || len(st.Active) > 0 {
		t.Fatal(f.sent, st.Active)
	}
	ids := map[int64]bool{}
	for _, id := range f.cancelled {
		ids[id] = true
	}
	if !reflect.DeepEqual(ids, map[int64]bool{1: true, 2: true, 13: true}) {
		t.Fatal(f.cancelled)
	}
}

// A provider can enqueue an old cron hours after its scheduled time.
// A morning restart has no dispatch claim for it. Only that run and
// the scheduler's late dispatch should be touched on the same workflow.
func TestMorningRestartWithLateProviderQueue(t *testing.T) {
	f, s, c := setup("one")
	f.now = at(10, 50)
	f.runs["org/one"] = []Run{
		{ID: 1, Event: "schedule", Status: "queued", Created: f.now},
		{ID: 2, Event: "workflow_dispatch", Title: "nexus-nightly 1797487200-4-abcdef9876543210", Status: "in_progress", Created: f.now},
		{ID: 3, Event: "workflow_dispatch", Title: "nexus-nightly manual", Status: "queued", Created: f.now},
		{ID: 4, Event: "push", Status: "in_progress", Created: f.now},
		{ID: 5, Event: "pull_request", Status: "queued", Created: f.now},
	}
	var st state
	for i := 0; i < 2; i++ {
		if err := s.tick(context.Background(), c, &st); err != nil {
			t.Fatal(err)
		}
		f.now = f.now.Add(5 * time.Second)
	}
	if len(f.sent) != 0 || len(st.Active) != 0 {
		t.Fatal(f.sent, st.Active)
	}
	for _, r := range f.runs["org/one"] {
		if (r.Conclusion == "cancelled") != (r.ID <= 2) {
			t.Fatalf("incorrect cutoff decision for %+v", r)
		}
	}
}

func TestOutageAndDelayedDispatch(t *testing.T) {
	f, s, c := setup("one")
	var st state
	ctx := context.Background()
	f.beforeResponse = func() { f.now = at(7, 0); f.outage = true }
	if err := s.tick(ctx, c, &st); err == nil || len(f.cancelled) != 1 {
		t.Fatal(err, f.sent, f.cancelled)
	}
	f.now = at(8, 0)
	if err := s.tick(ctx, c, &st); err == nil || len(st.Active) != 1 {
		t.Fatal("lost outstanding run", err)
	}
	f.outage = false
	if err := s.tick(ctx, c, &st); err != nil || len(st.Active) != 0 || len(f.sent) != 1 {
		t.Fatal(err, f.sent)
	}
	f.now = at(1, 0).AddDate(0, 0, 1)
	f.beforeResponse = nil
	if err := s.tick(ctx, c, &st); err != nil || st.Queue[0].Tier != 1 {
		t.Fatal(err, st)
	}
}

func TestLostResponseRecoversByMarker(t *testing.T) {
	f, s, c := setup("one")
	var st state
	f.ambiguous = true
	ctx := context.Background()
	if err := s.tick(ctx, c, &st); err == nil || len(st.Active) != 1 || st.Active[0].ID != 0 {
		t.Fatal(err, st)
	}
	if err := s.tick(ctx, c, &st); err != nil || len(f.sent) != 1 || st.Active[0].ID != 1 {
		t.Fatal(err, f.sent, st)
	}
	f.now = at(7, 0)
	if err := s.tick(ctx, c, &st); err != nil || len(f.cancelled) != 1 {
		t.Fatal(err, f.cancelled)
	}
}

func TestRefuseUntrackedWork(t *testing.T) {
	f, s, c := setup("one")
	var st state
	s.Save = func(st state) error {
		if len(st.Active) > 0 {
			return errors.New("disk full")
		}
		return nil
	}
	if err := s.tick(context.Background(), c, &st); err == nil || len(f.sent) > 0 {
		t.Fatal(err, f.sent)
	}
	c.Projects[0].Workflows[0].File = "../ci.yml"
	if c.validate() == nil {
		t.Fatal("path accepted")
	}
}

func TestRejectedDispatchReleasesSlot(t *testing.T) {
	f, s, c := setup("one", "two")
	f.refuse = true
	var st state
	if err := s.tick(context.Background(), c, &st); err == nil || len(st.Active) > 0 || st.Queue[1].Result != "refused" {
		t.Fatal(err, st)
	}
}

func TestInitialHistoryAndProjectRotation(t *testing.T) {
	f, s, c := setup("a", "b", "c", "d")
	c.Projects[0].Workflows = append(c.Projects[0].Workflows, Workflow{"nightly-second.yml", strings.Repeat("b", 64)})
	f.runs["org/c"] = []Run{{ID: 77, Event: "schedule", Created: at(0, 20), Status: "completed", Conclusion: "cancelled"}}
	f.runs["org/d"] = []Run{{ID: 78, Event: "pull_request", Created: at(0, 20), Status: "completed", Conclusion: "cancelled"}}
	f.changed["org/d"] = true
	for i := int64(0); i < 12; i++ {
		s.Seed = func() int64 { return i }
		q, err := s.plan(context.Background(), c, state{}, at(1, 0))
		if err != nil || len(q) != 5 || q[0].Project.Repo != "org/d" || q[1].Project.Repo != "org/c" || q[1].Tier != 1 || q[2].Project.Repo == q[3].Project.Repo {
			t.Fatal(q, err)
		}
	}
}

func TestNoDispatchAfterPinWithdrawal(t *testing.T) {
	f, s, c := setup("one")
	st := state{Night: f.now}
	var err error
	st.Queue, err = s.plan(context.Background(), c, st, f.now)
	if err != nil {
		t.Fatal(err)
	}
	c.Projects[0].Workflows[0].SHA256 = strings.Repeat("c", 64)
	if err = s.tick(context.Background(), c, &st); err != nil || len(f.sent) != 0 || st.Queue[0].Result != "withdrawn" {
		t.Fatal(f.sent, err, st)
	}
}
