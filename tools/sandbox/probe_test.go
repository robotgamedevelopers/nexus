package main

import (
	"testing"

	"github.com/stretchr/testify/assert"
)

func TestJudgeProbeStepNetDenyRefusal(t *testing.T) {
	t.Parallel()

	denyStep := probeStep{
		name:   "net_deny",
		expect: "deny",
		flags:  []string{"--read", "/tmp", "--net-deny"},
	}
	allowStep := probeStep{
		name:   "tcp_allow",
		expect: "allow",
		flags:  []string{"--read", "/tmp", "--net-deny", "--net-allow", "127.0.0.1:8080"},
	}

	// When wallCheck reports netOK == true, rc == 125 on --net-deny MUST fail.
	got, tail, allowed, failed := judgeProbeStep(denyStep, 125, true)
	assert.Equal(t, "wall_refused", got)
	assert.Contains(t, tail, "FAIL")
	assert.False(t, allowed)
	assert.True(t, failed, "rc==125 on --net-deny must fail when wallCheck reports netOK=true")

	got, tail, allowed, failed = judgeProbeStep(allowStep, 125, true)
	assert.Equal(t, "wall_refused", got)
	assert.Contains(t, tail, "FAIL")
	assert.False(t, allowed)
	assert.True(t, failed, "rc==125 on --net-deny --net-allow must fail when wallCheck reports netOK=true")

	// When wallCheck reports netOK == false, rc == 125 on --net-deny is an expected platform skip.
	got, tail, allowed, failed = judgeProbeStep(denyStep, 125, false)
	assert.Equal(t, "wall_refused", got)
	assert.NotContains(t, tail, "FAIL")
	assert.False(t, allowed)
	assert.False(t, failed, "rc==125 on --net-deny is allowed when wallCheck reports netOK=false")

	// Normal deny/allow results still classify accurately when netOK == true.
	got, tail, allowed, failed = judgeProbeStep(denyStep, 1, true)
	assert.Equal(t, "deny", got)
	assert.Empty(t, tail)
	assert.False(t, allowed)
	assert.False(t, failed)

	got, tail, allowed, failed = judgeProbeStep(allowStep, 0, true)
	assert.Equal(t, "allow", got)
	assert.Empty(t, tail)
	assert.True(t, allowed)
	assert.False(t, failed)
}
