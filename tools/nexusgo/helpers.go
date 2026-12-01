// The Go half of the one program, nexus (docs/builds.md "One program"): every Go helper, linked into nexus as one Go
// c-archive, libnexusgo.a (CMakeLists.txt), so one Go runtime serves them all and nothing in bin/ is a separate Go
// program. nexus calls nexus_go_main (export.go) for a helper's name or verb (src/launch_mode.h kGoVerbs), which
// dispatches here. Built as a plain program (`go build`, never shipped) it is the same dispatch, for the Go, Python and
// Node tests that run a helper without building nexus.
package main

import (
	"fmt"
	"os"
	"strings"

	"nexus.local/cairn"
	"nexus.local/config"
	"nexus.local/nova"
	"nexus.local/reserve"
	"nexus.local/roadmap"
	"nexus.local/sandbox"
	"nexus.local/secrets"
	"nexus.local/sprint"
	"nexus.local/toolkit"
)

// A helper: its verb (`nexus <verb> ...`), its name (nexus-<verb>, a link in bin/: argv[0]), and its main, which reads
// os.Args as the helper's own and exits the process. The verbs are src/launch_mode.h's kGoVerbs, in the same order
// (TestVerbsAreLaunchModes).
type helper struct {
	verb string
	main func()
}

var helpers = []helper{
	{"reserve", reserve.Main},
	{"nova", nova.Main},
	{"sprint", sprint.Main},
	{"secrets", secrets.Main},
	{"sandbox", sandbox.Main},
	{"roadmap", roadmap.Main},
	{"cairn", cairn.Main},
	{"config", config.Main},
	{"tools", toolkit.Main},
}

// name is the helper's program name: nexus-<verb>.
func (h helper) name() string { return "nexus-" + h.verb }

// baseName is the last part of a path.
func baseName(path string) string {
	return path[strings.LastIndexByte(path, '/')+1:]
}

// run starts the helper that argv names, by its name (argv[0], a link) or its verb (argv[1]), with os.Args as that
// helper's own: [nexus-<verb>, its arguments...]. A helper's main exits the process; one that returns is done (0).
// Anything else is a usage error (2).
func run(argv []string) int {
	if len(argv) > 0 {
		name := baseName(argv[0])
		for _, h := range helpers {
			if name == h.name() {
				os.Args = argv
				h.main()
				return 0
			}
		}
	}
	if len(argv) > 1 {
		for _, h := range helpers {
			if argv[1] == h.verb {
				os.Args = append([]string{h.name()}, argv[2:]...)
				h.main()
				return 0
			}
		}
	}
	verbs := make([]string, len(helpers))
	for i, h := range helpers {
		verbs[i] = h.verb
	}
	fmt.Fprintf(os.Stderr, "nexus: no such Go helper; the helpers are %s (nexus <verb>, or the name nexus-<verb>)\n",
		strings.Join(verbs, ", "))
	return 2
}
