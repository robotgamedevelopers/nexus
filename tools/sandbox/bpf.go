package main

// The seccomp-bpf program, built for one architecture from the wall's options. It is
// pure, so unit tests build and interpret it on every OS for every architecture.
// seccomp_linux.go installs it. What each rule is for, and what was measured, is in
// cmd/nova-sandbox/README.md; the tests check the rule names below.

const (
	// An action the kernel does not know is treated as a kill, so KILL_PROCESS is safe
	// on kernels older than 4.14 too.
	secRetKill       = 0x80000000 // SECCOMP_RET_KILL_PROCESS
	secRetErrnoEPERM = 0x00050000 | 1
	secRetErrnoNOSYS = 0x00050000 | 38 // ENOSYS, the same number on amd64 and arm64
	secRetAllow      = 0x7fff0000
	x32Bit           = 0x40000000
)

// classic-BPF opcodes.
const (
	bpfLdWAbs = 0x20 // BPF_LD | BPF_W | BPF_ABS
	bpfJeqK   = 0x15 // BPF_JMP | BPF_JEQ | BPF_K
	bpfJgeK   = 0x35 // BPF_JMP | BPF_JGE | BPF_K
	bpfJmpJA  = 0x05 // BPF_JMP | BPF_JA
	bpfAndK   = 0x54 // BPF_ALU | BPF_AND | BPF_K
	bpfRetK   = 0x06 // BPF_RET | BPF_K
)

// seccomp_data offsets; args are read by their low word (little-endian targets). The
// kernel reads socket's family, type and protocol as int, so the high word is ignored.
const (
	offNr   = 0
	offArch = 4
	offArg0 = 16
	offArg1 = 24
	offArg2 = 32
	offArg3 = 40
)

// Linux values, written out so the program is the same whatever OS builds it.
const (
	afUnix       = 1
	afInet       = 2
	afInet6      = 10
	afNetlink    = 16
	netlinkRoute = 0 // NETLINK_ROUTE: interfaces and addresses; sock_diag (4) lists other processes' sockets
	msgFastopen  = 0x20000000
	sockStream   = 1
	sockTypeMsk  = 0xf // SOCK_TYPE_MASK: drops SOCK_NONBLOCK and SOCK_CLOEXEC
	ipprotoTCP   = 6
	// CLONE_NEWNS, NEWCGROUP, NEWUTS, NEWIPC, NEWUSER, NEWPID, NEWNET and NEWTIME: every flag that makes a
	// namespace. 0x80 is NEWTIME for unshare; in clone it lies in the exit signal byte, where no signal reaches it.
	cloneNewMask = 0x7E020080
)

// archNums is one architecture's AUDIT_ARCH and the syscall numbers the filter names.
type archNums struct {
	audit                  uint32
	socket, socketpair     uint32
	ptrace                 uint32
	uringSetup, uringEnter uint32
	uringRegister          uint32
	sendto, sendmsg        uint32
	sendmmsg               uint32
	listen, accept         uint32
	accept4                uint32
	unshare, setns         uint32
	clone, clone3          uint32
}

var archTable = map[string]archNums{
	"amd64": {audit: 0xc000003e, socket: 41, socketpair: 53, ptrace: 101, uringSetup: 425, uringEnter: 426, uringRegister: 427,
		sendto: 44, sendmsg: 46, sendmmsg: 307, listen: 50, accept: 43, accept4: 288,
		unshare: 272, setns: 308, clone: 56, clone3: 435},
	"arm64": {audit: 0xc00000b7, socket: 198, socketpair: 199, ptrace: 117, uringSetup: 425, uringEnter: 426, uringRegister: 427,
		sendto: 206, sendmsg: 211, sendmmsg: 269, listen: 201, accept: 202, accept4: 242,
		unshare: 97, setns: 268, clone: 220, clone3: 435},
}

// netRule is what the filter does to network sockets.
type netRule int

const (
	netOpen     netRule = iota // no --net-deny: nothing is promised, no rule
	netClosed                  // --net-deny: no inet or packet socket of any type
	netTCPOnly                 // --net-deny --net-allow: inet SOCK_STREAM TCP only, for Landlock to check
	netTCPPorts                // --net-tcp: every socket kind, but no TCP Fast Open, listen or accept, for Landlock to check TCP
)

// filterOpts is what the wall asks of the filter.
type filterOpts struct {
	net    netRule
	listen bool // --net-tcp ephemeral: listen and accept, on a port Landlock let it bind
}

