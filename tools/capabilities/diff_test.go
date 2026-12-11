//go:build diff

package capabilities

import (
	"bufio"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"math/rand"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

type diffClient struct {
	cmd    *exec.Cmd
	stdin  *bufio.Writer
	stdout *bufio.Scanner
}

func startDiffClient(t *testing.T) *diffClient {
	t.Helper()
	bin := os.Getenv("CAP_DIFF_BIN")
	if bin == "" {
		t.Fatal("CAP_DIFF_BIN must point to compiled cap_diff_tool")
	}
	cmd := exec.Command(bin)
	inPipe, err := cmd.StdinPipe()
	if err != nil {
		t.Fatalf("stdin pipe: %v", err)
	}
	outPipe, err := cmd.StdoutPipe()
	if err != nil {
		t.Fatalf("stdout pipe: %v", err)
	}
	cmd.Stderr = os.Stderr
	if err := cmd.Start(); err != nil {
		t.Fatalf("start %s: %v", bin, err)
	}
	sc := bufio.NewScanner(outPipe)
	sc.Buffer(make([]byte, 64*1024), 4*1024*1024)
	dc := &diffClient{
		cmd:    cmd,
		stdin:  bufio.NewWriter(inPipe),
		stdout: sc,
	}
	t.Cleanup(func() {
		_ = inPipe.Close()
		if err := cmd.Wait(); err != nil {
			t.Errorf("cap_diff_tool exit: %v", err)
		}
	})
	return dc
}

func hexArg(b []byte) string {
	if len(b) == 0 {
		return "-"
	}
	return hex.EncodeToString(b)
}

func hexDec(t *testing.T, s string) []byte {
	t.Helper()
	if s == "-" {
		return nil
	}
	b, err := hex.DecodeString(s)
	if err != nil {
		t.Fatalf("invalid hex %q: %v", s, err)
	}
	return b
}

func (dc *diffClient) call(t *testing.T, line string) string {
	t.Helper()
	if _, err := dc.stdin.WriteString(line + "\n"); err != nil {
		t.Fatalf("write line: %v", err)
	}
	if err := dc.stdin.Flush(); err != nil {
		t.Fatalf("flush: %v", err)
	}
	if !dc.stdout.Scan() {
		t.Fatalf("eof reading response for %q: %v", line, dc.stdout.Err())
	}
	return dc.stdout.Text()
}

func TestGoCppDifferential(t *testing.T) {
	dc := startDiffClient(t)
	tmp := t.TempDir()
	casesRun := 0

	// ---- 1. Registry JSON (case-insensitive keys, null fields, depth up to 10000, lone surrogates) ----
	regCases := []string{
		`{}`,
		`null`,
		`{"dsn":"postgres://exact@h/db","passwordSecret":"EXACT_SEC"}`,
		`{"DSN":"postgres://upper@h/db","PASSWORDSECRET":"UPPER_SEC"}`,
		`{"dSn":"postgres://mixed@h/db","pAsSwOrDsEcReT":"MIXED_SEC"}`,
		`{"d\u017fn":"postgres://longs@h/db"}`,
		`{"DSN":"postgres://first@h/db","dsn":"postgres://second@h/db"}`,
		`{"dsn":"postgres://first@h/db","DSN":"postgres://second@h/db"}`,
		`{"dsn":null,"passwordSecret":null}`,
		`{"dsn":"postgres://keep@h/db","dsn":null}`,
		`{"dsn":null,"dsn":"postgres://after@h/db"}`,
		`{"dsn":"postgres://surr@h/db?\uD800\u0041=\uD800\uD800\uDC00","passwordSecret":"SEC_1"}`,
		`{"dsn":"postgres://ok@h/db","extra":` + strings.Repeat("[", 9999) + "1" + strings.Repeat("]", 9999) + `}`,
		`{"dsn":"postgres://ok@h/db","extra":` + strings.Repeat("[", 10000) + "1" + strings.Repeat("]", 10000) + `}`,
		`{"dsn":123}`,
		`{"passwordSecret":true}`,
		`{"dsn":""}`,
		`{"passwordSecret":"BAD-NAME"}`,
		`[]`,
		`123`,
		`"hello"`,
		`{"dsn":"postgres://a/b"`,
	}
	for i, raw := range regCases {
		dir := filepath.Join(tmp, fmt.Sprintf("reg-%d", i))
		if err := os.MkdirAll(dir, 0700); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(filepath.Join(dir, "nova-registry.json"), []byte(raw), 0600); err != nil {
			t.Fatal(err)
		}
		goReg, goErr := ReadRegistry(dir)
		resp := dc.call(t, "REGISTRY "+hexArg([]byte(dir)))
		parts := strings.SplitN(resp, " ", 3)
		cppOK := parts[0] == "1"
		if (goErr == nil) != cppOK {
			t.Fatalf("REGISTRY divergence case %d (%s): goErr=%v cppResp=%q", i, raw, goErr, resp)
		}
		if cppOK {
			cppDSN := string(hexDec(t, parts[1]))
			cppSec := string(hexDec(t, parts[2]))
			if goReg.DSN != cppDSN || goReg.PasswordSecret != cppSec {
				t.Fatalf("REGISTRY value divergence case %d (%s): go=%+v cpp=(%q, %q)", i, raw, goReg, cppDSN, cppSec)
			}
		}
		casesRun++
	}

	// ---- 2. JSON depth boundary & string decoding (lone surrogates, raw invalid UTF-8) ----
	for _, d := range []int{1, 127, 128, 129, 9999, 10000, 10001} {
		raw := strings.Repeat("[", d) + "1" + strings.Repeat("]", d)
		var v any
		goOK := json.Unmarshal([]byte(raw), &v) == nil
		cppResp := dc.call(t, "JSONVALID "+hexArg([]byte(raw)))
		if (cppResp == "1") != goOK {
			t.Fatalf("JSONVALID depth=%d divergence: go=%v cpp=%q", d, goOK, cppResp)
		}
		casesRun++
	}
	jsonStrCases := []string{
		`"\uD800"`,
		`"\uD800\u0041"`,
		`"\uD800a"`,
		`"\uD800\uD800\uDC00"`,
		`"\uDC00\u0041"`,
		`"\uD83D\uDE00"`,
		`"\uD800\uZZZZ"`,
		"\"\xff\"",
		"\"ok\xc3\xa9\xf0\x9f\x98\x80\"",
		"\"bad\x80\xfe\xffend\"",
	}
	for _, raw := range jsonStrCases {
		var goOut string
		goOK := json.Unmarshal([]byte(raw), &goOut) == nil
		resp := dc.call(t, "JSONSTR "+hexArg([]byte(raw)))
		parts := strings.SplitN(resp, " ", 2)
		cppOK := parts[0] == "1"
		if goOK != cppOK {
			t.Fatalf("JSONSTR status divergence (%q): go=%v cpp=%q", raw, goOK, resp)
		}
		if goOK {
			cppOut := string(hexDec(t, parts[1]))
			if goOut != cppOut {
				t.Fatalf("JSONSTR value divergence (%q): go=%x cpp=%x", raw, goOut, cppOut)
			}
		}
		casesRun++
	}

	// ---- 3. Granted (NBSP / Unicode whitespace rows + malformed rows) ----
	grantFiles := []string{
		"emma bus.send\n",
		"# comment\n\u00a0\nemma bus.send\n",
		"\u0085emma\u00a0bus.send\u2003\n",
		"\u1680\u2000\u200a\u2028\u2029\u202f\u205f\u3000\nemma fleet.run\n",
		"emma bus.send\n\u200b\n",
		"emma bus.send\n\xff\n",
		"emma bus.send\nbad row extra\n",
		"emma bus.send\n-bad cap\n",
	}
	for i, content := range grantFiles {
		dir := filepath.Join(tmp, fmt.Sprintf("grants-%d", i))
		if err := os.MkdirAll(dir, 0700); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(filepath.Join(dir, "tool-grants"), []byte(content), 0600); err != nil {
			t.Fatal(err)
		}
		for _, pair := range [][2]string{{"emma", "bus.send"}, {"emma", "fleet.run"}, {"rowan", "bus.send"}, {"-bad", "cap"}} {
			goOK := Granted(dir, pair[0], pair[1])
			cppResp := dc.call(t, "GRANTED "+hexArg([]byte(dir))+" "+hexArg([]byte(pair[0]))+" "+hexArg([]byte(pair[1])))
			if (cppResp == "1") != goOK {
				t.Fatalf("GRANTED divergence file=%d pair=%v content=%q: go=%v cpp=%q", i, pair, content, goOK, cppResp)
			}
			casesRun++
		}
	}

	// ---- 4. Refusal text & WayOut (filepath.Join cleaning, %q UTF-8/non-print/invalid-byte escaping) ----
	refusalDirs := []string{"", ".", "./dir", "/a//b/", "///", "a/../b", "/tmp/x/../y/", "/\u00a0/d"}
	refusalPrincipals := []string{"", "emma", "rowan\n", "a\tb", "p\x7f", "u\u0080", "u\u00a0", "u\u200b", "u\u2028", "u\U0001f600", "bad\xff"}
	refusalCaps := []string{"bus.send", "sandbox.run", "cap\"q\\s", "cap\x01\xff"}
	for _, d := range refusalDirs {
		for _, p := range refusalPrincipals {
			for _, c := range refusalCaps {
				goMsg := Refusal(d, p, c).Error()
				cppHex := dc.call(t, "REFUSAL "+hexArg([]byte(d))+" "+hexArg([]byte(p))+" "+hexArg([]byte(c)))
				cppMsg := string(hexDec(t, cppHex))
				if goMsg != cppMsg {
					t.Fatalf("REFUSAL divergence d=%q p=%q c=%q:\n  go : %s\n  cpp: %s", d, p, c, goMsg, cppMsg)
				}
				casesRun++
			}
		}
	}

	// ---- 5. NexusHints & HintCall (multi-byte UTF-8, Unicode whitespace, invalid UTF-8, U+2028/U+2029) ----
	hintInputs := []string{
		"next: nova-sprint next --as emma\n",
		"next: nova-sprint show <card>\n",
		"next: nova-fleet a\u00a0b\u2003c\n",
		"next: nova-sprint café\u2003naïve\n",
		"next: nova-sprint 日本語テスト 🚀\n",
		"next: nova-sprint bad\xffbyte\n",
		"next: nova-sprint sep\u2028line\n",
		"next: nova-sprint sep\u2029para\n",
		"next: nova-sprint c1\xc2\x80ctrl\n",
		"next: nova-sandbox probe\nnext: nova-sandbox run --read /x\n",
		"run: nova-config machine list --actor rowan\n",
		"next: nova-sprint status\r\n",
		"next: nova-sprint status | grep foo\n",
		"préfixe next: nova-fleet rented\n",
		"préfixe; next: nova-fleet rented\n",
		"next: nova-unknown foo; next: nova-fleet rented\n",
	}
	for _, in := range hintInputs {
		goOut := string(NexusHints([]byte(in)))
		cppOut := string(hexDec(t, dc.call(t, "HINTS "+hexArg([]byte(in)))))
		if goOut != cppOut {
			t.Fatalf("HINTS divergence in=%q:\n  go : %q\n  cpp: %q", in, goOut, cppOut)
		}
		casesRun++
	}

	// ---- 6. Seeded pseudo-random corpus (~1,200 additional differential cases across all 5 areas) ----
	rng := rand.New(rand.NewSource(20261211))
	tokens := []string{"a", "b", "café", "🚀", "\u00a0", "\u2003", "\u0085", "\u2028", "\u2029", "\xff", "\xfe", "<card>", "--as", "emma", "|", "\"", "\t", "\n"}
	for iter := 0; iter < 300; iter++ {
		// Random hint line
		fam := []string{"sprint", "sandbox", "fleet", "config", "unknown"}[rng.Intn(5)]
		prefix := []string{"", " ", "(", ";", ",", "x", "é"}[rng.Intn(7)]
		label := []string{"next: ", "run: ", "see: "}[rng.Intn(3)]
		var rest []string
		for k := 0; k < 1+rng.Intn(4); k++ {
			rest = append(rest, tokens[rng.Intn(len(tokens))])
		}
		line := prefix + label + "nova-" + fam + " " + strings.Join(rest, []string{" ", "\u00a0", "\u2003"}[rng.Intn(3)])
		goH := string(NexusHints([]byte(line)))
		cppH := string(hexDec(t, dc.call(t, "HINTS "+hexArg([]byte(line)))))
		if goH != cppH {
			t.Fatalf("rand HINTS iter=%d line=%q: go=%q cpp=%q", iter, line, goH, cppH)
		}
		casesRun++

		// Random JSON string
		var jsb strings.Builder
		jsb.WriteByte('"')
		for k := 0; k < 1+rng.Intn(4); k++ {
			switch rng.Intn(6) {
			case 0:
				jsb.WriteString(`\uD800`)
			case 1:
				jsb.WriteString(`\uDC00`)
			case 2:
				jsb.WriteString(`\u0041`)
			case 3:
				jsb.WriteString(`\uD83D\uDE00`)
			case 4:
				jsb.WriteByte(0x80 + byte(rng.Intn(128)))
			case 5:
				jsb.WriteString("ok")
			}
		}
		jsb.WriteByte('"')
		rawJS := jsb.String()
		var goJS string
		goJSOK := json.Unmarshal([]byte(rawJS), &goJS) == nil
		cppJSResp := dc.call(t, "JSONSTR "+hexArg([]byte(rawJS)))
		cppJSParts := strings.SplitN(cppJSResp, " ", 2)
		if goJSOK != (cppJSParts[0] == "1") {
			t.Fatalf("rand JSONSTR iter=%d raw=%q: goOK=%v cpp=%q", iter, rawJS, goJSOK, cppJSResp)
		}
		if goJSOK && goJS != string(hexDec(t, cppJSParts[1])) {
			t.Fatalf("rand JSONSTR val iter=%d raw=%q: go=%x cpp=%x", iter, rawJS, goJS, hexDec(t, cppJSParts[1]))
		}
		casesRun++

		// Random refusal
		rd := refusalDirs[rng.Intn(len(refusalDirs))]
		rp := tokens[rng.Intn(len(tokens))] + tokens[rng.Intn(len(tokens))]
		rc := tokens[rng.Intn(len(tokens))]
		goR := Refusal(rd, rp, rc).Error()
		cppR := string(hexDec(t, dc.call(t, "REFUSAL "+hexArg([]byte(rd))+" "+hexArg([]byte(rp))+" "+hexArg([]byte(rc)))))
		if goR != cppR {
			t.Fatalf("rand REFUSAL iter=%d: go=%q cpp=%q", iter, goR, cppR)
		}
		casesRun++

		// Random tool-grants row
		dir := filepath.Join(tmp, fmt.Sprintf("rgrant-%d", iter))
		if err := os.MkdirAll(dir, 0700); err != nil {
			t.Fatal(err)
		}
		ws := []string{" ", "\t", "\u00a0", "\u2003", "\u0085"}[rng.Intn(5)]
		row := ws + "emma" + ws + "bus.send" + ws + "\n" + tokens[rng.Intn(len(tokens))] + "\n"
		if err := os.WriteFile(filepath.Join(dir, "tool-grants"), []byte(row), 0600); err != nil {
			t.Fatal(err)
		}
		if Granted(dir, "emma", "bus.send") != (dc.call(t, "GRANTED "+hexArg([]byte(dir))+" "+hexArg([]byte("emma"))+" "+hexArg([]byte("bus.send"))) == "1") {
			t.Fatalf("rand GRANTED iter=%d row=%q diverged", iter, row)
		}
		casesRun++
	}

	t.Logf("Go-vs-C++ differential checks: %d cases, 0 divergences", casesRun)
}
