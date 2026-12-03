package main

// The root rule (roots.go) against the shared corpus, tests/wall/root-commands.txt, which the Claude driver's hook
// and project_shell answer too: every case answered, by spelling alone (no path is looked up on disk).

import (
	"os"
	"reflect"
	"strings"
	"testing"
)

const (
	corpusHome = "/home/person"
	corpusAI   = corpusHome + "/NexusWorkspaces/ai"
)

func noDisk(string) (string, bool) { return "", false }

func TestRootRuleAnswersTheSharedCorpus(t *testing.T) {
	text, err := os.ReadFile("../../tests/wall/root-commands.txt")
	if err != nil {
		t.Fatal(err)
	}
	cases := 0
	for n, row := range strings.Split(string(text), "\n") {
		if row == "" || strings.HasPrefix(row, "#") {
			continue
		}
		f := strings.SplitN(row, "\t", 3)
		if len(f) != 3 || (f[0] != "refuse" && f[0] != "allow") {
			t.Fatalf("line %d is not <refuse|allow>\\t<cwd>\\t<command>", n+1)
		}
		cwd := f[1]
		switch cwd {
		case "AI":
			cwd = corpusAI
		case "SUB":
			cwd = corpusAI + "/work/bench"
		}
		cases++
		why := rootRefusal(f[2], cwd, corpusAI, corpusHome, noDisk)
		if f[0] == "refuse" && !strings.HasPrefix(why, rootRule) {
			t.Errorf("line %d must be refused: %s", n+1, f[2])
		}
		if f[0] == "allow" && why != "" {
			t.Errorf("line %d must be allowed: %s (%s)", n+1, f[2], why)
		}
	}
	if cases < 60 {
		t.Fatalf("the corpus is read whole: %d cases", cases)
	}
}

func TestRootRuleResolvesLinksAndTheFirmlink(t *testing.T) {
	links := func(p string) (string, bool) {
		switch p {
		case corpusAI + "/up":
			return "/", true
		case corpusAI + "/data":
			return "/System/Volumes/Data" + corpusHome, true
		}
		return "", false
	}
	if rootRefusal("ls up", corpusAI, corpusAI, corpusHome, links) == "" {
		t.Error("a link to / is the root")
	}
	if rootRefusal("find data -name x", corpusAI, corpusAI, corpusHome, links) == "" {
		t.Error("the firmlink to the home directory is the home directory")
	}
	if why := rootRefusal("ls src", corpusAI, corpusAI, corpusHome, links); why != "" {
		t.Error(why)
	}
}

func TestRootRuleHereDocumentsAndQuotes(t *testing.T) {
	got := simpleCommands("cat <<'EOF' > f\nfind / -name x\nEOF\nls")
	if want := [][]string{{"cat", ">", "f"}, {"ls"}}; !reflect.DeepEqual(got, want) {
		t.Errorf("got %q, want %q", got, want)
	}
	got = simpleCommands(`echo "a / b" && ls /tmp`)
	if want := [][]string{{"echo", "a / b"}, {"ls", "/tmp"}}; !reflect.DeepEqual(got, want) {
		t.Errorf("got %q, want %q", got, want)
	}
}

func TestRootRuleReadsARunsArgv(t *testing.T) {
	for _, argv := range [][]string{{"/usr/bin/find", "/", "-name", "x"}, {"/bin/sh", "-c", "cd / && find ."},
		{"bash", "-lc", "ls ~"}, {"mdfind", "x"}} {
		if argvRefusal(argv, corpusAI, corpusAI, corpusHome, noDisk) == "" {
			t.Errorf("%q must be refused", argv)
		}
	}
	for _, argv := range [][]string{{"go", "test", "./..."}, {"/bin/sh", "-c", "ls src && grep -rn /Users ."}} {
		if why := argvRefusal(argv, corpusAI, corpusAI, corpusHome, noDisk); why != "" {
			t.Errorf("%q must run: %s", argv, why)
		}
	}
}

func TestRootRuleIsTheClaudeDriversWordForWord(t *testing.T) {
	text, err := os.ReadFile("../../drivers/claude/src/roots.ts")
	if err != nil {
		t.Fatal(err)
	}
	s := string(text)
	at := strings.Index(s, "export const kRootRuleText = ")
	body := s[at : at+strings.Index(s[at:], ";\n")]
	var words strings.Builder
	for _, line := range strings.Split(body, "\n") {
		if parts := strings.Split(line, "'"); len(parts) >= 3 {
			words.WriteString(parts[1])
		}
	}
	if words.String() != rootRule {
		t.Errorf("the rule's words differ from roots.ts:\n%s\n%s", words.String(), rootRule)
	}
}
