package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math/rand"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"syscall"
	"time"
)

var (
	dns          = regexp.MustCompile(`^[a-z0-9][a-z0-9-]*(\.[a-z0-9][a-z0-9-]*)+$`)
	repo         = regexp.MustCompile(`^[A-Za-z0-9_-]+/[A-Za-z0-9_-][A-Za-z0-9_.-]*$`)
	ref          = regexp.MustCompile(`^[A-Za-z0-9_][A-Za-z0-9_./-]*$`)
	workflowName = regexp.MustCompile(`^[A-Za-z0-9_][A-Za-z0-9_.-]*\.ya?ml$`)
	digest       = regexp.MustCompile(`^[0-9a-f]{64}$`)
)

func (c Config) validate() error {
	if len(c.Projects) == 0 || c.Parallel < 1 || c.Parallel > 32 {
		return errors.New("supply projects and parallel between 1 and 32")
	}
	seen := map[string]bool{}
	for _, p := range c.Projects {
		id := strings.ToLower(p.Host + "/" + p.Repo)
		if seen[id] || !dns.MatchString(p.Host) || !repo.MatchString(p.Repo) || !ref.MatchString(p.Ref) || strings.Contains(p.Ref, "..") || len(p.Workflows) == 0 {
			return fmt.Errorf("invalid or duplicate project %q", id)
		}
		seen[id] = true
		for _, w := range p.Workflows {
			key := id + "/" + strings.ToLower(w.File)
			if seen[key] || !workflowName.MatchString(w.File) || !digest.MatchString(w.SHA256) {
				return fmt.Errorf("invalid or duplicate workflow or missing digest for %q", key)
			}
			seen[key] = true
		}
	}
	return nil
}

func read(path string, v any) error {
	f, err := os.Open(path)
	if err != nil {
		return err
	}
	defer f.Close()
	d := json.NewDecoder(f)
	d.DisallowUnknownFields()
	if err = d.Decode(v); err != nil {
		return err
	}
	if d.Decode(new(any)) != io.EOF {
		return errors.New("unexpected data after JSON")
	}
	return nil
}

func save(dir string, st state) error {
	f, err := os.CreateTemp(dir, ".nightly-")
	if err != nil {
		return err
	}
	defer os.Remove(f.Name())
	if err = json.NewEncoder(f).Encode(st); err == nil {
		err = f.Sync()
	}
	if e := f.Close(); err == nil {
		err = e
	}
	if err != nil {
		return err
	}
	if err = os.Rename(f.Name(), filepath.Join(dir, "state.json")); err != nil {
		return err
	}
	d, err := os.Open(dir)
	if err != nil {
		return err
	}
	defer d.Close()
	return d.Sync()
}

func wake(now time.Time, active bool) time.Duration {
	start, end := window(now)
	boundary := end
	period := 30 * time.Second
	if !now.Before(end) {
		boundary = start.AddDate(0, 0, 1)
		if active {
			period = 5 * time.Second
		} else {
			period = time.Minute
		}
	}
	return min(period, boundary.Sub(now))
}

func run(dir, action string) error {
	info, err := os.Lstat(dir)
	if err != nil {
		return err
	}
	if !info.IsDir() || info.Mode().Perm()&0077 != 0 {
		return errors.New("nightly requires a private directory (0700)")
	}
	if action == "serve" {
		f, err := os.OpenFile(filepath.Join(dir, "lock"), os.O_CREATE|os.O_RDWR, 0600)
		if err != nil {
			return err
		}
		defer f.Close()
		if err = syscall.Flock(int(f.Fd()), syscall.LOCK_EX|syscall.LOCK_NB); err != nil {
			return fmt.Errorf("cannot take nightly lock: %w", err)
		}
	}
	var st state
	if err = read(filepath.Join(dir, "state.json"), &st); err != nil && !os.IsNotExist(err) {
		return err
	}
	if action == "status" {
		return json.NewEncoder(os.Stdout).Encode(st)
	}
	var c Config
	if err = read(filepath.Join(dir, "config.json"), &c); err != nil {
		return err
	}
	if err = c.validate(); err != nil {
		return err
	}
	api := NewActions(dir)
	s := scheduler{api, time.Now, func(v state) error { return save(dir, v) }, rand.Int63}
	ctx := context.Background()
	if action == "check" {
		var errs []error
		for _, p := range c.Projects {
			for _, w := range p.Workflows {
				if err := api.preflight(ctx, p, w); err != nil {
					errs = append(errs, fmt.Errorf("%s/%s: %w", p.Repo, w.File, err))
				}
			}
		}
		return errors.Join(errs...)
	}
	if action == "plan" {
		start, end := window(s.Now())
		if !s.Now().Before(end) {
			start = start.AddDate(0, 0, 1)
		}
		if !st.Night.Equal(start) {
			st.Queue, err = s.plan(ctx, c, st, start)
			if err != nil {
				return err
			}
		}
		return json.NewEncoder(os.Stdout).Encode(st.Queue)
	}
	for {
		before := s.Now()
		err = s.tick(ctx, c, &st)

		if err != nil {
			fmt.Fprintln(os.Stderr, s.Now().UTC().Format(time.RFC3339), err)
		}
		now := s.Now()
		start, end := window(before)
		if before.Before(end) && !now.Before(end) || !before.Before(end) && !now.Before(start.AddDate(0, 0, 1)) {
			continue
		}
		time.Sleep(wake(now, len(st.Active) > 0))
	}
}

func main() {
	if len(os.Args) != 2 || (os.Args[1] != "serve" && os.Args[1] != "check" && os.Args[1] != "plan" && os.Args[1] != "status") {
		fmt.Fprintln(os.Stderr, "usage: nexus-nightly serve|check|plan|status")
		os.Exit(2)
	}
	home, err := os.UserHomeDir()
	if err == nil {
		err = run(filepath.Join(home, ".nexus", "server", "nightly"), os.Args[1])
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
