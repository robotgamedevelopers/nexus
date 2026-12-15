package main

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path"
	"path/filepath"
	"strconv"
	"strings"
)

type inspectionOutput struct {
	bytes.Buffer
	overflow bool
}

func (w *inspectionOutput) Write(p []byte) (int, error) {
	room := (1 << 20) - w.Len()
	if len(p) > room {
		w.overflow = true
		_, _ = w.Buffer.Write(p[:room])
	} else {
		_, _ = w.Buffer.Write(p)
	}
	return len(p), nil
}

func (w *inspectionOutput) WriteString(s string) (int, error) {
	return w.Write([]byte(s))
}

// Inspection reads a session's own corpus or a fresh private tree populated
// entirely from this call. Caller-supplied options never select host paths.
func inspectNotes(store string, own bool, req noteRequest, limit int, out io.Writer) error {
	root := store
	if len(req.Files) > 256 {
		return errors.New("at most 256 Markdown documents per call")
	}
	// version and self-talk read no corpus. For an AI's own cairns (which sits inside AI-writable home), build
	// supplied documents under os.TempDir(); for nexus's private per-session store, build beside it.
	if len(req.Files) > 0 && req.Action != "version" && req.Action != "self-talk" {
		if !filepath.IsAbs(store) {
			return errors.New("missing session store")
		}
		tmpParent := os.TempDir()
		prefix := ".cairn-docs-"
		if !own {
			tmpParent = filepath.Dir(store)
			if info, err := os.Lstat(tmpParent); err != nil || info.Mode()&os.ModeSymlink != 0 || !info.IsDir() {
				return errors.New("cannot prepare documents")
			}
			prefix = "." + filepath.Base(store) + "-docs-"
		}
		tmp, err := os.MkdirTemp(tmpParent, prefix)
		if err != nil {
			return errors.New("cannot prepare documents")
		}
		defer os.RemoveAll(tmp)
		root = tmp
		if err := writeCorpus(root, req.Files); err != nil {
			return err
		}
	}
	var args []string
	switch req.Action {
	case "version":
		args = []string{"version"}
	case "self-talk":
		args = []string{"self-talk", "--max", strconv.Itoa(limit), "--", "-"}
	default:
		verb := req.Action
		if verb == "document-search" {
			verb = "search"
		}
		args = []string{"memory", verb, "--root", root}
		for _, g := range req.Exclude {
			args = append(args, "--exclude", g)
		}
		switch verb {
		case "search", "check":
			args = append(args, "--channels", "bm25", "--k", strconv.Itoa(limit), "--")
			if verb == "check" {
				args = append(args, "-")
			} else {
				if req.Query == "" {
					return errors.New("provide search terms")
				}
				args = append(args, req.Query)
			}
		case "verify":
			links := req.Links
			if links == "" {
				links = "gate"
			}
			args = append(args, "--links", links, "--fail-max", strconv.Itoa(limit))
			for _, g := range req.Coverage {
				args = append(args, "--coverage", g)
			}
			for _, g := range req.Frontmatter {
				args = append(args, "--frontmatter", g)
			}
			for _, g := range req.Exempt {
				args = append(args, "--exempt", g)
			}
		}
	}
	var result inspectionOutput
	var code int
	if req.Action == "version" || req.Action == "self-talk" {
		code = run(args, strings.NewReader(req.Text), &result, &result)
	} else {
		code = runMemoryWith(args[1:], strings.NewReader(req.Text), &result, &result, true)
	}
	if result.overflow {
		return errors.New("inspection exceeds 1 MiB; use fewer documents or a smaller limit")
	}
	text := strings.ReplaceAll(result.String(), root, "<corpus>")
	if code != 0 {
		return fmt.Errorf("%s", strings.TrimSpace(text))
	}
	_, err := io.WriteString(out, text)
	return err
}

// writeCorpus writes each supplied document as a new regular file through an *os.Root
// descriptor pinned to root, checking every component with Lstat and O_NOFOLLOW.
func writeCorpus(root string, files map[string]string) error {
	rs, err := openRootStore(root, false, false)
	if err != nil {
		return errors.New("invalid document tree")
	}
	defer rs.close()
	for name, text := range files {
		if !fs.ValidPath(name) || strings.Contains(name, "\\") || !strings.HasSuffix(name, ".md") || len(name) > 512 {
			return errors.New("supply relative Markdown filenames")
		}
		dir := path.Dir(name)
		if dir != "." {
			if err := rs.mkdirAll(dir); err != nil {
				return errors.New("invalid document tree")
			}
		}
		// openFile checks all prefixes with Lstat and passes O_NOFOLLOW; O_EXCL refuses any existing name.
		f, err := rs.openFile(name, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0o600)
		if err != nil {
			return errors.New("duplicate or invalid document name")
		}
		_, err = f.WriteString(text)
		closeErr := f.Close()
		if err != nil || closeErr != nil {
			return errors.New("cannot prepare document")
		}
	}
	return nil
}
