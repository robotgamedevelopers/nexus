package planted

import (
	"testing"
	"time"
)

// TestHangs never ends on its own: go-tests.sh's self-test runs it under a 2 s timeout and expects the dump.
func TestHangs(t *testing.T) { time.Sleep(time.Hour) }
