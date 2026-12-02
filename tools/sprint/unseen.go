package main

// nova-sprint's UNSEEN line, as an AI in Nexus is given it. nova-sprint starts a coordinator's output with "UNSEEN <n>
// judgements open, oldest <age>: " and a fix for a harness whose bus hook wakes no one (modules/verbs/unseen.go
// unseenFix): run the bus hook under the harness's wake tool. An AI in Nexus cannot do that and need not: the Nexus
// server keeps its bus hook and shows it each NEEDS YOU the sprint sends as a turn (src/server/bus_sprint.h; the
// helper runs nova-sprint with NOVA_SPRINT_BUS_OWNER=nexus-server). The count is true and is kept; only the fix is
// replaced, by the one the AI can act on: the judgements wait for its answer.

import (
	"bytes"
	"context"
	"regexp"

	"nexus.local/capabilities"
)

// kUnseenUpstreamFix is nova-sprint's fix on the UNSEEN line (modules/verbs/unseen.go unseenFix, v2.0.65).
const kUnseenUpstreamFix = "your pushes are not waking you: run your bus hook under your harness's wake tool (nova-sprint help playbook coordinator)"

// kUnseenNexusFix is that fix for an AI in Nexus.
const kUnseenNexusFix = "nexus keeps your bus hook and shows you each NEEDS YOU as a turn, so nothing is missing from your wake: " +
	"these judgements wait for your answer. nexus_sprint next lists them; nexus_sprint judge <id> <choice> --reason <why> answers one"

// unseenLine is the UNSEEN line with nova-sprint's fix, at the start of a line.
var unseenLine = regexp.MustCompile(`(?m)^(UNSEEN [0-9]+ judgements open, oldest [^:\n]+: )` + regexp.QuoteMeta(kUnseenUpstreamFix) + `$`)

// inNexus is nova-sprint's output with the UNSEEN line's fix replaced by kUnseenNexusFix, and each "next:" hint
// naming a nova-* command as the nexus_* call that runs it (capabilities.NexusHints); any other output as it is.
func inNexus(out []byte) []byte {
	out = capabilities.NexusHints(out)
	if !bytes.Contains(out, []byte(kUnseenUpstreamFix)) {
		return out
	}
	return unseenLine.ReplaceAll(out, []byte("${1}"+kUnseenNexusFix))
}

// inNexusRun is run with each output passed through inNexus.
func inNexusRun(run runner) runner {
	return func(ctx context.Context, argv, env []string, dir string, stdin []byte) (result, error) {
		r, err := run(ctx, argv, env, dir, stdin)
		r.Output = inNexus(r.Output)
		return r, err
	}
}
