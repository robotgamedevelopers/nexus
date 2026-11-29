package capabilities

import (
	"bytes"
	"io"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"syscall"
)

var grantIdentifier = regexp.MustCompile("^[a-zA-Z0-9][a-zA-Z0-9._-]{0,127}$")

// The server chooses the principal. Read the operator's ACL at mutation time so
// revocation also applies to drivers already connected.
func Granted(dir, principal, capability string) bool {
	if !grantIdentifier.MatchString(principal) {
		return false
	}
	f, err := os.OpenFile(filepath.Join(dir, "tool-grants"), os.O_RDONLY|syscall.O_NOFOLLOW|syscall.O_NONBLOCK, 0)
	if err != nil {
		return false
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil || !info.Mode().IsRegular() || info.Mode().Perm()&0077 != 0 {
		return false
	}
	st, ok := info.Sys().(*syscall.Stat_t)
	if !ok || st.Uid != uint32(os.Geteuid()) || st.Nlink != 1 {
		return false
	}
	raw, err := io.ReadAll(io.LimitReader(f, 65537))
	if err != nil || len(raw) > 65536 {
		return false
	}
	allow := false
	for _, line := range bytes.Split(raw, []byte("\n")) {
		row := strings.TrimSpace(string(line))
		if row == "" || strings.HasPrefix(row, "#") {
			continue
		}
		fields := strings.Fields(row)
		if len(fields) != 2 || !grantIdentifier.MatchString(fields[0]) || !grantIdentifier.MatchString(fields[1]) {
			return false
		}
		if fields[0] == principal && fields[1] == capability {
			allow = true
		}
	}
	return allow
}
