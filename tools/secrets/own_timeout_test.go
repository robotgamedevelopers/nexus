package main

// The AI's own timeoutSeconds on nexus_secrets exec and nexus_registry has no ceiling (Glenn, 2026-12-05: "A tool
// timeout should be whatever length of time you want to set. There doesn't need to be a limit."): any whole number of
// seconds from 1 up reaches the command's deadline as given, one past what time.Duration counts is no deadline (never a
// negative one), and anything else is refused, in words, before anything runs. The fake machine runs nothing and nothing
// here waits.

import (
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

func TestTimeoutSecondsHasNoCeiling(t *testing.T) {
	s := newExecServer(t)
	year := 365 * 24 * 3600
	for _, seconds := range []int{601, 14401, year} {
		s.runs = nil
		_, err := s.call(t, "rowan", "work", map[string]any{"action": "exec", "only": []string{"API_KEY"},
			"command": []string{"deploy"}, "timeoutSeconds": seconds})
		require.NoError(t, err, seconds)
		require.Len(t, s.runs, 1, seconds)
		assert.True(t, s.runs[0].deadline, seconds)
		assert.Greater(t, s.runs[0].left, time.Duration(seconds-60)*time.Second, "the AI's own seconds, never cut to 600")
	}
	s.runs = nil
	_, err := s.call(t, "rowan", "work", map[string]any{"action": "exec", "only": []string{"API_KEY"},
		"command": []string{"deploy"}, "timeoutSeconds": int64(9_000_000_000_000_000_000)})
	require.NoError(t, err)
	require.Len(t, s.runs, 1)
	assert.False(t, s.runs[0].deadline, "past what time.Duration counts is no deadline, never an overflow")
	s.runs = nil
	_, err = s.call(t, "rowan", "work", map[string]any{"action": "exec", "only": []string{"API_KEY"}, "command": []string{"deploy"}})
	require.NoError(t, err)
	require.Len(t, s.runs, 1)
	assert.InDelta(t, float64(storeExecDefaultSeconds), s.runs[0].left.Seconds(), 60, "no timeoutSeconds: the default")
}

func TestTimeoutSecondsThatIsNoWholeNumberFromOneUpIsRefusedBeforeAnythingRuns(t *testing.T) {
	s := newExecServer(t)
	for _, bad := range []any{0, -1, 1.5, "60", true} {
		for _, request := range []map[string]any{
			{"action": "exec", "only": []string{"API_KEY"}, "command": []string{"deploy"}, "timeoutSeconds": bad},
			{"action": "registry", "args": []string{"machine", "list"}, "timeoutSeconds": bad},
		} {
			s.runs = nil
			_, err := s.call(t, "rowan", "work", request)
			require.Error(t, err, bad)
			assert.Equal(t, timeoutWords, err.Error(), bad)
			assert.Empty(t, s.runs, bad)
		}
	}
}
