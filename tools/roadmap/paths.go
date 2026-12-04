package main

import (
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"slices"
	"strings"
)

// The most a path argument reads: the request's own limit for contents (mcpCall), so a path is never a way past it.
const pathLimit = 1024 * 1024

// fromPaths is render or check with the data or the page (or both) named by path in the AI's project. Each is read
// through the project's os.Root, so no path, link or ".." reaches outside it, and never from a .git. render with
// PagePath writes the page back there.
func (r request) fromPaths() (string, error) {
	if r.project == "" || !filepath.IsAbs(r.project) {
		return "", errors.New("dataPath and pagePath need your project, and this session has none: give data and page as contents")
	}
	if r.DataPath != "" && r.Data != "" || r.PagePath != "" && r.Page != nil {
		return "", errors.New("give each document once: data or dataPath, page or pagePath")
	}
	root, err := os.OpenRoot(r.project)
	if err != nil {
		return "", fmt.Errorf("cannot open your project %s: %v", r.project, err)
	}
	defer root.Close()
	if r.DataPath != "" {
		if r.Data, err = readIn(root, r.DataPath); err != nil {
			return "", err
		}
	}
	page := r.PagePath
	if page != "" {
		text, err := readIn(root, page)
		switch {
		case err == nil:
			r.Page = &text
		case errors.Is(err, fs.ErrNotExist):
			r.Page = nil // render starts the page; check says it is missing
		default:
			return "", err
		}
	}
	r.DataPath, r.PagePath = "", ""
	result, err := r.result()
	if err != nil || page == "" || r.Action != "render" {
		return result, err
	}
	if err = writeIn(root, page, result); err != nil {
		return "", err
	}
	return fmt.Sprintf("OK: wrote %s (%d bytes)\n", page, len(result)), nil
}

// inProject refuses a path that is not a plain relative one in the project, or that is in a .git.
func inProject(name string) error {
	if name == "" || filepath.IsAbs(name) || !filepath.IsLocal(name) ||
		slices.Contains(strings.Split(filepath.ToSlash(name), "/"), ".git") {
		return fmt.Errorf("%s: name a file by its path relative to your project, outside any .git", name)
	}
	return nil
}

func readIn(root *os.Root, name string) (string, error) {
	if err := inProject(name); err != nil {
		return "", err
	}
	f, err := root.Open(name)
	if errors.Is(err, fs.ErrNotExist) {
		return "", fmt.Errorf("%s is not in your project: %w", name, fs.ErrNotExist)
	} else if err != nil {
		return "", fmt.Errorf("%s: cannot read it in your project (%v)", name, err)
	}
	defer f.Close()
	if info, err := f.Stat(); err != nil || !info.Mode().IsRegular() {
		return "", fmt.Errorf("%s is not a file", name)
	}
	b, err := io.ReadAll(io.LimitReader(f, pathLimit+1))
	if err != nil {
		return "", fmt.Errorf("%s: %v", name, err)
	}
	if len(b) > pathLimit {
		return "", fmt.Errorf("%s exceeds 1 MiB", name)
	}
	return string(b), nil
}

func writeIn(root *os.Root, name, text string) error {
	f, err := root.OpenFile(name, os.O_WRONLY|os.O_CREATE|os.O_TRUNC, 0o644)
	if err != nil {
		return fmt.Errorf("%s: cannot write it in your project (%v)", name, err)
	}
	if _, err = io.WriteString(f, text); err != nil {
		f.Close()
		return fmt.Errorf("%s: %v", name, err)
	}
	return f.Close()
}
