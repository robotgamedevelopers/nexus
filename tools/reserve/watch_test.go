package reserve

import (
	"testing"
	"time"

	"slices"
)

// fakeGuard has the parent gone after parentLives checks and the group gone
// after groupLives checks, and records the kill and the sleeps.
func fakeGuard(parentLives, groupLives int) (guard, *int, *[]time.Duration) {
	kills, slept := 0, []time.Duration(nil)
	pc, gc := 0, 0
	return guard{
		parentGone: func() bool { pc++; return pc > parentLives },
		groupGone:  func() bool { gc++; return gc > groupLives },
		killGroup:  func() { kills++ },
		sleep: func(d time.Duration) {
			slept = append(slept, d)
		},
	}, &kills, &slept
}

func TestWatchKillsTheGroupWhenTheParentIsGone(t *testing.T) {
	t.Parallel()
	g, kills, sleeps := fakeGuard(2, 100)
	if !g.watch() || *kills != 1 || !slices.Equal(*sleeps, []time.Duration{poll, poll}) {
		t.Fatal("expected one group termination after two polls")
	}
}

func TestWatchLeavesAGroupWhenTheParentOutlivesIt(t *testing.T) {
	t.Parallel()
	g, kills, _ := fakeGuard(100, 3)
	if g.watch() || *kills != 0 {
		t.Fatal("watcher should leave an ended group alone")
	}
}

func TestWatchKillsNothingWhenTheGroupIsAlreadyGone(t *testing.T) {
	t.Parallel()
	g, kills, sleeps := fakeGuard(0, 0)
	if g.watch() || *kills != 0 || len(*sleeps) != 0 {
		t.Fatal("already empty group")
	}
}
