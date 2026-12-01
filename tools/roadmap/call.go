package roadmap

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"sort"
	"strings"
)

// The driver supplies document contents. MCP arguments never become file paths or CLI flags.
type request struct {
	Topic    string
	Action   string
	Data     string
	Page     *string
	Source   string
	Evidence map[string]string
}

func (r request) result() (string, error) {
	if r.Action == "help" || r.Action == "version" {
		args := []string{r.Action}
		if r.Topic != "" {
			if r.Action != "help" {
				return "", errors.New("topic is only valid with help")
			}
			args = append(args, r.Topic)
		}
		var output, diagnostic strings.Builder
		if run("", args, &output, &diagnostic) != exitOK {
			return "", errors.New(strings.TrimSpace(diagnostic.String()))
		}
		return output.String(), nil
	}
	if r.Action == "example" {
		return exampleData, nil
	}
	if r.Action != "render" && r.Action != "check" {
		return "", errors.New("unknown roadmap action")
	}
	if r.Source == "" {
		r.Source = "docs/roadmap.sexp"
	}
	rm, err := Decode(r.Source, []byte(r.Data))
	if err != nil {
		return "", err
	}
	names := make([]string, 0, len(r.Evidence))
	for name := range r.Evidence {
		names = append(names, name)
	}
	sort.Strings(names)
	for _, name := range names {
		if _, err := rm.ApplyEvidence(name, []byte(r.Evidence[name])); err != nil {
			return "", err
		}
	}
	if r.Page == nil {
		if r.Action == "check" {
			return "", errors.New("DRIFT: the roadmap page is missing")
		}
		return rm.Starter(r.Source)
	}
	page, err := rm.Splice(*r.Page, r.Source)
	if err != nil || r.Action == "render" {
		return page, err
	}
	if page != *r.Page {
		return "", fmt.Errorf("DRIFT: %s", strings.Join(rm.Changed(*r.Page, page), ", "))
	}
	return "Up to date", nil
}

func mcpCall(input io.Reader, out, diagnostic io.Writer) int {
	const limit = 1024 * 1024
	data, err := io.ReadAll(io.LimitReader(input, limit+1))
	if err != nil || len(data) > limit {
		fmt.Fprintln(diagnostic, "Roadmap request exceeds 1 MiB or could not be read")
		return exitRefused
	}
	var r request
	if err := json.Unmarshal(data, &r); err != nil {
		fmt.Fprintln(diagnostic, "Invalid roadmap request")
		return exitRefused
	}
	result, err := r.result()
	if err != nil {
		fmt.Fprintln(diagnostic, err)
		return exitRefused
	}
	if len(result) > 4*limit {
		fmt.Fprintln(diagnostic, "Rendered roadmap exceeds 4 MiB")
		return exitRefused
	}
	if _, err := io.WriteString(out, result); err != nil {
		return exitRefused
	}
	return exitOK
}
