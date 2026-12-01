package cairn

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
	// version and self-talk read no corpus. The others build the supplied documents beside the session store, in the
	// server's own state, never in the shared temporary directory.
	if len(req.Files) > 0 && req.Action != "version" && req.Action != "self-talk" {
		if !filepath.IsAbs(store) {
			return errors.New("missing session store")
		}
		tmp, err := os.MkdirTemp(filepath.Dir(store), "."+filepath.Base(store)+"-docs-")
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

// writeCorpus writes each supplied document as a new regular file under root, making its directories one at a time:
// a name that meets a link, or anything but a directory this tree holds, is refused, never written through.
func writeCorpus(root string, files map[string]string) error {
	for name, text := range files {
		if !fs.ValidPath(name) || strings.Contains(name, "\\") || !strings.HasSuffix(name, ".md") || len(name) > 512 {
			return errors.New("supply relative Markdown filenames")
		}
		parts := strings.Split(name, "/")
		dir := root
		for _, part := range parts[:len(parts)-1] {
			dir = filepath.Join(dir, part)
			if err := os.Mkdir(dir, 0700); err != nil && !errors.Is(err, fs.ErrExist) {
				return errors.New("invalid document tree")
			}
			if info, err := os.Lstat(dir); err != nil || !info.IsDir() {
				return errors.New("invalid document tree")
			}
		}
		// O_EXCL with O_CREATE refuses a name that is already there, a link included.
		f, err := os.OpenFile(filepath.Join(dir, parts[len(parts)-1]), os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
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
