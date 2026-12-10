package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"slices"
	"sort"
	"strconv"
	"strings"
	"syscall"
	"time"

	"nexus.local/capabilities"
)

type request struct {
	RunID       string
	After       *int64
	WaitSeconds int
	Action      string
	Name        string
	Fields      map[string]string
	Reason      string
	DryRun      bool
	Kind        string
	Since       string
	Limit       *int
}

func command(q request, actor string) ([]string, string, error) {
	args := strings.Fields(q.Action)
	invalid := errors.New(configActions)
	grant := ""
	switch q.Action {
	case "inventory":
		if q.Name != "" {
			args = append(args, "--host", q.Name)
		} else {
			args = append(args, "--list")
		}
	case "history":
		if q.Kind != "" {
			if kinds[q.Kind] == nil {
				return nil, "", invalid
			}
			args = append(args, q.Kind)
		}
		if q.Name != "" {
			if q.Kind == "" || strings.HasPrefix(q.Name, "-") {
				return nil, "", invalid
			}
			args = append(args, q.Name)
		}
		args = append(args, "--json")
		if q.Since != "" {
			args = append(args, "--since", q.Since)
		}
		if q.Limit != nil {
			args = append(args, "--max", strconv.Itoa(*q.Limit))
		}
	case "friend watch", "fleet targets", "fleet rented", "fleet commit-guard", "fleet apply", "fleet status", "fleet cancel":
	default:
		if len(args) != 2 || kinds[args[0]] == nil || !slices.Contains(kindOps, args[1]) || strings.Join(args, " ") != q.Action {
			return nil, "", invalid
		}
		k, op := kinds[args[0]], args[1]
		if q.Name != "" {
			if strings.HasPrefix(q.Name, "-") {
				return nil, "", invalid
			}
			args = append(args, q.Name)
		}
		if op == "add" || op == "set" || op == "remove" {
			grant = "config." + k.name + "." + op
			args = append(args, "--actor", actor)
			if q.Reason != "" {
				args = append(args, "--reason", q.Reason)
			}
			if q.DryRun {
				args = append(args, "--dry-run")
			}
			keys := make([]string, 0, len(q.Fields))
			for name := range q.Fields {
				if !slices.ContainsFunc(append(slices.Clip(k.fields), k.extra...), func(f field) bool { return f.name == name }) || op == "remove" {
					return nil, "", invalid
				}
				keys = append(keys, name)
			}
			sort.Strings(keys)
			for _, key := range keys {
				args = append(args, "--"+key+"="+q.Fields[key])
			}
		} else {
			args = append(args, "--json")
		}
	}
	if grant == "" && (len(q.Fields) > 0 || q.DryRun || q.Reason != "") {
		return nil, "", invalid
	}
	return args, grant, nil
}

