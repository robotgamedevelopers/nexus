package capabilities

import "testing"

// Each hint a nova-* command ends with becomes the nexus_* call that runs it, the caller's --as dropped (Nexus adds its
// own); a hint that is not plain words, or a command with no tool, is left as written (Emma, 2026-12-02: "next:
// nova-sprint next --as emma" and "next: nova-sandbox probe" sent the AI to stand-ins that refuse).
func TestHintsNameTheNexusTool(t *testing.T) {
	for in, want := range map[string]string{
		"queue empty\nnext: nova-sprint next --as emma\n":   "queue empty\nnext: nexus_sprint {\"action\":\"next\"}\n",
		"CHECK OK backend=x\nnext: nova-sandbox probe\n":    "CHECK OK backend=x\nnext: nexus_sandbox {\"action\":\"probe\"}\n",
		"the queue is empty\nnext: nova-sprint show <card>": "the queue is empty\nnext: nexus_sprint {\"action\":\"show\",\"args\":[\"<card>\"]}",
		"refused; run: nova-fleet rented":                   "refused; run: nexus_fleet {\"action\":\"rented\"}",
		"ADDED box\nnext: nova-fleet join box\n":            "ADDED box\nnext: nexus_fleet {\"action\":\"join\",\"args\":[\"box\"]}\n",
		"gone; run: nova-config machine list --actor rowan": "gone; run: nexus_registry {\"args\":[\"machine\",\"list\"]}",
		// Left as written: a pipe, a quote, sandbox arguments, another program, no hint.
		"next: nova-config schema | psql \"$DSN\"": "next: nova-config schema | psql \"$DSN\"",
		"next: nova-sandbox run --read /x -- make": "next: nova-sandbox run --read /x -- make",
		"next: nova-roadmap render --file X.md":    "next: nova-roadmap render --file X.md",
		"see nova-sprint next --as emma":           "see nova-sprint next --as emma",
		"next: nova-sprint --as emma":              "next: nova-sprint --as emma",
	} {
		if got := string(NexusHints([]byte(in))); got != want {
			t.Errorf("%q\n got %q\nwant %q", in, got, want)
		}
	}
}
