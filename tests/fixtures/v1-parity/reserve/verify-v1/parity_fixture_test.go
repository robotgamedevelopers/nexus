// Runs tests/fixtures/v1-parity/reserve/cases.json against v1's own nexus-reserve helper (main 01058c7a,
// tools/reserve) through its call() entry, the one the drivers reach with mcp-call, with only the clock replaced:
// verify.sh copies tools/reserve to a scratch directory, turns operate's time.Now() into reserveNow(), and adds this
// file. It proves the fixture is v1's behaviour, byte for byte. Never part of a build.
package main

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"testing"
	"time"
)

var fakeNow int64

func reserveNow() time.Time { return time.Unix(fakeNow, 0) }

type fixture struct {
	Clock   struct{ StartUnix int64 `json:"start_unix"` } `json:"clock"`
	Callers map[string]struct{ AI, Session string }  `json:"callers"`
	Pool    string                                    `json:"pool"`
	Scenarios []struct {
		Name   string   `json:"name"`
		Grants []string `json:"grants"`
		Steps  []struct {
			As         string          `json:"as"`
			At         *int64          `json:"at"`
			Args       json.RawMessage `json:"args"`
			Expect     struct {
				IsError bool   `json:"isError"`
				Text    string `json:"text"`
			} `json:"expect"`
			HelperExit int `json:"helper_exit"`
		} `json:"steps"`
	} `json:"scenarios"`
}

var placeholder = regexp.MustCompile(`\{\{(pool|grants|t\+[0-9]+|lease:[A-Za-z0-9_]+)\}\}`)
var hex32 = regexp.MustCompile(`^[0-9a-f]{32}`)

// match compares got with want, binding each {{lease:X}} seen first.
func match(want, got string, f *fixture, grants string, leases map[string]string) error {
	pos := 0
	rest := got
	for _, m := range placeholder.FindAllStringSubmatchIndex(want, -1) {
		lit := want[pos:m[0]]
		if !strings.HasPrefix(rest, lit) {
			return fmt.Errorf("text differs at %q", rest)
		}
		rest = rest[len(lit):]
		name := want[m[2]:m[3]]
		var value string
		switch {
		case name == "pool":
			value = f.Pool
		case name == "grants":
			value = grants
		case strings.HasPrefix(name, "t+"):
			n, _ := strconv.ParseInt(name[2:], 10, 64)
			value = strconv.FormatInt(f.Clock.StartUnix+n, 10)
		default:
			key := name[len("lease:"):]
			if bound, ok := leases[key]; ok {
				value = bound
			} else {
				token := hex32.FindString(rest)
				if token == "" {
					return fmt.Errorf("no lease token for %s at %q", key, rest)
				}
				leases[key] = token
				value = token
			}
		}
		if !strings.HasPrefix(rest, value) {
			return fmt.Errorf("%s: want %q at %q", name, value, rest)
		}
		rest = rest[len(value):]
		pos = m[1]
	}
	if rest != want[pos:] {
		return fmt.Errorf("tail: want %q, got %q", want[pos:], rest)
	}
	return nil
}

func TestV1ParityFixture(t *testing.T) {
	raw, err := os.ReadFile(os.Getenv("RESERVE_FIXTURE"))
	if err != nil {
		t.Fatal(err)
	}
	var f fixture
	if err = json.Unmarshal(raw, &f); err != nil {
		t.Fatal(err)
	}
	steps := 0
	for _, sc := range f.Scenarios {
		server := t.TempDir()
		project := t.TempDir()
		grants := filepath.Join(server, "tool-grants")
		if len(sc.Grants) > 0 {
			if err = os.WriteFile(grants, []byte(strings.Join(sc.Grants, "\n")+"\n"), 0600); err != nil {
				t.Fatal(err)
			}
		}
		leases := map[string]string{}
		fakeNow = f.Clock.StartUnix
		for i, st := range sc.Steps {
			steps++
			if st.At != nil {
				fakeNow = f.Clock.StartUnix + *st.At
			}
			args := placeholder.ReplaceAllStringFunc(string(st.Args), func(p string) string {
				return leases[strings.TrimSuffix(strings.TrimPrefix(p, "{{lease:"), "}}")]
			})
			who := f.Callers[st.As]
			var out bytes.Buffer
			err := call(filepath.Join(server, "reserve", who.Session), strings.NewReader(args), &out, who.AI, project)
			exit, text := 0, out.String()
			if err != nil {
				exit, text = 1, strings.TrimSpace(err.Error())
				var none noSlot
				if errors.As(err, &none) {
					exit = 75
				}
			}
			where := fmt.Sprintf("%s step %d (%s %s)", sc.Name, i+1, st.As, st.Args)
			if (err != nil) != st.Expect.IsError || exit != st.HelperExit {
				t.Errorf("%s: isError %v exit %d, want %v exit %d: %s", where, err != nil, exit, st.Expect.IsError, st.HelperExit, text)
				continue
			}
			if e := match(st.Expect.Text, text, &f, grants, leases); e != nil {
				t.Errorf("%s: %v\n got:  %q\n want: %q", where, e, text, st.Expect.Text)
			}
		}
	}
	t.Logf("%d scenarios, %d steps checked against v1", len(f.Scenarios), steps)
}