func call(args []string, in io.Reader, out io.Writer) error {
	if (len(args) < 3 || len(args) > 5) || args[0] != "mcp-call" || !filepath.IsAbs(args[1]) || filepath.Base(args[1]) != "fleet-config" || args[2] == "" {
		return errors.New("missing server binding")
	}
	dir, actor := args[1], args[2]
	raw, err := io.ReadAll(io.LimitReader(in, 65537))
	if err != nil || len(raw) > 65536 || !json.Valid(raw) {
		return errors.New("invalid config request")
	}
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.DisallowUnknownFields()
	var q request
	if err = dec.Decode(&q); err != nil {
		return fmt.Errorf("invalid config fields (%v): nexus_config takes action, kind, name, fields, reason, since, limit, after, waitSeconds, dryRun and runId; nova-config's own command line goes to nexus_registry as args", err)
	}
	if q.WaitSeconds < 0 || q.WaitSeconds > 8 || q.After != nil && *q.After < 0 || (q.After != nil || q.WaitSeconds != 0) && q.Action != "friend watch" {
		return errors.New("invalid watch cursor")
	}
	argv, grant, err := command(q, actor)
	if err != nil {
		return err
	}
	root := filepath.Dir(dir)
	allowed := func() bool { return grant == "" || capabilities.Granted(root, actor, grant) }
	if !allowed() {
		return capabilities.Refusal(root, actor, grant)
	}
	if err = os.Mkdir(dir, 0700); err != nil && !errors.Is(err, os.ErrExist) {
		return err
	}
	fd, err := syscall.Open(dir, syscall.O_RDONLY|syscall.O_DIRECTORY|syscall.O_NOFOLLOW, 0)
	if err != nil {
		return err
	}
	lock := os.NewFile(uintptr(fd), dir)
	defer lock.Close()
	info, err := lock.Stat()
	if err != nil || info.Mode().Perm()&0077 != 0 || info.Sys().(*syscall.Stat_t).Uid != uint32(os.Geteuid()) {
		return errors.New("unsafe config store")
	}
	if q.Action == "fleet apply" || q.Action == "fleet status" || q.Action == "fleet cancel" {
		if len(args) != 5 {
			return errors.New("missing fleet session binding")
		}
		return fleetJob(dir, actor, args[4], q, out)
	}
	if q.RunID != "" {
		return errors.New("runId only applies to fleet jobs")
	}
	if q.Action == "fleet commit-guard" {
		if len(args) < 4 {
			return errors.New("missing project binding")
		}
		return checkCommits(dir, args[3], q.Name, out)
	}
	mode := syscall.LOCK_SH
	if grant != "" {
		mode = syscall.LOCK_EX
	}
	deadline := time.Now().Add(time.Duration(q.WaitSeconds) * time.Second)
	for {
		if err = syscall.Flock(fd, mode); err != nil {
			return err
		}
		if !allowed() {
			// Taken away while this call waited for the store: said as any other refusal, with who grants it again.
			return capabilities.Refusal(root, actor, grant)
		}
		st, err := openLocal(dir)
		if err != nil {
			return err
		}
		if q.Action == "fleet targets" {
			deps := deps{getenv: func(string) string { return "" }, hostname: os.Hostname, now: time.Now, store: &st}
			var rows bytes.Buffer
			if err := runInventory(context.Background(), []string{"--list"}, deps, &rows); err != nil {
				return err
			}
			var inv inventory
			if err := json.Unmarshal(rows.Bytes(), &inv); err != nil {
				return err
			}
			hashes, err := hostHashes(&inv)
			if err != nil {
				return err
			}
			return json.NewEncoder(out).Encode(hashes)
		}
		if q.Action == "fleet rented" {
			return rentReport(&st, time.Now(), out)
		}
		if q.Action == "friend watch" {
			cursor, err := st.friendCursor()
			if err != nil {
				return err
			}
			if q.After == nil || *q.After != cursor {
				return st.WatchFriends(context.Background(), func(snapshot any) error {
					return json.NewEncoder(out).Encode(map[string]any{"cursor": cursor, "changed": true, "directory": snapshot})
				})
			}
			if !time.Now().Before(deadline) {
				return json.NewEncoder(out).Encode(map[string]any{"cursor": cursor, "changed": false})
			}
			if err = syscall.Flock(fd, syscall.LOCK_UN); err != nil {
				return err
			}
			time.Sleep(100 * time.Millisecond)
			continue
		}
		if q.Action == "inventory" && len(st.Rows["machine"]) == 0 {
			return errors.New(noInventory)
		}
		deps := deps{getenv: func(string) string { return "" }, hostname: os.Hostname, now: time.Now, store: &st}
		var diagnostics bytes.Buffer
		if run(context.Background(), argv, deps, out, &diagnostics) != 0 {
			return errors.New(strings.TrimSpace(diagnostics.String()))
		}
		return nil
	}
}

func main() {
	if len(os.Args) == 2 && os.Args[1] == "schema" {
		fmt.Print(schemaSQL)
		return
	}
	if len(os.Args) >= 3 && len(os.Args) <= 5 && os.Args[1] == "pre-push" {
		if os.Args[2] == "--help" {
			fmt.Println("nexus-config pre-push RULES REMOTE [URL] < git-updates")
			fmt.Println("RULES, one a line: person <address>, marker <text>, trailer <key>, ai-only, seat <address>")
			fmt.Println("What the push sends is each tip less what the remote's git ls-remote lists; never refs/remotes.")
			return
		}
		remote := ""
		if len(os.Args) > 3 {
			remote = os.Args[len(os.Args)-1] // the hook's URL, else its remote
		}
		if err := checkPush(os.Args[2], remote, os.Stdin); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		return
	}
	if len(os.Args) == 7 && os.Args[1] == "fleet-worker" {
		if err := workFleet(os.Args[2], os.Args[3], os.Args[4], os.Args[5], os.Args[6]); err != nil {
			os.Exit(1)
		}
		return
	}
	if err := call(os.Args[1:], os.Stdin, os.Stdout); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

// configActions is the refusal of a call nexus_config does not take: every action it does, so the next call is right.
const configActions = "invalid config arguments: action is <kind> list|show|add|set|remove (kind machine, service, " +
	"friend, harness, model, provider or rented; name the row in name, a write's fields in fields), history (kind and " +
	"name narrow it), inventory (name: one host), friend watch, or fleet targets|rented|commit-guard|apply|status|cancel; " +
	"fields, reason and dryRun go only with add, set or remove"

// noInventory answers an inventory of Nexus's own records when they hold no machine: an empty inventory read as "the
// fleet has no hosts" while the registry held all fourteen (Emma, 2026-12-02).
const noInventory = `nexus's own records hold no machines, so nexus_config has no inventory to give; the fleet's ` +
	`inventory is the registry's: nexus_registry ["inventory"] (a summary), ["inventory", "--host", <name>] or ` +
	`["inventory", "--list"]`
