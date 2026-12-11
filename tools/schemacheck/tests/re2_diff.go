// Differential check of tools/schemacheck's C++ RE2 syntax checker against Go's regexp.Compile.
package main

import (
	"bufio"
	"bytes"
	"encoding/hex"
	"fmt"
	"math/rand"
	"os"
	"os/exec"
	"regexp"
	"strings"
)

func curatedPatterns() []string {
	return []string{
		"", "a", "^abc$", `^\d+-\d+$`, `^[A-Za-z0-9._-]{1,64}$`,
		// OOB / UTF-8 escapes & literals
		"é", `\é`, `a\éb`, `[\é]`, `[\é-z]`, `\xé`, `\x4é`, `(?é)`, "\xff", `\xff`, "a\xc3", "a\xe2\x82",
		// Escapes refused in Go but risky
		`[\b]`, `[\A]`, `[\B]`, `[\z]`, `\b`, `\A`, `\B`, `\z`,
		`[\1]`, `[\2]`, `[\7]`, `\1`, `\2`, `\7`, `\8`, `\9`, `\18`, `\C`, `[\C]`, `\Q`, `[\Q]`,
		`\Q\E`, `\Q\E*`, `\Q\E+`, `\Q\E?`, `\Q\E{2}`, `a\Q\E*`, `\Qa\E*`, `\Qab\E*`, `\Q[a\E`, `a*\Q\E*`,
		// Escapes & octal/hex accepted in Go
		`\0`, `[\0]`, `\01`, `\012`, `\12`, `[\12]`, `\377`, `\400`, `\777`,
		`\x41`, `\x{41}`, `\x{0000041}`, `\x{0000000041}`, `\x{10ffff}`, `\x{110000}`, `\x{d800}`, `\x{}`, `\x4`, `\x4g`,
		`\\`, `\_`, `\.`, `\-`, `\a`, `\f`, `\n`, `\r`, `\t`, `\v`, `a\`, `[a\`,
		// Character classes & ranges
		`[\w-.]`, `[\d-z]`, `[[:alpha:]-z]`, `[\p{L}-z]`, `[\w--]`, `[a--]`, `[a--z]`,
		`[a-\w]`, `[a-\d]`, `[a-\s]`, `[a-\p{L}]`, `[a-[:alpha:]]`, `[A-[:alpha:]]`,
		`[-a]`, `[a-]`, `[]a]`, `[^]a]`, `[-]`, `[--]`, `[a-b-c]`, `[a-b-a]`, `[z-a]`,
		`[[:alpha:]]`, `[[:^alpha:]]`, `[[::]]`, `[[:foo:]]`, `[[:alnum]`, `[[:alnum]a:]`, `[[:alpha:]`,
		// Unicode properties
		`\p{Thai}`, `\p{^Greek}`, `\P{^Greek}`, `\p{Greek}`, `\P{Greek}`,
		`\p{Lowercase_Letter}`, `\p{lowercase-letter}`, `\p{ASCII}`, `\p{ascii}`,
		`\p{Assigned}`, `\p{^Assigned}`, `\p{Any}`, `\p{LC}`, `\p{lc}`,
		`\pL`, `\pl`, `\pN`, `\pn`, `\px`, `\p{^}`, `\p{}`, `\p`, `\P`,
		`\p{Old_Hungarian}`, `\p{Canadian_Aboriginal}`, `\p{SignWriting}`, `\p{Han}`, `\p{Cyrillic}`,
		// Groups, flags, named captures
		`x(?i)*`, `a*(?i)*`, `(?i)*`, `((?i))*`, `x((?i))*`, `(?i:)*`, `(?:)*`, `()*`, `(|)*`,
		`(?)`, `(?-)`, `(?i-)`, `(?-i)`, `(?i-i)`, `(?i-m:a)`, `(?imsU-imsU)`, `(?-:a)`, `(?i-:a)`,
		`(?P<1a>x)`, `(?<1a>x)`, `(?P<verb>[a-z]+)`, `(?<verb>[a-z]+)`, `(?P<>x)`, `(?<>x)`, `(?P<a-b>x)`,
		`(?<=a)b`, `(?<!a)b`, `(?>a+)b`, `(?=a)`, `(?!a)`, `(?<`, `(?P<`, `(?<x`, `(?P<x`,
		// Quantifiers & repeat budgets
		`a{01}`, `a{01}{2}`, `a{0}`, `a{0,0}`, `a{0,1}`, `a{0}{2}`, `a{01,2}`, `a{1,02}`,
		`a{1,}`, `a{,2}`, `a{}`, `{2}`, `{1,2}`, `a|{2}`, `{`, `{foo}`,
		`a{1000}`, `a{1001}`, `a{1,999999}`, `a{0,999999}`, `a{999999}`, `a{2,1}`,
		`((a{600}){0}){2}`, `((a{600}){0,0}){2}`, `((a{0}){600}){2}`, `((a{600}){1}){2}`, `((a{600}){0,1}){2}`,
		`a{600}(?i){2}`, `a{600}\Q\E{2}`, `a{2}(?i){2}`, `a{600}(?i)*`,
		`a**`, `a+*`, `a?*`, `a??`, `a*?`, `a+?`, `a{1,2}?`, `a{1,2}+`, `a++b`, `a*+`, `a{0}+`,
		`a|`, `|a`, `||`, `(a`, `a)`, `((a)`, `a))`,
	}
}

func randomPatterns(seed int64, count int) []string {
	rng := rand.New(rand.NewSource(seed))
	tokens := []string{
		"a", "z", "0", "9", ".", "^", "$", "|", "(", ")", "[", "]", "{", "}", "-", ":",
		"*", "+", "?", "*?", "+?", "??", "*+", "{0}", "{1}", "{01}", "{2}", "{0,1}", "{1,0}", "{600}", "{1001}", "{1,999999}",
		`\`, `\\`, `\a`, `\b`, `\B`, `\A`, `\z`, `\d`, `\D`, `\s`, `\S`, `\w`, `\W`, `\C`, `\Q`, `\E`,
		`\0`, `\1`, `\7`, `\8`, `\12`, `\012`, `\x41`, `\x{41}`, `\x{0000041}`, `\x{110000}`,
		`\pL`, `\pl`, `\p{Thai}`, `\p{^Greek}`, `\P{^Greek}`, `\p{Old_Hungarian}`, `\p{ASCII}`, `\p{^}`,
		`é`, `\é`, `あ`, `(?i)`, `(?)`, `(?-)`, `(?i-)`, `(?:`, `(?i:`, `(?P<1a>`, `(?<1a>`, `(?P<>`, `(?=`, `(?!`, `(?<=`,
		`[:alpha:]`, `[:digit:]`, `[:foo:]`, `[::]`,
	}
	out := make([]string, 0, count)
	var b strings.Builder
	for i := 0; i < count; i++ {
		b.Reset()
		n := 1 + rng.Intn(8)
		for j := 0; j < n; j++ {
			b.WriteString(tokens[rng.Intn(len(tokens))])
		}
		out = append(out, b.String())
	}
	return out
}

func main() {
	if len(os.Args) != 2 {
		fmt.Fprintln(os.Stderr, "usage: re2_diff PROBE_BIN")
		os.Exit(2)
	}
	probeBin := os.Args[1]

	patterns := curatedPatterns()
	patterns = append(patterns, randomPatterns(0x20261211, 10000)...)

	var input bytes.Buffer
	for _, p := range patterns {
		input.WriteString(hex.EncodeToString([]byte(p)))
		input.WriteByte('\n')
	}

	cmd := exec.Command(probeBin)
	cmd.Stdin = &input
	var stdout, stderr bytes.Buffer
	cmd.Stdout = &stdout
	cmd.Stderr = &stderr
	if err := cmd.Run(); err != nil {
		fmt.Fprintf(os.Stderr, "probe failed: %v\n%s\n", err, stderr.String())
		os.Exit(2)
	}

	var cppResults []bool
	sc := bufio.NewScanner(&stdout)
	for sc.Scan() {
		line := strings.TrimSpace(sc.Text())
		switch line {
		case "1":
			cppResults = append(cppResults, true)
		case "0":
			cppResults = append(cppResults, false)
		default:
			fmt.Fprintf(os.Stderr, "unexpected probe output: %q\n", line)
			os.Exit(2)
		}
	}
	if err := sc.Err(); err != nil {
		fmt.Fprintf(os.Stderr, "reading probe output: %v\n", err)
		os.Exit(2)
	}
	if len(cppResults) != len(patterns) {
		fmt.Fprintf(os.Stderr, "probe returned %d results for %d patterns\n", len(cppResults), len(patterns))
		os.Exit(2)
	}

	mismatches := 0
	for i, pat := range patterns {
		_, err := regexp.Compile(pat)
		goOK := (err == nil)
		cppOK := cppResults[i]
		if goOK != cppOK {
			if mismatches < 20 {
				fmt.Fprintf(os.Stderr, "MISMATCH #%d %q (hex=%s): go=%v (err=%v) cpp=%v\n",
					i, pat, hex.EncodeToString([]byte(pat)), goOK, err, cppOK)
			}
			mismatches++
		}
	}
	if mismatches > 0 {
		fmt.Fprintf(os.Stderr, "schemacheck_re2_diff: %d mismatches across %d patterns\n", mismatches, len(patterns))
		os.Exit(1)
	}
	fmt.Printf("schemacheck_re2_diff: ok (%d patterns matched Go regexp.Compile)\n", len(patterns))
}