func filterOptsOf(w *wall) filterOpts {
	var o filterOpts
	switch {
	case w.netDeny && len(w.netAllow) > 0:
		o.net = netTCPOnly
	case w.netDeny:
		o.net = netClosed
	case len(w.netTCP) > 0 || w.netEphemeral:
		o.net, o.listen = netTCPPorts, w.netEphemeral
	}
	return o
}

// insn is one instruction with symbolic jump targets; label names its own position.
// An empty target is the next instruction.
type insn struct {
	label  string
	code   uint16
	k      uint32
	jt, jf string
}

// sockFilter is struct sock_filter.
type sockFilter struct {
	Code uint16
	Jt   uint8
	Jf   uint8
	K    uint32
}

// assemble resolves the labels into the kernel's relative offsets. A missing label or
// a backward or too-long jump is a bug in buildFilter, not an input, so it panics.
func assemble(src []insn) []sockFilter {
	at := map[string]int{}
	for i, in := range src {
		if in.label != "" {
			at[in.label] = i
		}
	}
	off := func(i int, label string) uint8 {
		if label == "" {
			return 0
		}
		to, ok := at[label]
		if !ok || to <= i || to-i-1 > 255 {
			panic("seccomp: bad jump to " + label)
		}
		return uint8(to - i - 1)
	}
	out := make([]sockFilter, len(src))
	for i, in := range src {
		out[i] = sockFilter{Code: in.code, K: in.k, Jt: off(i, in.jt), Jf: off(i, in.jf)}
		if in.code == bpfJmpJA {
			out[i] = sockFilter{Code: in.code, K: uint32(off(i, in.jt))}
		}
	}
	return out
}

