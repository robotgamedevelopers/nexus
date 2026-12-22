package main

import (
	"fmt"
	"os"
	"strings"
	"testing"
)

// Every possible input to both Go decisions is a row. Nightly.tla consumes
// these same rows on each step, including queued and running cutoffs.
func TestNightlyTrace(t *testing.T) {
	bits := []bool{false, true}
	tla := map[bool]string{false: "FALSE", true: "TRUE"}
	var ranks, actions []string
	for _, changed := range bits {
		for _, unfinished := range bits {
			rank := tier(changed, unfinished)
			ranks = append(ranks, fmt.Sprintf("<<%s, %s, %d>>", tla[changed], tla[unfinished], rank))
		}
	}
	for _, in := range bits {
		for _, active := range bits {
			for _, pending := range bits {
				action := directive(in, active, pending)
				row := fmt.Sprintf("<<%s, %s, %s, %q>>", tla[in], tla[active], tla[pending], action)
				actions = append(actions, row)
			}
		}
	}

	const path = "model/NightlyTrace.tla"
	want, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	got := "------------------------- MODULE NightlyTrace -------------------------\n" +
		"Tiers == {\n    " + strings.Join(ranks, ",\n    ") + "\n}\n" +
		"Decisions == {\n    " + strings.Join(actions, ",\n    ") + "\n}\n" +
		"=======================================================================\n"
	if got != strings.ReplaceAll(string(want), "\r\n", "\n") {
		t.Fatalf("scheduler changed relative to %s, check priority and cutoff before updating the model\n%s", path, got)
	}
}
