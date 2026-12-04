package main

// What nexus_sprint returns by default for show and queue: a compact answer an AI can read in a status check, never the
// whole store. nova-sprint's show with no record prints every card of the epoch (about 1 MB on 2026-12-01) and queue a
// line per producer (about 210 KB): either would fill an AI's context. The verbs run as nova-sprint has them; only what
// the tool returns changes, and `full: true` returns nova-sprint's output whole, as before.

import (
	"bytes"
	"encoding/json"
	"fmt"
	"slices"
	"strings"
)

// kSummaryCap is the most a default show or queue returns.
const kSummaryCap = 16 << 10

// kQueueLines is how many of the queue's producers a summary lists, in deal order.
const kQueueLines = 40

// shaped is nova-sprint's successful output of a show or queue as the tool returns it by default.
func shaped(verb string, args []string, out []byte) []byte {
	switch verb {
	case "show":
		if positional(args) == "" && !slices.Contains(args, "--stitch") {
			if s, ok := snapshotSummary(out); ok {
				return s
			}
		}
	case "queue":
		// A summary whenever the whole would be more than the summary lists: by default an AI reads the counts and the
		// first producers, never the whole list, however small the bytes.
		if len(out) > kSummaryCap || len(producersOf(out)) > kQueueLines {
			return queueSummary(out)
		}
	default:
		return out
	}
	return capped(verb, out)
}

// positional is the first argument that is not a flag, or "".
func positional(args []string) string {
	for _, a := range args {
		if !strings.HasPrefix(a, "-") {
			return a
		}
	}
	return ""
}

// framed splits nova-sprint's output into its lines and its closing next line.
func framed(out []byte) (lines []string, next string) {
	lines = strings.Split(strings.TrimRight(string(out), "\n"), "\n")
	if n := len(lines); n > 0 && strings.HasPrefix(lines[n-1], "next: ") {
		next, lines = lines[n-1], lines[:n-1]
	}
	return lines, next
}

func kb(n int) string { return fmt.Sprintf("%d KB", (n+1023)/1024) }

// capped is out whole when it is under the cap, else its first lines up to the cap and a line saying what was left out.
func capped(verb string, out []byte) []byte {
	if len(out) <= kSummaryCap {
		return out
	}
	cut := bytes.LastIndexByte(out[:kSummaryCap], '\n') + 1
	return append(slices.Clone(out[:cut]), fmt.Sprintf("nexus: %s printed %s; the first %s are above. full: true returns all of it.\n",
		verb, kb(len(out)), kb(cut))...)
}

// queueLines splits the queue's output into the lines before its first producer, its producers (a line each, in deal
// order) and its closing next line.
func queueLines(out []byte) (head, producers []string, next string) {
	lines, next := framed(out)
	for _, l := range lines {
		if strings.Contains(l, " stream=") && strings.Contains(l, " state=") {
			producers = append(producers, l)
		} else if len(producers) == 0 {
			head = append(head, l)
		}
	}
	return head, producers, next
}

func producersOf(out []byte) []string {
	_, producers, _ := queueLines(out)
	return producers
}

// queueSummary is the queue's count by state and by stream, its first producers in deal order, and how to get the rest.
func queueSummary(out []byte) []byte {
	head, producers, next := queueLines(out)
	field := func(line, name string) string {
		for _, f := range strings.Fields(line) {
			if v, ok := strings.CutPrefix(f, name+"="); ok {
				return v
			}
		}
		return "-"
	}
	var b strings.Builder
	for _, h := range head {
		b.WriteString(h + "\n")
	}
	fmt.Fprintf(&b, "queue: %d producers not yet final (nova-sprint printed %s; this is a summary)\n", len(producers), kb(len(out)))
	fmt.Fprintf(&b, "by state: %s\n", counted(producers, func(l string) string { return field(l, "state") }))
	fmt.Fprintf(&b, "by stream: %s\n", counted(producers, func(l string) string { return field(l, "stream") }))
	shown := producers[:min(len(producers), kQueueLines)]
	fmt.Fprintf(&b, "first %d in deal order:\n", len(shown))
	for _, p := range shown {
		b.WriteString(p + "\n")
	}
	b.WriteString(`nexus: full: true returns every line; args ["--stream","<s>"] narrows it to one stream; show <card> reads one card.` + "\n")
	if next != "" {
		b.WriteString(next + "\n")
	}
	return capped("queue", []byte(b.String()))
}

// counted is "a=3 b=1" over items by key, the most first, then by name.
func counted(items []string, key func(string) string) string {
	n := map[string]int{}
	for _, it := range items {
		n[key(it)]++
	}
	return countLine(n)
}

func countLine(n map[string]int) string {
	keys := make([]string, 0, len(n))
	for k := range n {
		keys = append(keys, k)
	}
	slices.SortFunc(keys, func(a, b string) int {
		if n[a] != n[b] {
			return n[b] - n[a]
		}
		return strings.Compare(a, b)
	})
	var parts []string
	for _, k := range keys {
		parts = append(parts, fmt.Sprintf("%s=%d", k, n[k]))
	}
	if len(parts) == 0 {
		return "none"
	}
	return strings.Join(parts, " ")
}

