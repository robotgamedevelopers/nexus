package main

import (
	"os"
	"reflect"
	"regexp"
	"strings"
	"testing"
)

// Every helper is one of src/launch_mode.h's kGoVerbs, in its order, and every verb there is a helper here: nexus
// sends exactly these to nexus_go_main.
func TestVerbsAreLaunchModes(t *testing.T) {
	header, err := os.ReadFile("../../src/launch_mode.h")
	if err != nil {
		t.Fatal(err)
	}
	list := regexp.MustCompile(`kGoVerbs\[\]\s*=\s*\{([^}]*)\}`).FindSubmatch(header)
	if list == nil {
		t.Fatal("src/launch_mode.h has no kGoVerbs")
	}
	var want []string
	for _, m := range regexp.MustCompile(`"([^"]+)"`).FindAllSubmatch(list[1], -1) {
		want = append(want, string(m[1]))
	}
	var got []string
	for _, h := range helpers {
		got = append(got, h.verb)
	}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("helpers %q, src/launch_mode.h kGoVerbs %q", got, want)
	}
}

// run finds a helper by its name (argv[0], any folder) or its verb (argv[1]) and gives it os.Args as its own.
func TestRunDispatchesByNameAndVerb(t *testing.T) {
	saved, savedArgs := helpers, os.Args
	defer func() { helpers, os.Args = saved, savedArgs }()
	var seen [][]string
	record := func() { seen = append(seen, append([]string(nil), os.Args...)) }
	helpers = []helper{{"reserve", record}, {"tools", record}}
	cases := []struct {
		argv []string
		want []string
		code int
	}{
		{[]string{"/opt/b/bin/nexus-reserve", "mcp-call", "x"}, []string{"/opt/b/bin/nexus-reserve", "mcp-call", "x"}, 0},
		{[]string{"nexus-tools"}, []string{"nexus-tools"}, 0},
		{[]string{"/a/Nexus.app/Contents/MacOS/Nexus", "reserve", "--watch", "1", "2"}, []string{"nexus-reserve", "--watch", "1", "2"}, 0},
		{[]string{"/b/nexus", "tools"}, []string{"nexus-tools"}, 0},
		{[]string{"/b/nexus", "server"}, nil, 2},
		{[]string{"/b/nexus-reservex", "reserves"}, nil, 2},
		{[]string{"/b/nexus"}, nil, 2},
		{nil, nil, 2},
	}
	for _, c := range cases {
		seen = nil
		if code := run(c.argv); code != c.code {
			t.Errorf("run(%q) = %d, want %d", c.argv, code, c.code)
		}
		if c.want == nil {
			if len(seen) != 0 {
				t.Errorf("run(%q) ran a helper with %q", c.argv, seen)
			}
			continue
		}
		if len(seen) != 1 || !reflect.DeepEqual(seen[0], c.want) {
			t.Errorf("run(%q): helper saw %q, want %q", c.argv, seen, c.want)
		}
	}
	if !strings.HasPrefix(helpers[0].name(), "nexus-") {
		t.Fatal("a helper's name is nexus-<verb>")
	}
}