// buildFilter assembles the program for arch and names its rules in the order they
// apply, for the tests. Every rule the program holds is named here and nowhere else.
func buildFilter(arch archNums, o filterOpts) ([]sockFilter, []string) {
	p := []insn{
		{code: bpfLdWAbs, k: offArch},
		{code: bpfJeqK, k: arch.audit, jf: "kill"},
		{code: bpfLdWAbs, k: offNr},
		// x32 syscalls carry bit 30 and pass the x86_64 arch check: refuse them all,
		// or each would be an unfiltered twin of a refused syscall.
		{code: bpfJgeK, k: x32Bit, jt: "kill"},
	}
	names := []string{"kill: another architecture's syscall (i386, x32 compat)", "kill: an x32 syscall number"}
	p = append(p,
		insn{code: bpfJeqK, k: arch.socket, jt: "socket"},
		insn{code: bpfJeqK, k: arch.socketpair, jt: "pair"})
	for _, nr := range []uint32{arch.ptrace, arch.uringSetup, arch.uringEnter, arch.uringRegister} {
		p = append(p, insn{code: bpfJeqK, k: nr, jt: "eperm"})
	}
	names = append(names, "eperm: ptrace", "eperm: io_uring_setup, io_uring_enter, io_uring_register")
	guarded := o.net == netTCPOnly || o.net == netTCPPorts
	if guarded {
		// TCP Fast Open connects inside sendto/sendmsg/sendmmsg, where Landlock's connect
		// hook never looks, and listen() without bind() auto-binds a port its bind hook
		// never sees. So under --net-allow and --net-tcp both are refused here.
		p = append(p,
			insn{code: bpfJeqK, k: arch.sendto, jt: "flags3"},
			insn{code: bpfJeqK, k: arch.sendmmsg, jt: "flags3"},
			insn{code: bpfJeqK, k: arch.sendmsg, jt: "flags2"})
		names = append(names, "eperm: sendto, sendmsg, sendmmsg with MSG_FASTOPEN (a connect Landlock does not see)")
		if !o.listen {
			p = append(p,
				insn{code: bpfJeqK, k: arch.listen, jt: "eperm"},
				insn{code: bpfJeqK, k: arch.accept, jt: "eperm"},
				insn{code: bpfJeqK, k: arch.accept4, jt: "eperm"})
			names = append(names, "eperm: listen, accept, accept4 on every socket, unix ones included (listen auto-binds a port Landlock does not see)")
		}
	}
	if o.net == netTCPOnly {
		// Under --net-allow the command lives in the relay's user and network namespace (netns.go) and makes or
		// enters no other: the AppArmor profile a restricted Ubuntu needs for the relay is the command's too, and
		// would give it every capability in a nested user namespace. clone3's flags are behind a pointer the
		// filter cannot read: ENOSYS, and glibc and Go fall back to clone, whose flags it can.
		p = append(p,
			insn{code: bpfJeqK, k: arch.unshare, jt: "nsflags"},
			insn{code: bpfJeqK, k: arch.clone, jt: "nsflags"},
			insn{code: bpfJeqK, k: arch.setns, jt: "eperm"},
			insn{code: bpfJeqK, k: arch.clone3, jt: "enosys"})
		names = append(names, "eperm: unshare and clone with a namespace flag, and setns (no namespace but the relay's)",
			"enosys: clone3 (its flags cannot be read; libc falls back to clone)")
	}
	p = append(p, insn{code: bpfJmpJA, jt: "allow"})
	if o.net == netTCPOnly {
		p = append(p,
			insn{label: "nsflags", code: bpfLdWAbs, k: offArg0},
			insn{code: bpfAndK, k: cloneNewMask},
			insn{code: bpfJeqK, k: 0, jt: "allow", jf: "eperm"})
	}
	if guarded {
		p = append(p,
			insn{label: "flags3", code: bpfLdWAbs, k: offArg3},
			insn{code: bpfJmpJA, jt: "fastopen"},
			insn{label: "flags2", code: bpfLdWAbs, k: offArg2},
			insn{label: "fastopen", code: bpfAndK, k: msgFastopen},
			insn{code: bpfJeqK, k: 0, jt: "allow", jf: "eperm"})
	}
	names = append(names, "eperm: socket(AF_UNIX)")
	p = append(p,
		insn{label: "socket", code: bpfLdWAbs, k: offArg0},
		insn{code: bpfJeqK, k: afUnix, jt: "eperm"})
	switch o.net {
	case netOpen, netTCPPorts:
		p = append(p, insn{code: bpfJmpJA, jt: "allow"})
	case netClosed:
		p = append(p,
			insn{code: bpfJeqK, k: afNetlink, jt: "netlink"},
			insn{code: bpfJmpJA, jt: "eperm"})
		names = append(names, "eperm: socket of every family but AF_UNIX and AF_NETLINK (no TCP, UDP, raw or packet socket)")
	case netTCPOnly:
		p = append(p,
			insn{code: bpfJeqK, k: afNetlink, jt: "netlink"},
			insn{code: bpfJeqK, k: afInet, jt: "inet"},
			insn{code: bpfJeqK, k: afInet6, jt: "inet", jf: "eperm"},
			insn{label: "inet", code: bpfLdWAbs, k: offArg1},
			insn{code: bpfAndK, k: sockTypeMsk},
			insn{code: bpfJeqK, k: sockStream, jf: "eperm"},
			insn{code: bpfLdWAbs, k: offArg2},
			insn{code: bpfJeqK, k: 0, jt: "allow"},
			insn{code: bpfJeqK, k: ipprotoTCP, jt: "allow", jf: "eperm"})
		names = append(names,
			"eperm: socket(AF_INET or AF_INET6) unless SOCK_STREAM with protocol 0 or IPPROTO_TCP (no UDP, raw, ICMP, SCTP or MPTCP)",
			"eperm: socket of every other family but AF_UNIX and AF_NETLINK (no packet socket)")
	}
	if o.net == netClosed || o.net == netTCPOnly {
		p = append(p,
			insn{label: "netlink", code: bpfLdWAbs, k: offArg2},
			insn{code: bpfJeqK, k: netlinkRoute, jt: "allow", jf: "eperm"})
		names = append(names, "eperm: socket(AF_NETLINK) unless NETLINK_ROUTE (no sock_diag, which lists other processes' connections)")
	}
	pairNotUnix := "allow"
	if o.net == netClosed || o.net == netTCPOnly {
		pairNotUnix = "eperm"
		names = append(names, "eperm: socketpair of any family but AF_UNIX")
	}
	p = append(p,
		insn{label: "pair", code: bpfLdWAbs, k: offArg0},
		insn{code: bpfJeqK, k: afUnix, jf: pairNotUnix},
		insn{code: bpfLdWAbs, k: offArg1},
		insn{code: bpfAndK, k: sockTypeMsk},
		insn{code: bpfJeqK, k: sockStream, jt: "allow", jf: "eperm"})
	names = append(names, "eperm: socketpair(AF_UNIX) unless SOCK_STREAM", "allow: everything else")
	return assemble(append(p,
		insn{label: "allow", code: bpfRetK, k: secRetAllow},
		insn{label: "eperm", code: bpfRetK, k: secRetErrnoEPERM},
		insn{label: "enosys", code: bpfRetK, k: secRetErrnoNOSYS},
		insn{label: "kill", code: bpfRetK, k: secRetKill})), names
}
