// This file is the bounded reader for a restricted-Lisp data file such as
// docs/roadmap.sexp.
//
// A file is data the reader returns, never a program it evaluates. The grammar is
// one s-expression made only of lists, keywords, strings, integers and bare
// symbols, with every evaluation form refused at the boundary and three bounds
// enforced as the reader runs: bytes, nesting depth and node count. There is no
// eval, and a dispatch macro is a refusal with the byte offset that owes it, not a
// form the reader will run.
//
// Every refusal is a *Refusal, so the command that opens a file can print one line
// and stop, never a partial parse.

package roadmap

import (
	"fmt"
	"math"
	"strings"
)

// Limits is the three bounds every read is held to. A zero value is not usable;
// set all three.
type Limits struct {
	MaxBytes int
	MaxDepth int
	MaxNodes int
}

// Refusal is a file this reader would not read. The input is refused whole,
// never truncated.
type Refusal struct {
	File   string
	Reason string
}

func (r *Refusal) Error() string {
	if r.File == "" {
		return "sexp: " + r.Reason
	}
	return "sexp file=" + r.File + ": " + r.Reason
}

func refuse(file, reason string) *Refusal { return &Refusal{File: file, Reason: reason} }

// Kind is the type of one restricted form.
type Kind int

const (
	// List is a parenthesized form, possibly empty.
	List Kind = iota
	// Keyword is a `:name` token, stored without the leading colon.
	Keyword
	// String is a double-quoted string, stored decoded.
	String
	// Integer is a decimal integer.
	Integer
	// Symbol is a bare token such as t or nil, stored verbatim. It is data:
	// nothing here is ever evaluated.
	Symbol
)

// Form is one restricted s-expression. Offset is the form's first byte and End
// the byte just past its last, so a refusal can name where in the file it
// happened.
type Form struct {
	Kind   Kind
	Offset int
	End    int
	List   []Form
	Value  string // keyword name (no colon), decoded string, or symbol text
	Int    int64
}

// reader walks the bytes of one file under the three bounds.
type reader struct {
	file   string
	data   []byte
	pos    int
	depth  int
	nodes  int
	limits Limits
}

// Read reads exactly one restricted form from data, holding it to limits and
// refusing anything else. The file name is carried into every refusal.
func Read(file string, data []byte, limits Limits) (Form, error) {
	if limits.MaxBytes <= 0 || limits.MaxDepth <= 0 || limits.MaxNodes <= 0 {
		return Form{}, refuse(file, "the reader's three bounds must all be positive; refusing to guess")
	}
	// Bytes first: a file past the byte bound is refused before a byte of it is
	// parsed, never truncated to fit.
	if len(data) > limits.MaxBytes {
		return Form{}, refuse(file, fmt.Sprintf(
			"past max-bytes=%d (file is %d bytes); refused whole, never truncated",
			limits.MaxBytes, len(data)))
	}
	// The lexical pass refuses every evaluation form at its byte offset before
	// the parser can intern one. String and comment text is opaque.
	if err := scanSyntax(file, data); err != nil {
		return Form{}, err
	}
	r := &reader{file: file, data: data, limits: limits}
	form, err := r.form()
	if err != nil {
		return Form{}, err
	}
	r.skipWhitespace()
	if r.pos < len(r.data) {
		return Form{}, refuse(file, fmt.Sprintf(
			"trailing bytes after one form, at byte=%d", r.pos))
	}
	return form, nil
}

// scanSyntax lexes the raw text and refuses the tokens the restricted grammar
// does not admit, each at its own byte. A `#.` dispatch macro is the first of
// them; the rest are the reader macros that would evaluate or escape. Comment
// and string bytes are opaque, so a `#.` inside either is text.
func scanSyntax(file string, data []byte) error {
	inString := false
	escaped := false
	for i := 0; i < len(data); i++ {
		c := data[i]
		switch {
		case inString && escaped:
			escaped = false
		case inString && c == '\\':
			escaped = true
		case c == '"':
			inString = !inString
		case inString:
			// opaque
		case c == ';':
			for i < len(data) && data[i] != '\n' && data[i] != '\r' {
				i++
			}
		case c == '#':
			return refuse(file, fmt.Sprintf(
				"dispatch macro at byte=%d; the file is data, never a program, so remove it", i))
		case c == '|':
			return refuse(file, fmt.Sprintf("multiple escape at byte=%d", i))
		case c == '\'':
			return refuse(file, fmt.Sprintf("quote at byte=%d", i))
		case c == '`':
			return refuse(file, fmt.Sprintf("backquote at byte=%d", i))
		case c == ',':
			return refuse(file, fmt.Sprintf("unquote at byte=%d", i))
		case c == '\\':
			return refuse(file, fmt.Sprintf("single escape at byte=%d", i))
		}
	}
	return nil
}

// skipWhitespace consumes whitespace and line comments. A comment runs to the
// end of its line and is text, never syntax.
func (r *reader) skipWhitespace() {
	for r.pos < len(r.data) {
		switch r.data[r.pos] {
		case ' ', '\t', '\r', '\n', '\f':
			r.pos++
		case ';':
			for r.pos < len(r.data) && r.data[r.pos] != '\n' && r.data[r.pos] != '\r' {
				r.pos++
			}
		default:
			return
		}
	}
}

