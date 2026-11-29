package main

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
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
func inspectNotes(store string, req noteRequest, limit int, out io.Writer) error {
	root := store
	if len(req.Files) > 256 {
		return errors.New("at most 256 Markdown documents per call")
	}
	if len(req.Files) > 0 {
		tmp, err := os.MkdirTemp("", "nx-cairn-docs-")
		if err != nil {
			return err
		}
		defer os.RemoveAll(tmp)
		root = tmp
		for name, text := range req.Files {
			if !fs.ValidPath(name) || strings.Contains(name, "\\") || !strings.HasSuffix(name, ".md") || len(name) > 512 {
				return errors.New("supply relative Markdown filenames")
			}
			dest := filepath.Join(root, name)
			if err = os.MkdirAll(filepath.Dir(dest), 0700); err != nil {
				return errors.New("invalid document tree")
			}
			f, err := os.OpenFile(dest, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
			if err != nil {
				return errors.New("duplicate or invalid document name")
			}
			_, err = f.WriteString(text)
			closeErr := f.Close()
			if err != nil || closeErr != nil {
				return errors.New("cannot prepare document")
			}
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
	code := run(args, strings.NewReader(req.Text), &result, &result)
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
