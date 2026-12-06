package main

import (
	"errors"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"strings"

	"github.com/robotgamedevelopers/nexus/src/tailscale/lifecycle"
)

// logName is the file under the state directory that the node's user log goes to (nts.h).
const logName = "nexus-tailscale.log"

// lockName is the file under the state directory that a running node holds an OS lock on (lockDir).
const lockName = "nexus-tailscale.lock"

// cleanDir is an absolute dir without its redundant parts ("..", ".", a trailing separator), so that one directory
// has one spelling from here on; anything else is left as given, for ensureDir to refuse.
func cleanDir(dir string) string {
	if dir == "" || !filepath.IsAbs(dir) {
		return dir
	}
	return filepath.Clean(dir)
}

// ensureDir makes dir a node's state directory: created with any missing parents, every directory it creates and dir
// itself owner-only (ownerOnly, per OS). It touches no network and opens nothing in dir.
func ensureDir(dir string) error {
	if dir == "" {
		return fmt.Errorf("no state directory given (an empty path); pass an absolute directory")
	}
	if !filepath.IsAbs(dir) {
		return fmt.Errorf("the state directory %q is not an absolute path; pass an absolute directory", dir)
	}
	if info, err := os.Lstat(dir); err == nil {
		if info.Mode()&os.ModeSymlink != 0 {
			return fmt.Errorf("the state directory %s is a symbolic link; remove it or give another path", dir)
		}
		if !info.IsDir() {
			return fmt.Errorf("the state directory %s is not a directory; remove what is there or give another path", dir)
		}
	}
	// The directories MkdirAll will create, outermost first, so each is made owner-only once it exists.
	var created []string
	for d := filepath.Clean(dir); ; {
		if _, err := os.Lstat(d); err == nil {
			break
		}
		created = append([]string{d}, created...)
		parent := filepath.Dir(d)
		if parent == d {
			break
		}
		d = parent
	}
	if err := os.MkdirAll(dir, 0o700); err != nil {
		return fmt.Errorf("cannot create the state directory %s: %v; give a directory this user may create, "+
			"or fix the permissions of its parent", dir, err)
	}
	for _, d := range created[:max(len(created)-1, 0)] {
		if err := ownerOnlyCreated(d); err != nil {
			return err
		}
	}
	info, err := os.Lstat(dir)
	if err != nil {
		return fmt.Errorf("cannot read the state directory %s: %v", dir, err)
	}
	if info.Mode()&os.ModeSymlink != 0 {
		return fmt.Errorf("the state directory %s is a symbolic link; remove it or give another path", dir)
	}
	if !info.IsDir() {
		return fmt.Errorf("the state directory %s is not a directory; remove what is there or give another path", dir)
	}
	return ownerOnly(dir, info)
}

// controlName is the file under the state directory that records its control server (lifecycle.Recorded's form).
const controlName = "nexus-tailscale.control"

// stateName is tsnet's file of the node's keys and state, under the state directory.
const stateName = "tailscaled.state"

// checkControl refuses a start whose control server (lifecycle.ControlURL's form) is not the one dir recorded, and
// records it in a directory that has no record yet (owner-only), before the node first starts there and writes its
// state. The record is whole or absent, and on disk before the start goes on (writeRecord): a crash or a power loss
// while it is written must never leave a directory whose state outlives an empty record, which every later start
// refuses. writing runs once the new record's file is written and before it takes the record's name (a test seam).
// dir is held.
func checkControl(dir, control string, writing func()) error {
	recordPath := filepath.Join(dir, controlName)
	recorded := ""
	text, err := os.ReadFile(recordPath)
	switch {
	case err == nil:
		recorded = strings.TrimSpace(string(text))
		if recorded == "" {
			return fmt.Errorf("the state directory's record of its control server, %s, is empty; remove the "+
				"directory's files if it holds no node you need, or give another directory", recordPath)
		}
	case !errors.Is(err, fs.ErrNotExist):
		return fmt.Errorf("cannot read %s: %v", recordPath, err)
	}
	_, statErr := os.Stat(filepath.Join(dir, stateName))
	// State that cannot be looked at counts as state: a start never guesses that a directory is empty.
	hasState := statErr == nil || !errors.Is(statErr, fs.ErrNotExist)
	write, err := lifecycle.CheckRecord(recorded, hasState, control)
	if err != nil {
		return fmt.Errorf("%s (%s)", err.Error(), dir)
	}
	if write == "" {
		return nil
	}
	return writeRecord(dir, recordPath, write+"\n", writing)
}

// writeRecord makes path hold text, durably: written to a file of its own beside it (a new one, never one a link
// names; one left by an earlier crash is removed first), synced, renamed onto path, and the directory synced, so
// path is either absent or whole, after a crash or a power loss too.
func writeRecord(dir, path, text string, writing func()) error {
	temp := path + ".new"
	if err := os.Remove(temp); err != nil && !errors.Is(err, fs.ErrNotExist) {
		return fmt.Errorf("cannot remove %s, left by an earlier start: %v", temp, err)
	}
	f, err := os.OpenFile(temp, os.O_WRONLY|os.O_CREATE|os.O_EXCL|noFollowFlag, 0o600)
	if err != nil {
		return fmt.Errorf("cannot write %s: %v; the state directory must be writable by this user", temp, err)
	}
	fail := func(err error) error {
		f.Close()
		os.Remove(temp)
		return err
	}
	if err := ownerOnlyFile(f); err != nil {
		return fail(err)
	}
	if _, err := f.WriteString(text); err != nil {
		return fail(fmt.Errorf("cannot write %s: %v", temp, err))
	}
	if err := f.Sync(); err != nil {
		return fail(fmt.Errorf("cannot write %s to disk: %v", temp, err))
	}
	if err := f.Close(); err != nil {
		os.Remove(temp)
		return fmt.Errorf("cannot write %s: %v", temp, err)
	}
	writing()
	if err := os.Rename(temp, path); err != nil {
		os.Remove(temp)
		return fmt.Errorf("cannot rename %s to %s: %v", temp, path, err)
	}
	return syncDir(dir)
}

// prepare holds dir for owner (hold: refused while a node uses it), then opens its log file for appending,
// owner-only. Both are the caller's to release and close.
func prepare(dir string, owner int) (*dirLock, *cappedLog, error) {
	held, err := hold(dir, owner)
	if err != nil {
		return nil, nil, err
	}
	logFile, err := openLog(filepath.Join(dir, logName))
	if err != nil {
		held.release()
		return nil, nil, err
	}
	return held, logFile, nil
}
