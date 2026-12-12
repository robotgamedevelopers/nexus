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
	shells      = map[string]bool{"sh": true, "bash": true, "zsh": true, "dash": true}
	cmdWrappers = map[string]bool{"env": true, "command": true, "exec": true, "nohup": true, "nice": true, "time": true, "builtin": true}
	pathLike    = regexp.MustCompile(`^(/|~|\.|\$HOME|\$\{HOME)`)
	heredocAt   = regexp.MustCompile(`^<<-?\s*['"]?([A-Za-z_][A-Za-z0-9_]*)['"]?`)
	envAssign   = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_]*=`)
)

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
		case c == '#' && !inWord:
			nl := strings.IndexByte(line[i:], '\n')
			if nl < 0 {
				i = len(line)
			} else {
				i += nl - 1
			}
		case c == '\\' && i+1 < len(line):
			i++
			word.WriteByte(line[i])
			inWord = true
		case c == '\'':
			stop := strings.IndexByte(line[i+1:], '\'')
			if stop < 0 {
				stop = len(line)
			} else {
				stop += i + 1
			}
			word.WriteString(line[i+1 : stop])
			inWord = true
			i = stop
		case c == '"':
			inWord = true
			j := i + 1
			for j < len(line) {
				if line[j] == '\\' && j+1 < len(line) && strings.IndexByte("\"\\$`", line[j+1]) >= 0 {
					word.WriteByte(line[j+1])
					j += 2
					continue
				}
				if line[j] == '"' {
					break
				}
				word.WriteByte(line[j])
				j++
			}
			i = j
		case c == '<' && i+1 < len(line) && line[i+1] == '<' && (i+2 >= len(line) || line[i+2] != '<'):
			flush()
			if m := heredocAt.FindStringSubmatch(line[i:]); m != nil {
				heredoc = m[1]
				i += len(m[0]) - 1
			} else {
				i++
			}
		case strings.IndexByte(";&|()`\n", c) >= 0:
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
	if strings.HasPrefix(p, "${HOME") && len(p) > len("${HOME") {
		if p == "${HOME}" || strings.HasPrefix(p, "${HOME}/") {
			p = home + p[len("${HOME}"):]
		} else if c := p[len("${HOME")]; c != '_' && (c < 'A' || c > 'Z') && (c < 'a' || c > 'z') && (c < '0' || c > '9') {
			p = home
		}
	} else {
		for _, h := range []string{"$HOME", "~"} {
			if p == h || strings.HasPrefix(p, h+"/") {
				p = home + p[len(h):]
				break
			}
		}
		if strings.HasPrefix(p, "~") && p != "~" && !strings.HasPrefix(p, "~/") {
			p = home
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
	g := -1
	for idx := 0; idx < len(w); idx++ {
		if w[idx] == '*' || w[idx] == '?' || w[idx] == '[' || (w[idx] == '{' && (idx == 0 || w[idx-1] != '$')) {
			g = idx
			break
		}
	}
	if g >= 0 {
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

func unwrapCommand(words []string) []string {
	i := 0
	for i < len(words) {
		if envAssign.MatchString(words[i]) {
			i++
			continue
		}
		base := path.Base(words[i])
		if !cmdWrappers[base] {
			break
		}
		i++
		for i < len(words) {
			if words[i] == "--" {
				i++
				break
			}
			if base == "env" && envAssign.MatchString(words[i]) {
				i++
				continue
			}
			if strings.HasPrefix(words[i], "-") {
				flag := words[i]
				i++
				if (flag == "-u" || flag == "-C" || flag == "-S" || flag == "-n") && i < len(words) {
					i++
				}
				continue
			}
			break
		}
	}
	return words[i:]
}

func hasExplicitSearchPatternFlag(args []string) bool {
	for _, w := range args {
		if w == "--" {
			break
		}
		if strings.HasPrefix(w, "-e") || strings.HasPrefix(w, "-f") ||
			w == "--regexp" || strings.HasPrefix(w, "--regexp=") ||
			w == "--file" || strings.HasPrefix(w, "--file=") {
			return true
		}
	}
	return false
}

// rootRefusal says why the rule refuses a shell line run in cwd by the AI whose directory is aiDir, or "".
func rootRefusal(line, cwd, aiDir, home string, realpath realpathFunc) string {
	return rootRefusalDepth(line, cwd, aiDir, home, realpath, 0)
}

func rootRefusalDepth(line, cwd, aiDir, home string, realpath realpathFunc, depth int) string {
	refuse := func(what string) string { return rootRule + " (refused: " + what + ")" }
	if strings.ContainsRune(line, '\x00') || strings.ContainsRune(cwd, '\x00') ||
		strings.ContainsRune(aiDir, '\x00') || strings.ContainsRune(home, '\x00') {
		return refuse("command or path contains embedded NUL byte")
	}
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
	here := landing(cwd, "/", home, realpath)
	if forbidden(here) {
		return refuse("the command would run in " + here)
	}
	for _, rawWords := range simpleCommands(line) {
		words := unwrapCommand(rawWords)
		if len(words) == 0 {
			continue
		}
		name := path.Base(words[0])
		if name == "mdfind" {
			return refuse("mdfind searches the whole machine")
		}
		if shells[name] && depth < 8 {
			for k := 1; k+1 < len(words); k++ {
				if words[k] == "--" {
					break
				}
				if strings.HasPrefix(words[k], "-") && !strings.HasPrefix(words[k], "--") && strings.Contains(words[k], "c") {
					if why := rootRefusalDepth(words[k+1], here, aiDir, home, realpath, depth+1); why != "" {
						return why
					}
					break
				}
			}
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
		args := slices.Clone(words[1:])
		if searchTools[name] && !hasExplicitSearchPatternFlag(args) {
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
	for _, w := range argv {
		if strings.ContainsRune(w, '\x00') {
			return rootRule + " (refused: command or path contains embedded NUL byte)"
		}
	}
	unwrapped := unwrapCommand(argv)
	if len(unwrapped) > 0 && shells[path.Base(unwrapped[0])] {
		for i := 1; i+1 < len(unwrapped); i++ {
			if unwrapped[i] == "--" {
				break
			}
			if strings.HasPrefix(unwrapped[i], "-") && strings.Contains(unwrapped[i], "c") && !strings.HasPrefix(unwrapped[i], "--") {
				return rootRefusal(unwrapped[i+1], cwd, aiDir, home, realpath)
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
