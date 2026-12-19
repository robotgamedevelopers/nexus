package main

// The root rule (docs/policy.md, "No command acts on a root"), for nexus_sandbox's run: no command acts on the root
// directory, the home directory, /Users, /Volumes, /Library, /System or a directory above the AI's own; mdfind is
// refused anywhere. Owner, 2026-11-30, after an AI's `find / -name tla2tools.jar` walked the disk and put up macOS's
// "access your Apple Music" prompt: "find / is explicitly forbidden" and "also anything that acts on the root dir is
// forbidden". The allow-list wall keeps such a command from a private folder; this refuses it before it runs.
//
// The same rule as drivers/claude/src/roots.ts and drivers/rpc/nexus_rpc/roots.py; tests/wall/root-commands.txt is
// the corpus all three answer (roots_test.go).

import (
	"os"
	"path"
	"path/filepath"
	"regexp"
	"slices"
	"strings"
)

var forbiddenRoots = []string{"/", "/Users", "/Volumes", "/Library", "/System", "/home", "/private", "/private/var"}

const firmlink = "/System/Volumes/Data"

// rootRule is the rule's words, in every refusal and in the AIs' standing instructions.
const rootRule = "nexus forbids any command that acts on the root directory, the home directory, /Users, /Volumes, " +
	"/Library, /System or a directory above your own (find, ls, du, stat, cd, globs such as /*, and mdfind anywhere): " +
	"such a walk reaches private folders and puts up macOS privacy prompts. Locate a program with `command -v <name>` " +
	"or a known path, and search only inside your own directory or /tmp."

var (
	searchTools = map[string]bool{"grep": true, "egrep": true, "fgrep": true, "rg": true, "ag": true}
	awkTools    = map[string]bool{"awk": true, "gawk": true, "mawk": true, "nawk": true}
	sedTools    = map[string]bool{"sed": true, "gsed": true}
	shells      = map[string]bool{"sh": true, "bash": true, "zsh": true, "dash": true}
	pathLike    = regexp.MustCompile(`^(/|~|\.|\$HOME|\$\{HOME\})`)
	heredocAt   = regexp.MustCompile(`^<<-?\s*['"]?([A-Za-z_][A-Za-z0-9_]*)['"]?`)
)

// sedLong and awkLong are a script tool's long options, as the short one each stands for (GNU sed, gawk).
var (
	sedLong = map[string]string{"--expression": "-e", "--file": "-f"}
	awkLong = map[string]string{"--file": "-f", "--exec": "-f", "--source": "-e", "--field-separator": "-F", "--assign": "-v"}
)

// withoutScripts is a script tool's words less its program text, which is no path (awk's /[0-9]+/ read as a glob
// on /, re-91323d0f): the first operand unless an option gives the program (-f or -E names a file, -e is the text),
// each -e's value, awk's -F and -v values, and BSD sed's empty -i suffix; the long forms (--expression=, --file=,
// --source= ...) the same as the short. A program file stays a path. Any other command's words as they are. The same
// as roots.ts and roots.py.
func withoutScripts(name string, args []string) []string {
	awk, sed := awkTools[name], sedTools[name]
	if !awk && !sed {
		return args
	}
	var out []string
	program, options := true, true
	for i := 0; i < len(args); i++ {
		w := args[i]
		if options && w == "--" {
			options = false
			continue
		}
		if options && len(w) > 1 && strings.HasPrefix(w, "-") {
			flag, attached := w[:2], len(w) > 2
			if strings.HasPrefix(w, "--") {
				long, _, eq := strings.Cut(w, "=")
				table := awkLong
				if sed {
					table = sedLong
				}
				flag, attached = w, eq
				if short, ok := table[long]; ok {
					flag = short
				}
			}
			file := flag == "-f" || (awk && flag == "-E")
			text := flag == "-e" || (awk && (flag == "-F" || flag == "-v"))
			if file || flag == "-e" {
				program = false
			}
			if text {
				if !attached {
					i++
				}
				continue
			}
			out = append(out, w)
			if file && !attached && i+1 < len(args) {
				i++
				out = append(out, args[i])
			}
			if sed && w == "-i" && i+1 < len(args) && args[i+1] == "" {
				i++
			}
			continue
		}
		if program {
			program = false
			continue
		}
		out = append(out, w)
	}
	return out
}

// simpleCommands is the words of each simple command in a shell line: quotes kept together, a here-document's body
// dropped.
func simpleCommands(line string) [][]string {
	var out [][]string
	var words []string
	var word strings.Builder
	inWord := false
	heredoc := ""
	flush := func() {
		if inWord {
			words = append(words, word.String())
		}
		word.Reset()
		inWord = false
	}
	end := func() {
		flush()
		if len(words) > 0 {
			out = append(out, words)
		}
		words = nil
	}
	for i := 0; i < len(line); i++ {
		c := line[i]
		if c == '\n' && heredoc != "" {
			end()
			close := regexp.MustCompile(`\n[\t ]*` + regexp.QuoteMeta(heredoc) + `[\t ]*(\n|$)`)
			m := close.FindStringSubmatchIndex(line[i:])
			if m == nil {
				i = len(line)
			} else {
				i += m[1] - 1 // the loop's step goes past the delimiter's line
			}
			heredoc = ""
			continue
		}
		switch {
		case c == '\\' && i+1 < len(line):
			i++
			word.WriteByte(line[i])
			inWord = true
		case c == '\'' || c == '"':
			stop := strings.IndexByte(line[i+1:], c)
			if stop < 0 {
				stop = len(line)
			} else {
				stop += i + 1
			}
			word.WriteString(line[i+1 : stop])
			inWord = true
			i = stop
		case c == '<' && i+1 < len(line) && line[i+1] == '<' && (i+2 >= len(line) || line[i+2] != '<'):
			flush()
			if m := heredocAt.FindStringSubmatch(line[i:]); m != nil {
				heredoc = m[1]
				i += len(m[0]) - 1
			} else {
				i++
			}
		case strings.IndexByte(";&|()\n", c) >= 0:
			end()
		case c == ' ' || c == '\t':
			flush()
		default:
			word.WriteByte(c)
			inWord = true
		}
	}
	end()
	return out
}

