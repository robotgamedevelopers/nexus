package config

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
	invalid := errors.New("invalid config arguments")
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
		return errors.New("invalid config fields")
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
		return fmt.Errorf("requires explicit %s capability", grant)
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
			return errors.New("capability revoked")
		}
		st := localStore{dir: dir, Rows: map[string]map[string]Row{}}
		raw, err := capabilities.ReadOwned(filepath.Join(dir, "state.json"), 256<<20)
		if err == nil {
			err = json.NewDecoder(bytes.NewReader(raw)).Decode(&st)
			if err != nil || st.Rows == nil {
				return errors.New("invalid config store")
			}
		} else if !errors.Is(err, os.ErrNotExist) {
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
			var cursor int64
			for i := len(st.Entries) - 1; i >= 0; i-- {
				h := st.Entries[i]
				if h.Kind == "friend" || h.Kind == "harness" {
					cursor = h.ID
					break
				}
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
		deps := deps{getenv: func(string) string { return "" }, hostname: os.Hostname, now: time.Now, store: &st}
		var diagnostics bytes.Buffer
		if run(context.Background(), argv, deps, out, &diagnostics) != 0 {
			return errors.New(strings.TrimSpace(diagnostics.String()))
		}
		return nil
	}
}

// Main is nexus-config (the fleet records, the push guard and the fleet jobs): the verb config of the one program
// (tools/nexusgo), run with os.Args as the helper's own. It exits the process or returns when done.
func Main() {
	if len(os.Args) == 2 && os.Args[1] == "schema" {
		fmt.Print(schemaSQL)
		return
	}
	if len(os.Args) == 3 && os.Args[1] == "pre-push" {
		if os.Args[2] == "--help" {
			fmt.Println("nexus-config pre-push RULES < git-updates")
			return
		}
		if err := checkPush(os.Args[2], os.Stdin); err != nil {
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
