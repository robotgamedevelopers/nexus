package planted

import "testing"

// TestNotRunHere passes, and says a part of it could not run here: NEXUS_GO_TESTS_NOT_RUN_FAILS=1 fails it.
func TestNotRunHere(t *testing.T) { t.Log("NOT RUN: the planted part: this host cannot run it") }