// node counts one atom against max-nodes and refuses at the atom's byte when
// the bound is past.
func (r *reader) node(off int) error {
	r.nodes++
	if r.nodes > r.limits.MaxNodes {
		return refuse(r.file, fmt.Sprintf(
			"past max-nodes=%d at byte=%d; refused whole, never truncated",
			r.limits.MaxNodes, off))
	}
	return nil
}

func (r *reader) form() (Form, error) {
	r.skipWhitespace()
	if r.pos >= len(r.data) {
		return Form{}, refuse(r.file, fmt.Sprintf(
			"unbalanced form; input ended at byte=%d", r.pos))
	}
	switch c := r.data[r.pos]; {
	case c == '(':
		return r.list()
	case c == '"':
		return r.str()
	case c == ':':
		return r.keyword()
	case c == '+' || c == '-' || (c >= '0' && c <= '9'):
		return r.integer()
	default:
		return r.symbol()
	}
}

// symbol reads a bare token such as t or nil. It is restricted data, never a
// function: the reader has no environment and no eval.
func (r *reader) symbol() (Form, error) {
	start := r.pos
	for r.pos < len(r.data) && !isBoundary(r.data[r.pos]) {
		r.pos++
	}
	if r.pos == start {
		return Form{}, refuse(r.file, fmt.Sprintf("forbidden token at byte=%d", start))
	}
	if err := r.node(start); err != nil {
		return Form{}, err
	}
	return Form{Kind: Symbol, Offset: start, End: r.pos, Value: string(r.data[start:r.pos])}, nil
}

func (r *reader) list() (Form, error) {
	start := r.pos
	r.pos++
	r.depth++
	if r.depth > r.limits.MaxDepth {
		return Form{}, refuse(r.file, fmt.Sprintf(
			"past max-depth=%d at byte=%d; refused whole, never truncated",
			r.limits.MaxDepth, start))
	}
	defer func() { r.depth-- }()
	out := Form{Kind: List, Offset: start}
	for {
		r.skipWhitespace()
		if r.pos >= len(r.data) {
			return Form{}, refuse(r.file, fmt.Sprintf(
				"unbalanced form; input ended at byte=%d", r.pos))
		}
		if r.data[r.pos] == ')' {
			r.pos++
			out.End = r.pos
			return out, nil
		}
		item, err := r.form()
		if err != nil {
			return Form{}, err
		}
		out.List = append(out.List, item)
	}
}

func (r *reader) str() (Form, error) {
	start := r.pos
	r.pos++
	var b strings.Builder
	for r.pos < len(r.data) {
		c := r.data[r.pos]
		switch c {
		case '"':
			r.pos++
			if err := r.node(start); err != nil {
				return Form{}, err
			}
			return Form{Kind: String, Offset: start, End: r.pos, Value: b.String()}, nil
		case '\\':
			r.pos++
			if r.pos >= len(r.data) {
				return Form{}, refuse(r.file, fmt.Sprintf(
					"unterminated string at byte=%d", start))
			}
			b.WriteByte(r.data[r.pos])
			r.pos++
		default:
			b.WriteByte(c)
			r.pos++
		}
	}
	return Form{}, refuse(r.file, fmt.Sprintf("unterminated string at byte=%d", start))
}

func (r *reader) keyword() (Form, error) {
	start := r.pos
	r.pos++ // ':'
	begin := r.pos
	for r.pos < len(r.data) && !isBoundary(r.data[r.pos]) {
		r.pos++
	}
	name := string(r.data[begin:r.pos])
	if name == "" || strings.Contains(name, ":") {
		return Form{}, refuse(r.file, fmt.Sprintf("forbidden token at byte=%d", start))
	}
	if err := r.node(start); err != nil {
		return Form{}, err
	}
	return Form{Kind: Keyword, Offset: start, End: r.pos, Value: name}, nil
}

func (r *reader) integer() (Form, error) {
	start := r.pos
	if r.data[r.pos] == '+' || r.data[r.pos] == '-' {
		r.pos++
	}
	begin := r.pos
	for r.pos < len(r.data) && r.data[r.pos] >= '0' && r.data[r.pos] <= '9' {
		r.pos++
	}
	if r.pos == begin || (r.pos < len(r.data) && !isBoundary(r.data[r.pos])) {
		return Form{}, refuse(r.file, fmt.Sprintf("forbidden token at byte=%d", start))
	}
	var n int64
	if r.data[start] == '-' {
		for _, c := range r.data[begin:r.pos] {
			d := int64(c - '0')
			if n < (math.MinInt64+d)/10 {
				return Form{}, refuse(r.file, fmt.Sprintf("forbidden token at byte=%d", start))
			}
			n = n*10 - d
		}
	} else {
		for _, c := range r.data[begin:r.pos] {
			d := int64(c - '0')
			if n > (math.MaxInt64-d)/10 {
				return Form{}, refuse(r.file, fmt.Sprintf("forbidden token at byte=%d", start))
			}
			n = n*10 + d
		}
	}
	if err := r.node(start); err != nil {
		return Form{}, err
	}
	return Form{Kind: Integer, Offset: start, End: r.pos, Int: n}, nil
}

func isBoundary(c byte) bool {
	switch c {
	case ' ', '\t', '\r', '\n', '\f', '(', ')', ';', '"', '#', '|', '\'', '`', ',', '\\':
		return true
	}
	return false
}
