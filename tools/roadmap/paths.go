package main

import (
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"os/user"
	"path/filepath"
	"slices"
	"strings"
)

// The most a path argument reads: the request's own limit for contents (mcpCall), so a path is never a way past it.
const pathLimit = 1024 * 1024

const (
	wallReadVariable  = "NEXUS_WALL_READ"
	wallWriteVariable = "NEXUS_WALL_WRITE"
	wallDenyVariable  = "NEXUS_WALL_DENY"
)

// fromPaths is render or check with the data or the page (or both) named by path in the AI's project. Each is read
// through the project's os.Root, so no path, link or ".." reaches outside it, and never from a .git, .claude or .mcp.json.
// render with PagePath writes the page back there.
func (r request) fromPaths() (string, error) {
	return r.fromPathsWithEnv(os.Environ())
}

func (r request) fromPathsWithEnv(env []string) (string, error) {
	if r.project == "" || !filepath.IsAbs(r.project) {
		return "", errors.New("dataPath and pagePath need your project, and this session has none: give data and page as contents")
	}
	if r.DataPath != "" && r.Data != "" || r.PagePath != "" && r.Page != nil {
		return "", errors.New("give each document once: data or dataPath, page or pagePath")
	}
	projClean := filepath.Clean(r.project)
	projReal, err := filepath.EvalSymlinks(projClean)
	if err != nil {
		return "", fmt.Errorf("cannot open your project %s: %v", r.project, err)
	}
	if err := checkProjectWall(projClean, projReal, "", false, env); err != nil {
		return "", err
	}
	root, err := os.OpenRoot(r.project)
	if err != nil {
		return "", fmt.Errorf("cannot open your project %s: %v", r.project, err)
	}
	defer root.Close()
	if r.DataPath != "" {
		cleanTarget, realTarget, err := resolveProjectTarget(projClean, projReal, r.DataPath)
		if err != nil {
			return "", err
		}
		if err := checkProjectWall(cleanTarget, realTarget, r.DataPath, false, env); err != nil {
			return "", err
		}
		if r.Data, err = readIn(root, r.DataPath); err != nil {
			return "", err
		}
	}
	page := r.PagePath
	if page != "" {
		cleanTarget, realTarget, err := resolveProjectTarget(projClean, projReal, page)
		if err != nil {
			return "", err
		}
		if err := checkProjectWall(cleanTarget, realTarget, page, r.Action == "render", env); err != nil {
			return "", err
		}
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

func isProtectedName(part string) bool {
	return strings.EqualFold(part, ".git") || strings.EqualFold(part, ".claude") || strings.EqualFold(part, ".mcp.json")
}

// inProject refuses a path that is not a plain relative one in the project, or that hits .git, .claude or .mcp.json.
func inProject(name string) error {
	if name == "" || filepath.IsAbs(name) || !filepath.IsLocal(name) ||
		slices.ContainsFunc(strings.Split(filepath.ToSlash(name), "/"), isProtectedName) {
		return fmt.Errorf("%s: name a file by its path relative to your project, outside any .git, .claude or .mcp.json", name)
	}
	return nil
}

func resolveProjectTarget(projClean, projReal, name string) (string, string, error) {
	if err := inProject(name); err != nil {
		return "", "", err
	}
	rel := filepath.Clean(filepath.FromSlash(filepath.ToSlash(name)))
	parts := strings.Split(filepath.ToSlash(rel), "/")
	curClean := projClean
	for _, p := range parts {
		curClean = filepath.Join(curClean, p)
		if fi, err := os.Lstat(curClean); err == nil && fi.Mode()&os.ModeSymlink != 0 {
			return "", "", fmt.Errorf("%s: cannot use a symbolic link in your project", name)
		}
	}
	cleanTarget := filepath.Join(projClean, rel)
	realTarget := filepath.Join(projReal, rel)
	if resolved, err := filepath.EvalSymlinks(cleanTarget); err == nil {
		realTarget = resolved
		if relResolved, rerr := filepath.Rel(projReal, resolved); rerr != nil || !filepath.IsLocal(relResolved) ||
			slices.ContainsFunc(strings.Split(filepath.ToSlash(relResolved), "/"), isProtectedName) {
			return "", "", fmt.Errorf("%s: name a file by its path relative to your project, outside any .git, .claude or .mcp.json", name)
		}
	}
	return cleanTarget, realTarget, nil
}

func wallReal(p string) string {
	if r, err := filepath.EvalSymlinks(p); err == nil {
		return r
	}
	return filepath.Clean(p)
}

func wallList(env []string, name string) ([]string, bool) {
	for i := len(env) - 1; i >= 0; i-- {
		if v, ok := strings.CutPrefix(env[i], name+"="); ok {
			var out []string
			for _, p := range strings.Split(v, ":") {
				if filepath.IsAbs(p) {
					out = append(out, filepath.Clean(p))
				}
			}
			return out, true
		}
	}
	return nil, false
}

func wallHomes(env []string) []string {
	var home string
	for i := len(env) - 1; i >= 0; i-- {
		if v, ok := strings.CutPrefix(env[i], "HOME="); ok && filepath.IsAbs(v) {
			home = v
			break
		}
	}
	if home == "" {
		if u, err := user.Current(); err == nil && filepath.IsAbs(u.HomeDir) {
			home = u.HomeDir
		}
	}
	if !filepath.IsAbs(home) {
		return nil
	}
	clean := filepath.Clean(home)
	real := wallReal(clean)
	if clean == real {
		return []string{clean}
	}
	return []string{clean, real}
}

func floorRoot(root string, homes []string) bool {
	for _, home := range homes {
		if home == root || strings.HasPrefix(home, root+"/") {
			return true
		}
	}
	return root == "/"
}

func withinWall(path string, roots, homes []string) bool {
	for _, r := range roots {
		real := wallReal(r)
		if floorRoot(r, homes) || floorRoot(real, homes) {
			continue
		}
		for _, root := range []string{r, real} {
			if path == root || strings.HasPrefix(path, root+"/") {
				return true
			}
		}
	}
	return false
}

func checkProjectWall(cleanTarget, realTarget, rel string, write bool, env []string) error {
	denies, _ := wallList(env, wallDenyVariable)
	for _, d := range denies {
		for _, dd := range []string{d, wallReal(d)} {
			for _, p := range []string{cleanTarget, realTarget} {
				if p == dd || strings.HasPrefix(p, strings.TrimSuffix(dd, "/")+"/") {
					return fmt.Errorf("%s is inside %s, a directory this AI is kept out of", cleanTarget, dd)
				}
			}
		}
	}
	readRoots, okR := wallList(env, wallReadVariable)
	writeRoots, okW := wallList(env, wallWriteVariable)
	if !okR && !okW {
		return nil
	}
	if !okR || !okW {
		return errors.New("this server named an incomplete process wall (" + wallReadVariable + ", " + wallWriteVariable + ")")
	}
	homes := wallHomes(env)
	if write {
		if !withinWall(cleanTarget, writeRoots, homes) || !withinWall(realTarget, writeRoots, homes) {
			return fmt.Errorf("write %s is outside the process wall (docs/policy.md \"The process wall\")", cleanTarget)
		}
		return nil
	}
	// A write directory is also readable (policy/host.cpp); allow either writeRoots or readRoots for reads when rel != "" or project check.
	_ = rel
	if (!withinWall(cleanTarget, readRoots, homes) && !withinWall(cleanTarget, writeRoots, homes)) ||
		(!withinWall(realTarget, readRoots, homes) && !withinWall(realTarget, writeRoots, homes)) {
		return fmt.Errorf("read %s is outside the process wall (docs/policy.md \"The process wall\")", cleanTarget)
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
