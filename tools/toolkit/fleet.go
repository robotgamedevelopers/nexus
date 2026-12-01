package toolkit

import (
	"context"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"time"

	"nexus.local/program"
)

// Resolve resources from this release tree. Preview uses only the shipped sample inventory.
func fleetPreview(action, name string) (string, error) {
	// The release tree is the folder above the build's bin/ (tools/program), never above the program the link leads to.
	bin, err := program.BinDir()
	if err != nil {
		return "", err
	}
	root := filepath.Join(filepath.Dir(bin), "drivers", "fleet")
	catalog, err := data.ReadFile("assets/plays.txt")
	if err != nil {
		return "", err
	}
	known := false
	for _, line := range strings.Split(string(catalog), "\n") {
		words := strings.Fields(line)
		if len(words) > 0 && words[0] == name {
			known = true
			break
		}
	}
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	tmp, err := os.MkdirTemp("", "nexus-fleet-")
	if err != nil {
		return "", err
	}
	defer os.RemoveAll(tmp)
	args := []string{"-IB", "-m", "ansible.cli.playbook"}
	switch {
	case action == "check" && name == "":
		args = append(args, "--version")
	case action == "plan" && known:
		args = append(args, "--list-tasks", "-i", filepath.Join(root, "inventory.ini"), filepath.Join(root, "plays", name+".yml"))
	default:
		return "", errors.New("unknown fleet operation or play")
	}
	cmd := exec.CommandContext(ctx, filepath.Join(root, "python/bin/python3.13"), args...)
	cmd.Dir = tmp
	cmd.Env = []string{"HOME=" + tmp, "TMPDIR=" + tmp, "PATH=/usr/bin:/bin", "LANG=C.UTF-8", "ANSIBLE_CONFIG=" + filepath.Join(root, "ansible.cfg"), "ANSIBLE_COLLECTIONS_PATH=" + filepath.Join(root, "collections"), "ANSIBLE_NOCOLOR=1"}
	output, err := cmd.CombinedOutput()
	if err != nil {
		return "", fmt.Errorf("fleet controller: %w %s", err, strings.TrimSpace(string(output)))
	}
	return string(output), nil
}
