package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"time"

	"nexus.local/capabilities"
)

type vaultRequest struct {
	Action    string
	Name      string
	Seat      string
	PublicKey string
	Names     []string
	// exec: nova-secrets exec of the server login's store (store_exec.go)
	Only           []string
	Command        []string
	Cwd            string
	TimeoutSeconds int
	// registry: nova-config's arguments (registry.go)
	Args []string
}

// A model chooses an operator-installed job by name. Only the owner chooses its
// binary, arguments and environment keys. The child inherits no provider login.
type vaultJob struct {
	Argv []string
	Keys []string
}

func runJob(t tool, root, ai, account, name string) error {
	if !slotName.MatchString(name) {
		return errors.New("invalid job name")
	}
	if !capabilities.Granted(root, ai, "secrets.exec."+name) {
		return capabilities.Refusal(root, ai, "secrets.exec."+name)
	}
	dir := root
	for _, component := range []string{"vault-jobs", ai, account} {
		dir = filepath.Join(dir, component)
		info, err := os.Lstat(dir)
		if err != nil || !info.IsDir() || info.Mode().Perm()&0022 != 0 || info.Sys().(*syscall.Stat_t).Uid != uint32(os.Geteuid()) {
			return errors.New("invalid job directory")
		}
	}
	file := filepath.Join(dir, name+".json")
	f, err := os.OpenFile(file, os.O_RDONLY|syscall.O_NOFOLLOW|syscall.O_NONBLOCK, 0)
	if err != nil {
		return errors.New("job unavailable")
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil || !info.Mode().IsRegular() || info.Sys().(*syscall.Stat_t).Nlink != 1 || info.Mode().Perm()&0077 != 0 || info.Sys().(*syscall.Stat_t).Uid != uint32(os.Geteuid()) {
		return errors.New("invalid job file")
	}
	raw, err := io.ReadAll(io.LimitReader(f, 16*1024+1))
	var job vaultJob
	if err != nil || len(raw) > 16*1024 || json.Unmarshal(raw, &job) != nil || len(job.Argv) == 0 || !filepath.IsAbs(job.Argv[0]) || len(job.Keys) == 0 {
		return errors.New("invalid job")
	}
	for _, key := range job.Keys {
		if !envName.MatchString(key) {
			return errors.New("invalid job key")
		}
	}
	lookup := t.lookPath
	t.lookPath = func(s string) (string, error) {
		if s == job.Argv[0] {
			return s, nil
		}
		return lookup(s)
	}
	t.become = func(argv, env []string) error {
		ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
		defer cancel()
		cmd := exec.CommandContext(ctx, argv[0], argv[1:]...)
		cmd.Dir = "/"
		cmd.Env = env
		return cmd.Run()
	}
	return t.exec(append([]string{"--only", strings.Join(job.Keys, ","), "--"}, job.Argv...))
}

// execGrant is the capability that runs a command of the AI's own choosing with secrets (exec with only and command).
// The admin AI holds it with no grant (adminAI); any other AI only by a line in tool-grants, as "stella secrets.exec".
const execGrant = "secrets.exec"

// adminAI is ais.json's admin as the server decides it (accounts::adminFor): "admin": true, not limited, on an account
// accounts.json holds that is not API-billed. It reads the files of the server's nexus-config/ under root, owned by
// this login and writable by no one else; anything it cannot read or does not understand is not admin.
func adminAI(root, ai, account string) bool {
	read := func(name string, v any) bool {
		f, err := os.OpenFile(filepath.Join(root, "nexus-config", name), os.O_RDONLY|syscall.O_NOFOLLOW|syscall.O_NONBLOCK, 0)
		if err != nil {
			return false
		}
		defer f.Close()
		info, err := f.Stat()
		if err != nil || !info.Mode().IsRegular() || info.Mode().Perm()&0022 != 0 || info.Sys().(*syscall.Stat_t).Uid != uint32(os.Geteuid()) {
			return false
		}
		raw, err := io.ReadAll(io.LimitReader(f, 4<<20+1))
		return err == nil && len(raw) <= 4<<20 && json.Unmarshal(raw, v) == nil
	}
	var ais struct {
		AIs []struct {
			Name  string
			Admin bool
			Limit *bool
		}
	}
	var accounts struct {
		Accounts []struct {
			Name    string
			Billing string
		}
	}
	if !read("ais.json", &ais) || !read("accounts.json", &accounts) {
		return false
	}
	admin := false
	for _, a := range ais.AIs {
		if a.Name == ai {
			admin = a.Admin && (a.Limit == nil || !*a.Limit)
		}
	}
	if !admin {
		return false
	}
	for _, a := range accounts.Accounts {
		if a.Name == account {
			return a.Billing != "api"
		}
	}
	return false
}

// emptyNames is names' answer for a vault with no secret in it: which vault the session reads and how one gets there.
func emptyNames(ai, account string) string {
	return fmt.Sprintf("None. The vault this session reads, AI %s on account %s (vault/%s/%s in the server directory), "+
		"holds no secret. The owner stores one with /secrets set NAME in this AI's tab on this account; a vault is the AI's "+
		"on one account, so a value stored for this AI on another account is in that account's vault. nexus_secrets exec "+
		"reads the server login's own store, not this vault.", ai, account, ai, account)
}

// The driver's last argument to mcp-call: who in the session made this call, as the harness stamped it on the call
// (drivers/claude/src/callers.ts), never as the request says. Only kCallerMain opens exec.
const (
	kCallerMain  = "caller=main"
	kCallerChild = "caller=child"
)

const kExecRefusedChild = "SECRETS EXEC REFUSED reason=child: nexus_secrets exec runs only in the admin AI's own " +
	"session, never in a sub-agent's (v2-secrets-exec-scope)"
const kExecRefusedUnknown = "SECRETS EXEC REFUSED reason=caller: nexus_secrets exec runs only in the admin AI's own " +
	"session, and this driver did not say the session itself made the call (v2-secrets-exec-scope)"

// sessionItself refuses free-form exec unless the driver said the AI's own session made the call. It fails closed:
// a sub-agent's call, and a call no driver vouched for, are both refused.
func sessionItself(caller string) error {
	switch caller {
	case kCallerMain:
		return nil
	case kCallerChild:
		return errors.New(kExecRefusedChild)
	default:
		return errors.New(kExecRefusedUnknown)
	}
}

func mcpVault(args []string, in io.Reader, out io.Writer) error {
	return mcpVaultOn(serverHost, args, in, out)
}

// mcpVaultOn is mcpVault on a machine: serverHost, or a test's fake one.
func mcpVaultOn(machine func() (storeExecHost, error), args []string, in io.Reader, out io.Writer) error {
	// The driver's caller argument, when it gives one, comes last (kCallerMain or kCallerChild); none is no word that
	// the session itself made the call, and exec is refused (the RPC drivers give none: they cannot tell).
	caller := ""
	if n := len(args); n >= 2 && strings.HasPrefix(args[n-1], "caller=") {
		if args[n-1] != kCallerMain && args[n-1] != kCallerChild {
			return errors.New("invalid caller")
		}
		caller, args = args[n-1], args[:n-1]
	}
	if len(args) < 1 || len(args) > 2 || !filepath.IsAbs(args[0]) {
		return errors.New("missing vault binding")
	}
	project := "" // the session's working directory, where exec runs a command unless told another
	if len(args) == 2 && filepath.IsAbs(args[1]) {
		project = args[1]
	}
	slot := filepath.Clean(args[0])
	aiDir, account := filepath.Split(slot)
	aiDir = filepath.Clean(aiDir)
	ai := filepath.Base(aiDir)
	parent := filepath.Dir(aiDir)
	if filepath.Base(parent) != "vault" || !slotName.MatchString(ai) || !slotName.MatchString(account) {
		return errors.New("invalid vault binding")
	}
	root := filepath.Dir(parent)
	raw, err := io.ReadAll(io.LimitReader(in, 65537))
	var q vaultRequest
	if err != nil || len(raw) > 65536 || !json.Valid(raw) {
		return errors.New("invalid vault request")
	}
	d := json.NewDecoder(bytes.NewReader(raw))
	d.DisallowUnknownFields()
	if d.Decode(&q) != nil {
		return errors.New("invalid vault arguments")
	}
	var grant string
	switch q.Action {
	case "names", "seat list":
	case "init", "seat add", "seat remove", "grant":
		grant = "secrets." + strings.ReplaceAll(q.Action, " ", ".")
	case "registry":
		// Checked before anything else, as exec is: who may run what (registry.go registryPermit).
		who := registryPermit{adminAI(root, ai, account), func(grant string) bool { return capabilities.Granted(root, ai, grant) },
			func(grant string) error { return capabilities.Refusal(root, ai, grant) }}
		if err := who.allows(q.Args); err != nil {
			return err
		}
		host, err := machine()
		if err != nil {
			return err
		}
		c, err := readRegistry(root)
		if err != nil {
			return err
		}
		text, status := registry(host, c, ai, q.Args, project, q.TimeoutSeconds)
		if status != 0 {
			return errors.New(strings.TrimRight(text, "\n"))
		}
		_, err = io.WriteString(out, text)
		return err
	case "exec":
		if len(q.Command) > 0 || len(q.Only) > 0 {
			// Checked before anything else, so an AI without it learns nothing about the store, not even a name.
			if !adminAI(root, ai, account) {
				if capabilities.Granted(root, ai, execGrant) {
					// v1 runs a granted AI's command inside the packaged wall (exec_wall.go); this helper has no
					// wall, and an unwalled command runs as the server login. Refused until the wall is here, as
					// the v2 broker's policy refuses every non-admin exec (audit r2 vault F4).
					return errors.New("SECRETS EXEC REFUSED reason=wall: on this build nexus_secrets exec runs only " +
						"for the admin AI; a secrets.exec grant does not open it, because no wall here keeps a " +
						"granted AI's command out of the server login's files")
				}
				return capabilities.Refusal(root, ai, execGrant)
			}
			if err := sessionItself(caller); err != nil {
				return err
			}
			host, err := machine()
			if err != nil {
				return err
			}
			text, status := storeExec(host, storeExecRequest{q.Only, q.Command, q.Cwd, q.TimeoutSeconds}, project)
			if status != 0 {
				return errors.New(strings.TrimRight(text, "\n"))
			}
			_, err = io.WriteString(out, text)
			return err
		}
		// A named job is the operator's argv, grant-gated (runJob); a sub-agent still runs none, as the broker refuses
		// every exec of a child. A call with no caller word runs one as before: the RPC drivers cannot tell.
		if caller == kCallerChild {
			return errors.New(kExecRefusedChild)
		}
		if !slotName.MatchString(q.Name) {
			return errors.New("invalid job")
		}
		grant = "secrets.exec." + q.Name
	case "set":
		if !envName.MatchString(q.Name) || len(q.Name) > 128 {
			return errors.New("provide a secret name")
		}
		_, err = fmt.Fprintf(out, "The account owner can enter the value in nexus with /secrets set %s.", q.Name)
		return err
	default:
		return errors.New("unknown vault operation")
	}
	if grant != "" && !capabilities.Granted(root, ai, grant) {
		return capabilities.Refusal(root, ai, grant)
	}
	// All diagnostics returned to MCP use fixed messages. Upstream commands may
	// write paths or recovery instructions for a human; none cross this boundary.
	var public bytes.Buffer
	err = lockedSlot(root, ai, account, q.Action == "init" || q.Action == "grant" || q.Action == "seat add" || q.Action == "seat remove", nil, func(t tool) error {
		if grant != "" && !capabilities.Granted(root, ai, grant) {
			return errors.New("permission revoked")
		}
		var err error
		switch q.Action {
		case "init":
			var o opts
			o, _, err = t.parse("set", []string{"NAME"}, 1, true)
			if err == nil {
				err = t.bootstrap(o, false)
			}
		case "seat add":
			err = t.seatAdd([]string{q.Seat, q.PublicKey})
		case "seat remove":
			if strings.EqualFold(q.Seat, "owner") {
				return errors.New("the active owner seat is required")
			}
			err = t.seatRemove([]string{q.Seat})
		case "seat list":
			t.stdout = &public
			err = t.seatList(nil)
		case "names":
			err = popupAction(t, []string{root, ai, account, "names"}, &public)
			if err == nil {
				_, names, _ := strings.Cut(public.String(), "\n")
				public.Reset()
				public.WriteString(names)
			}
		case "grant":
			if len(q.Names) == 0 || len(q.Names) > 64 || !agePub.MatchString(q.PublicKey) {
				return errors.New("invalid grant")
			}
			for _, name := range q.Names {
				if !envName.MatchString(name) {
					return errors.New("invalid secret name")
				}
			}
			err = t.grant([]string{strings.Join(q.Names, ","), "--to", q.Seat, "--pub", q.PublicKey})
		case "exec":
			err = runJob(t, root, ai, account, q.Name)
		}
		return err
	})
	if errors.Is(err, os.ErrNotExist) && (q.Action == "names" || q.Action == "seat list") {
		err = nil
	}
	if err != nil {
		return errors.New("vault operation failed")
	}
	if public.Len() == 0 {
		if q.Action == "names" {
			// Which vault was read, so an empty one reads as empty and not as a binding gone wrong: the server binds
			// every harness's session to vault/<AI>/<account> (src/server/drivers.cpp), the same way for each.
			public.WriteString(emptyNames(ai, account))
		} else if q.Action == "seat list" {
			public.WriteString("None.")
		} else {
			public.WriteString("Done.")
		}
	}
	_, err = out.Write(public.Bytes())
	return err
}
