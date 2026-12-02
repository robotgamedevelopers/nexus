package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"regexp"
	"sort"
	"strings"

	google "github.com/google/jsonschema-go/jsonschema"
	santhosh "github.com/santhosh-tekuri/jsonschema/v6"
)

// The keywords every harness that is shown a schema accepts. What each harness's own validator takes is known only in
// part: Antigravity checks every schema against the JSON Schema 2020-12 metaschema and compiles each pattern with Go's
// regexp (the error of 2026-12-01); Codex, Grok and Muse are shown the rpc driver's schemas and take them as listed;
// Claude is shown the Claude driver's, which the Agent SDK makes from zod. None of the five documents the keywords it
// takes, so the subset is the keywords the drivers listed while all five ran (the dumps of 2026-12-01), and nothing
// more: a keyword new to it is a decision, made by trying it on each harness that is shown it and adding it here.
var portable = set("type", "description", "properties", "required", "items", "additionalProperties", "enum",
	"minimum", "maximum", "minLength", "maxLength", "pattern", "minItems", "maxItems")

// What only one driver emits, and so only its harness is shown. The Claude Agent SDK writes `$schema` (draft-07) at
// the top of each schema and `propertyNames` for a zod record; Claude alone sees them.
var bySource = map[string]map[string]bool{
	"rpc":    {},
	"claude": set("$schema", "propertyNames"),
}

