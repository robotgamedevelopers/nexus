package main

// A tool's answer lands in the AI's context window, so the default answer is small: a catalog of every verb is a
// summary until the AI asks for a family (or all of it with "full"), and a bundled file longer than answerCap is its
// first answerCap bytes with one line saying how big it is and how to get the rest.

import (
	"fmt"
	"slices"
	"strings"
)

// answerCap is the most a default answer holds.
const answerCap = 16 * 1024

// head is text as given when it fits answerCap or full is asked for, else its first lines up to answerCap and a final
// line naming the size and the flag.
func head(text, what string, full bool) string {
	if full || len(text) <= answerCap {
		return text
	}
	cut := strings.LastIndexByte(text[:answerCap], '\n') + 1
	if cut == 0 {
		cut = answerCap
	}
	return text[:cut] + fmt.Sprintf("\n[%s is %d bytes; this is the first %d. Ask again with \"full\": true for all of it.]\n", what, len(text), cut)
}

// catalogSummary is catalog with no tool and no name: each family with its verb count by status, and how to narrow.
func catalogSummary(all []port) string {
	var out strings.Builder
	names := families(all)
	fmt.Fprintf(&out, "Catalog: %d verbs in %d families (the summary; rows are long).\n", len(all), len(names))
	for _, f := range names {
		count := map[string]int{}
		total := 0
		for _, row := range all {
			if row.Tool == f {
				count[row.Status]++
				total++
			}
		}
		var statuses []string
		for status := range count {
			statuses = append(statuses, status)
		}
		slices.Sort(statuses)
		for i, status := range statuses {
			statuses[i] = fmt.Sprintf("%d %s", count[status], status)
		}
		fmt.Fprintf(&out, "  %s: %d verbs (%s)\n", f, total, strings.Join(statuses, ", "))
	}
	out.WriteString("A family's rows: {\"action\":\"catalog\",\"tool\":\"<family>\"}; one verb's: add \"name\". Every row: add \"full\":true " +
		"(about 30 KB). The verbs by family with the tool that runs each: {\"action\":\"help\"}.\n")
	return out.String()
}