// snapshot is the part of show's whole snapshot (nova-sprint's store.Snapshot, cards shown once) a summary reads.
type snapshot struct {
	Seq        int64
	Epoch      int
	Policy     int
	Stopped    bool
	StopReason string
	Identity   struct{ Name, Email string }
	Streams    map[string]struct {
		Held bool `json:"held"`
		Pos  int  `json:"pos"`
	}
	Rows map[string]struct {
		State string `json:"state"`
		Role  string `json:"role"`
		Held  bool   `json:"held"`
	}
	Cards map[string]struct {
		Of    string `json:"of"`
		State string `json:"state"`
	}
	Judgements map[string]struct {
		State string `json:"state"`
	}
}

// body is the JSON object in show's output: from its first line that opens an object to the last that closes one.
func body(out []byte) ([]string, []byte, string) {
	lines, next := framed(out)
	start := slices.IndexFunc(lines, func(l string) bool { return l == "{" })
	end := len(lines) - 1
	for end >= 0 && lines[end] != "}" {
		end--
	}
	if start < 0 || end < start {
		return nil, nil, next
	}
	return lines[:start], []byte(strings.Join(lines[start:end+1], "\n")), next
}

// snapshotSummary is show's whole snapshot in a few lines: the epoch, the sprint's state and identity, its streams and
// rows, its cards and judgements by state. ok is false when out is not a snapshot.
func snapshotSummary(out []byte) ([]byte, bool) {
	head, object, next := body(out)
	var s snapshot
	if object == nil || json.Unmarshal(object, &s) != nil || s.Epoch == 0 {
		return nil, false
	}
	var b strings.Builder
	for _, h := range head {
		b.WriteString(h + "\n")
	}
	fmt.Fprintf(&b, "sprint epoch=%d seq=%d policy=%d stopped=%t", s.Epoch, s.Seq, s.Policy, s.Stopped)
	if s.StopReason != "" {
		fmt.Fprintf(&b, " reason=%q", s.StopReason)
	}
	b.WriteString(" (a summary of show; nova-sprint printed " + kb(len(out)) + ")\n")
	if s.Identity.Name != "" || s.Identity.Email != "" {
		fmt.Fprintf(&b, "identity: %s <%s>\n", s.Identity.Name, s.Identity.Email)
	} else {
		b.WriteString("identity: not set\n")
	}
	streams := make([]string, 0, len(s.Streams))
	for name := range s.Streams {
		streams = append(streams, name)
	}
	slices.SortFunc(streams, func(a, b string) int {
		if s.Streams[a].Pos != s.Streams[b].Pos {
			return s.Streams[a].Pos - s.Streams[b].Pos
		}
		return strings.Compare(a, b)
	})
	for i, name := range streams {
		if s.Streams[name].Held {
			streams[i] = name + "(held)"
		}
	}
	fmt.Fprintf(&b, "streams (%d): %s\n", len(streams), strings.Join(streams, " "))
	rows := make([]string, 0, len(s.Rows))
	for name, r := range s.Rows {
		row := name + ":" + cmpOr(r.Role, "unhooked") + "/" + cmpOr(r.State, "-")
		if r.Held {
			row += "(held)"
		}
		rows = append(rows, row)
	}
	slices.Sort(rows)
	fmt.Fprintf(&b, "rows (%d): %s\n", len(rows), strings.Join(rows, " "))
	producers, consumers := map[string]int{}, map[string]int{}
	for _, c := range s.Cards {
		if c.Of == "" {
			producers[c.State]++
		} else {
			consumers[c.State]++
		}
	}
	fmt.Fprintf(&b, "cards (%d): producers %s; consumers %s\n", len(s.Cards), countLine(producers), countLine(consumers))
	judgements := map[string]int{}
	for _, j := range s.Judgements {
		judgements[j.State]++
	}
	fmt.Fprintf(&b, "judgements (%d): %s\n", len(s.Judgements), countLine(judgements))
	b.WriteString(`nexus: full: true returns the whole snapshot; show <card|stream|row> reads one record; queue lists the producers in deal order.` + "\n")
	if next != "" {
		b.WriteString(next + "\n")
	}
	return capped("show", []byte(b.String())), true
}

func cmpOr(v, or string) string {
	if v == "" {
		return or
	}
	return v
}

// identityOf is the sprint's commit identity from show's whole snapshot, as nova-sprint identity prints it, or the
// refusal it gives when none is set; ok is false when out is not a snapshot.
func identityOf(out []byte) (result, bool) {
	_, object, next := body(out)
	var s snapshot
	if object == nil || json.Unmarshal(object, &s) != nil || s.Epoch == 0 {
		return result{}, false
	}
	if s.Identity.Name == "" && s.Identity.Email == "" {
		return result{Output: []byte("SPRINT REFUSED identity: the sprint has no commit identity; the coordinator sets it: nova-sprint identity --name \"<git user.name>\" --email \"<git user.email>\" --reason \"<why>\"\n"), Code: 1}, true
	}
	text := fmt.Sprintf("IDENTITY %s <%s>\n", s.Identity.Name, s.Identity.Email)
	if next != "" {
		text += next + "\n"
	}
	return result{Output: []byte(text)}, true
}