// realpathFunc resolves a path on disk, or reports false when there is none.
type realpathFunc func(string) (string, bool)

func diskRealpath(p string) (string, bool) {
	r, err := filepath.EvalSymlinks(p)
	if err != nil {
		return "", false
	}
	return r, true
}

// landing is where a path spelling lands from cwd: ~ and $HOME expanded, .. taken, the firmlink folded, a link resolved.
func landing(raw, cwd, home string, realpath realpathFunc) string {
	p := raw
	for _, h := range []string{"${HOME}", "$HOME", "~"} {
		if p == h || strings.HasPrefix(p, h+"/") {
			p = home + p[len(h):]
			break
		}
	}
	if !path.IsAbs(p) {
		p = path.Join(cwd, p)
	}
	at := path.Clean(p)
	if r, ok := realpath(at); ok {
		at = r
	}
	if at == firmlink {
		return "/"
	}
	if strings.HasPrefix(at, firmlink+"/") {
		at = at[len(firmlink):]
	}
	return at
}

func pathOf(word string) (string, bool) {
	w := word
	if eq := strings.IndexByte(w, '='); strings.HasPrefix(w, "-") && eq > 0 {
		w = w[eq+1:]
	}
	if !pathLike.MatchString(w) {
		return "", false
	}
	if g := strings.IndexAny(w, "*?["); g >= 0 {
		fixed := w[:g]
		switch {
		case fixed == "/":
			w = "/"
		case strings.HasSuffix(fixed, "/"):
			w = fixed[:len(fixed)-1]
		case fixed == "":
			w = "."
		default:
			w = path.Dir(fixed)
		}
	}
	return w, true
}

// rootRefusal says why the rule refuses a shell line run in cwd by the AI whose directory is aiDir, or "".
func rootRefusal(line, cwd, aiDir, home string, realpath realpathFunc) string {
	resolve := func(p string) string {
		if r, ok := realpath(p); ok {
			return r
		}
		return p
	}
	own, realHome := resolve(aiDir), resolve(home)
	forbidden := func(at string) bool {
		if slices.Contains(forbiddenRoots, at) || at == home || at == realHome {
			return true
		}
		return at != own && (at == "/" || strings.HasPrefix(own, at+"/"))
	}
	refuse := func(what string) string { return rootRule + " (refused: " + what + ")" }
	here := landing(cwd, "/", home, realpath)
	if forbidden(here) {
		return refuse("the command would run in " + here)
	}
	for _, words := range simpleCommands(line) {
		name := path.Base(words[0])
		if name == "mdfind" {
			return refuse("mdfind searches the whole machine")
		}
		if name == "cd" || name == "pushd" {
			target := "~"
			for _, w := range words[1:] {
				if !strings.HasPrefix(w, "-") {
					target = w
					break
				}
			}
			at := landing(target, here, home, realpath)
			if forbidden(at) {
				return refuse(strings.Join(words, " ") + " goes to " + at)
			}
			here = at
			continue
		}
		args := withoutScripts(name, slices.Clone(words[1:]))
		if searchTools[name] && !slices.Contains(args, "-e") {
			for k, w := range args {
				if !strings.HasPrefix(w, "-") {
					args = slices.Delete(args, k, k+1)
					break
				}
			}
		}
		for _, w := range args {
			p, ok := pathOf(w)
			if !ok {
				if strings.HasPrefix(w, "-") || strings.Contains(w, "=") {
					continue
				}
				if _, onDisk := realpath(path.Join(here, w)); !onDisk {
					continue
				}
				p = w
			}
			if at := landing(p, here, home, realpath); forbidden(at) {
				return refuse(w + " is " + at)
			}
		}
	}
	return ""
}

// argvRefusal is the rule for a run's argv: a shell's -c script is read as a shell line, any other argv as its words.
func argvRefusal(argv []string, cwd, aiDir, home string, realpath realpathFunc) string {
	if len(argv) == 0 {
		return ""
	}
	if shells[path.Base(argv[0])] {
		for i := 1; i+1 < len(argv); i++ {
			if strings.HasPrefix(argv[i], "-") && strings.Contains(argv[i], "c") && !strings.HasPrefix(argv[i], "--") {
				return rootRefusal(argv[i+1], cwd, aiDir, home, realpath)
			}
		}
	}
	quoted := make([]string, len(argv))
	for i, w := range argv {
		quoted[i] = "'" + strings.ReplaceAll(w, "'", "") + "'"
	}
	return rootRefusal(strings.Join(quoted, " "), cwd, aiDir, home, realpath)
}

// runArgv is the command a nova-sandbox run's arguments name, after their "--".
func runArgv(args []string) []string {
	if i := slices.Index(args, "--"); i >= 0 {
		return args[i+1:]
	}
	return nil
}

// homeOf is the home directory the helper was given.
func homeOf(env []string) string {
	return envValue(env, "HOME")
}

// runDir is the directory a run starts in, as the rule sees it: the first it is granted, or the temporary directory
// when it is granted none (nova-sandbox then runs it there, in no file of the AI's).
func runDir(dir string) string {
	if dir == "" {
		return os.TempDir()
	}
	return dir
}