// A tool's name: what every harness takes (letters, digits, _ and -, starting with a letter or _). Antigravity shows a
// tool as mcp_<server>_<name> (mcp_nexus_project_nexus_sprint) and its model takes names of at most 64 characters, so
// a bare name is at most 64 - len("mcp_nexus_project_") = 46.
var toolName = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_-]{0,45}$`)

const metaschema = "https://json-schema.org/draft/2020-12/schema"

var meta *santhosh.Schema

func init() {
	var err error
	meta, err = santhosh.NewCompiler().Compile(metaschema)
	if err != nil {
		panic(fmt.Sprintf("the 2020-12 metaschema does not compile: %v", err))
	}
}

func set(words ...string) map[string]bool {
	m := map[string]bool{}
	for _, w := range words {
		m[w] = true
	}
	return m
}

// Check returns every problem in the tools, one line each, in order.
func Check(tools []Tool) []string {
	var problems []string
	seen := map[string]bool{}
	for _, t := range tools {
		at := fmt.Sprintf("%s %s", t.Source, t.Name)
		say := func(format string, args ...any) {
			problems = append(problems, at+": "+fmt.Sprintf(format, args...))
		}
		if _, known := bySource[t.Source]; !known {
			say("source %q is not one the check knows (rpc, claude): say which harnesses are shown it", t.Source)
			continue
		}
		if !toolName.MatchString(t.Name) {
			say("name %q is not 1 to 46 letters, digits, _ or -, starting with a letter or _", t.Name)
		}
		key := t.Source + "\x00" + t.Listing + "\x00" + t.Name
		if seen[key] {
			say("listed twice in listing %q: a harness refuses a toolbox with two tools of one name", t.Listing)
		}
		seen[key] = true
		for _, p := range CheckSchema(t.Source, t.InputSchema) {
			say("%s", p)
		}
	}
	return problems
}

// CheckSchema returns every problem in one tool's inputSchema.
func CheckSchema(source string, raw json.RawMessage) []string {
	var problems []string
	var doc any
	if err := json.Unmarshal(raw, &doc); err != nil {
		return []string{fmt.Sprintf("inputSchema is not JSON: %v", err)}
	}
	root, ok := doc.(map[string]any)
	if !ok {
		return []string{"inputSchema is not an object"}
	}
	if root["type"] != "object" {
		problems = append(problems, fmt.Sprintf("inputSchema's type is %v, not \"object\": every harness takes a tool's arguments as an object", root["type"]))
	}

	// The 2020-12 metaschema, as Antigravity checks it.
	instance, err := santhosh.UnmarshalJSON(bytes.NewReader(raw))
	if err != nil {
		problems = append(problems, fmt.Sprintf("inputSchema does not read: %v", err))
	} else if err := meta.Validate(instance); err != nil {
		problems = append(problems, "not valid against the JSON Schema 2020-12 metaschema: "+oneLine(err.Error()))
	}

	// The Go MCP SDK's own schema package: read and resolved (each pattern compiled with Go's regexp), as a Go harness
	// does before it lists a tool.
	var schema google.Schema
	if err := json.Unmarshal(raw, &schema); err != nil {
		problems = append(problems, "the Go MCP SDK's schema package does not read it: "+oneLine(err.Error()))
	} else if _, err := schema.Resolve(nil); err != nil {
		problems = append(problems, "the Go MCP SDK's schema package does not resolve it: "+oneLine(err.Error()))
	}

	allowed := bySource[source]
	walk(root, "", func(path string, s map[string]any) {
		var keys []string
		for k := range s {
			keys = append(keys, k)
		}
		sort.Strings(keys)
		for _, k := range keys {
			if !portable[k] && !allowed[k] {
				problems = append(problems, fmt.Sprintf("%s/%s: keyword %q is outside the subset every harness shown it accepts (tools/schemacheck/check.go portable)", path, k, k))
			}
		}
		if p, ok := s["pattern"].(string); ok {
			if why := RE2(p); why != "" {
				problems = append(problems, fmt.Sprintf("%s/pattern %q: Go's regexp (RE2) refuses it: %s", path, p, why))
			}
		}
		if pp, ok := s["patternProperties"].(map[string]any); ok {
			for p := range pp {
				if why := RE2(p); why != "" {
					problems = append(problems, fmt.Sprintf("%s/patternProperties %q: Go's regexp (RE2) refuses it: %s", path, p, why))
				}
			}
		}
		if required, ok := s["required"].([]any); ok {
			props, _ := s["properties"].(map[string]any)
			for _, r := range required {
				name, _ := r.(string)
				if _, ok := props[name]; !ok {
					problems = append(problems, fmt.Sprintf("%s/required: %q is not among its properties", path, name))
				}
			}
		}
	})
	return problems
}

// RE2 says why Go's regexp refuses the pattern, or "" when it compiles.
func RE2(pattern string) string {
	if _, err := regexp.Compile(pattern); err != nil {
		return oneLine(err.Error())
	}
	return ""
}

// The keywords whose value is a schema, a list of schemas, or a map of name to schema. Every other keyword's value is
// data (an enum's values, a default, a description), never walked: a property named "pattern" is a name, not a pattern.
var (
	schemaValued = set("items", "additionalProperties", "propertyNames", "not", "contains", "if", "then", "else",
		"unevaluatedProperties", "unevaluatedItems", "additionalItems", "contentSchema")
	schemaLists = set("anyOf", "allOf", "oneOf", "prefixItems")
	schemaMaps  = set("properties", "patternProperties", "$defs", "definitions", "dependentSchemas")
)

func walk(s map[string]any, path string, visit func(string, map[string]any)) {
	visit(path, s)
	for k, v := range s {
		switch {
		case schemaValued[k]:
			if sub, ok := v.(map[string]any); ok {
				walk(sub, path+"/"+k, visit)
			} else if list, ok := v.([]any); ok && k == "items" {
				walkList(list, path+"/"+k, visit)
			}
		case schemaLists[k]:
			if list, ok := v.([]any); ok {
				walkList(list, path+"/"+k, visit)
			}
		case schemaMaps[k]:
			if m, ok := v.(map[string]any); ok {
				for name, sub := range m {
					if sub, ok := sub.(map[string]any); ok {
						walk(sub, path+"/"+k+"/"+name, visit)
					}
				}
			}
		}
	}
}

func walkList(list []any, path string, visit func(string, map[string]any)) {
	for i, v := range list {
		if sub, ok := v.(map[string]any); ok {
			walk(sub, fmt.Sprintf("%s/%d", path, i), visit)
		}
	}
}

func oneLine(s string) string {
	return strings.Join(strings.Fields(s), " ")
}
