package main

import (
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// data is the seccomp_data the interpreter evaluates against.
type data struct{ arch, nr, arg0, arg1, arg2, arg3, arg4 uint32 }

// verdict interprets the classic-BPF program the way the kernel does, for the opcodes
// the program uses, and returns its return value. A jump out of range or an unknown
// opcode fails the test: the kernel would reject that program.
func verdict(t *testing.T, p []sockFilter, d data) uint32 {
	t.Helper()
	field := map[uint32]uint32{offArch: d.arch, offNr: d.nr, offArg0: d.arg0, offArg1: d.arg1, offArg2: d.arg2, offArg3: d.arg3, offArg4: d.arg4}
	var a uint32
	for pc := 0; pc < len(p); {
		in := p[pc]
		next := pc + 1
		switch in.Code {
		case bpfLdWAbs:
			v, ok := field[in.K]
			require.True(t, ok, "load of an unknown offset %d at %d", in.K, pc)
			a = v
		case bpfAndK:
			a &= in.K
		case bpfJeqK, bpfJgeK:
			hit := a == in.K
			if in.Code == bpfJgeK {
				hit = a >= in.K
			}
			if hit {
				next += int(in.Jt)
			} else {
				next += int(in.Jf)
			}
		case bpfJmpJA:
			next += int(in.K)
		case bpfRetK:
			return in.K
		default:
			t.Fatalf("unknown opcode %#x at %d", in.Code, pc)
		}
		require.Less(t, next, len(p), "jump out of range at %d", pc)
		pc = next
	}
	t.Fatal("ran off the end of the program")
	return 0
}

// Linux socket constants the cases use beyond bpf.go's.
const (
	sockDgram     = 2
	sockRaw       = 3
	sockSeqpacket = 5
	sockNonblock  = 0x800
	sockCloexec   = 0x80000
	afPacket      = 17
	afAlg         = 38
	afVsock       = 40
	afSMC         = 43
	ipprotoICMP   = 1
	ipprotoUDP    = 17
	ipprotoSCTP   = 132
	ipprotoMPTCP  = 262
	sysGetpid     = 39 // amd64; on arm64 172. Only "not a filtered number" matters.
)

var (
	allOpts   = []filterOpts{{}, {net: netClosed}, {net: netTCPOnly}}
	optsNames = []string{"default", "--net-deny", "--net-allow"}
)

const (
	A = secRetAllow
	E = secRetErrnoEPERM
	K = secRetKill
)

// TestSeccompFilter runs every rule through the interpreter, for each architecture's
// numbers and each set of flags. The want column is, in allOpts order: default,
// --net-deny, --net-allow.
func TestSeccompFilter(t *testing.T) {
	t.Parallel()
	for goarch, arch := range archTable {
		progs := make([][]sockFilter, len(allOpts))
		for i, o := range allOpts {
			progs[i], _ = buildFilter(arch, o)
		}
		sock := func(fam, typ, proto uint32) data {
			return data{arch: arch.audit, nr: arch.socket, arg0: fam, arg1: typ, arg2: proto}
		}
		pair := func(fam, typ uint32) data { return data{arch: arch.audit, nr: arch.socketpair, arg0: fam, arg1: typ} }
		for _, c := range []struct {
			name string
			d    data
			want [3]uint32
		}{
			{"wrong arch", data{arch: arch.audit ^ 1, nr: sysGetpid}, [3]uint32{K, K, K}},
			{"x32 nr", data{arch: arch.audit, nr: x32Bit | arch.socket, arg0: afInet}, [3]uint32{K, K, K}},
			{"getpid", data{arch: arch.audit, nr: sysGetpid}, [3]uint32{A, A, A}},
			{"ptrace", data{arch: arch.audit, nr: arch.ptrace}, [3]uint32{E, E, E}},
			{"io_uring_setup", data{arch: arch.audit, nr: arch.uringSetup}, [3]uint32{E, E, E}},
			{"io_uring_enter", data{arch: arch.audit, nr: arch.uringEnter}, [3]uint32{E, E, E}},
			{"io_uring_register", data{arch: arch.audit, nr: arch.uringRegister}, [3]uint32{E, E, E}},

			{"socket unix stream", sock(afUnix, sockStream, 0), [3]uint32{E, E, E}},
			{"socket unix dgram", sock(afUnix, sockDgram, 0), [3]uint32{E, E, E}},
			{"socket netlink", sock(afNetlink, sockRaw|sockCloexec, 0), [3]uint32{A, A, A}},

			{"socket inet tcp", sock(afInet, sockStream, 0), [3]uint32{A, E, A}},
			{"socket inet tcp explicit", sock(afInet, sockStream|sockNonblock|sockCloexec, ipprotoTCP), [3]uint32{A, E, A}},
			{"socket inet6 tcp", sock(afInet6, sockStream|sockCloexec, 0), [3]uint32{A, E, A}},
			{"socket inet udp", sock(afInet, sockDgram, 0), [3]uint32{A, E, E}},
			{"socket inet6 udp", sock(afInet6, sockDgram|sockNonblock, ipprotoUDP), [3]uint32{A, E, E}},
			{"socket inet icmp ping", sock(afInet, sockDgram, ipprotoICMP), [3]uint32{A, E, E}},
			{"socket inet raw", sock(afInet, sockRaw, ipprotoUDP), [3]uint32{A, E, E}},
			{"socket inet sctp stream", sock(afInet, sockStream, ipprotoSCTP), [3]uint32{A, E, E}},
			{"socket inet sctp seqpacket", sock(afInet6, sockSeqpacket, ipprotoSCTP), [3]uint32{A, E, E}},
			{"socket inet mptcp", sock(afInet, sockStream, ipprotoMPTCP), [3]uint32{A, E, E}},
			{"socket packet", sock(afPacket, sockRaw, 0x0300), [3]uint32{A, E, E}},
			{"socket smc", sock(afSMC, sockStream, 0), [3]uint32{A, E, E}},
			{"socket vsock", sock(afVsock, sockStream, 0), [3]uint32{A, E, E}},
			{"socket alg", sock(afAlg, 5, 0), [3]uint32{A, E, E}},

			{"socket netlink sock_diag", sock(afNetlink, sockRaw, 4), [3]uint32{A, E, E}},
			{"socket netlink uevent", sock(afNetlink, sockDgram, 15), [3]uint32{A, E, E}},

			{"sendto", data{arch: arch.audit, nr: arch.sendto, arg3: 0x40}, [3]uint32{A, A, A}},
			{"sendto fastopen", data{arch: arch.audit, nr: arch.sendto, arg3: msgFastopen | 0x40}, [3]uint32{A, A, E}},
			{"sendto fastopen in arg2 only", data{arch: arch.audit, nr: arch.sendto, arg2: msgFastopen}, [3]uint32{A, A, A}},
			{"sendmsg", data{arch: arch.audit, nr: arch.sendmsg, arg2: 0x4000}, [3]uint32{A, A, A}},
			{"sendmsg fastopen", data{arch: arch.audit, nr: arch.sendmsg, arg2: msgFastopen}, [3]uint32{A, A, E}},
			{"sendmmsg fastopen", data{arch: arch.audit, nr: arch.sendmmsg, arg3: msgFastopen}, [3]uint32{A, A, E}},
			{"sendmmsg", data{arch: arch.audit, nr: arch.sendmmsg, arg2: msgFastopen}, [3]uint32{A, A, A}},
			{"listen", data{arch: arch.audit, nr: arch.listen}, [3]uint32{A, A, E}},
			{"accept", data{arch: arch.audit, nr: arch.accept}, [3]uint32{A, A, E}},
			{"accept4", data{arch: arch.audit, nr: arch.accept4}, [3]uint32{A, A, E}},

			{"pair unix stream", pair(afUnix, sockStream|sockCloexec), [3]uint32{A, A, A}},
			{"pair unix seqpacket", pair(afUnix, sockSeqpacket|sockNonblock), [3]uint32{E, E, E}},
			{"pair unix dgram", pair(afUnix, sockDgram), [3]uint32{E, E, E}},
			{"pair inet", pair(afInet, sockStream), [3]uint32{A, E, E}},
		} {
			for i := range allOpts {
				assert.Equal(t, c.want[i], verdict(t, progs[i], c.d), "%s %s under %s", goarch, c.name, optsNames[i])
			}
		}
	}
}

// TestFilterNames: every rule the program holds is named, in the order it applies.
func TestFilterNames(t *testing.T) {
	t.Parallel()
	_, open := buildFilter(archTable["amd64"], filterOpts{})
	assert.Equal(t, []string{
		"kill: another architecture's syscall (i386, x32 compat)",
		"kill: an x32 syscall number",
		"eperm: ptrace",
		"eperm: io_uring_setup, io_uring_enter, io_uring_register",
		"eperm: memfd_create unless MFD_NOEXEC_SEAL without MFD_EXEC",
		"eperm: execveat with AT_EMPTY_PATH",
		"eperm: socket(AF_UNIX)",
		"eperm: socketpair(AF_UNIX) unless SOCK_STREAM",
		"allow: everything else",
	}, open, "AF_UNIX is refused under every set of flags")
	_, closed := buildFilter(archTable["amd64"], filterOpts{net: netClosed})
	assert.Contains(t, closed, "eperm: socket(AF_UNIX)")
	assert.Contains(t, closed, "eperm: socket of every family but AF_UNIX and AF_NETLINK (no TCP, UDP, raw or packet socket)")
	assert.Contains(t, closed, "eperm: socketpair of any family but AF_UNIX")
	assert.Contains(t, closed, "eperm: socketpair(AF_UNIX) unless SOCK_STREAM")
	_, tcp := buildFilter(archTable["arm64"], filterOpts{net: netTCPOnly})
	assert.Contains(t, tcp, "eperm: socket(AF_INET or AF_INET6) unless SOCK_STREAM with protocol 0 or IPPROTO_TCP (no UDP, raw, ICMP, SCTP or MPTCP)")
}

func TestFilterOptsOf(t *testing.T) {
	t.Parallel()
	assert.Equal(t, filterOpts{}, filterOptsOf(&wall{}))
	assert.Equal(t, filterOpts{net: netClosed}, filterOptsOf(&wall{netDeny: true}))
	assert.Equal(t, filterOpts{net: netTCPOnly}, filterOptsOf(&wall{netDeny: true, netPorts: []uint16{8080}}))
}

func TestAssembleRefusesABadJump(t *testing.T) {
	t.Parallel()
	assert.Panics(t, func() { assemble([]insn{{code: bpfJmpJA, jt: "nowhere"}}) })
	assert.Panics(t, func() { assemble([]insn{{label: "back", code: bpfRetK}, {code: bpfJmpJA, jt: "back"}}) })
}

// TestSeccompFilterNetTCP: --net-tcp keeps every socket kind but unix (UDP for the resolver), refuses TCP Fast Open,
// and refuses listen and accept unless --net-tcp ephemeral asked for a listener of the program's own.
func TestSeccompFilterNetTCP(t *testing.T) {
	t.Parallel()
	for goarch, arch := range archTable {
		ports, _ := buildFilter(arch, filterOpts{net: netTCPPorts})
		eph, _ := buildFilter(arch, filterOpts{net: netTCPPorts, listen: true})
		sock := func(fam, typ, proto uint32) data {
			return data{arch: arch.audit, nr: arch.socket, arg0: fam, arg1: typ, arg2: proto}
		}
		for _, c := range []struct {
			name      string
			d         data
			ports, ep uint32
		}{
			{"socket unix", sock(afUnix, sockStream, 0), E, E},
			{"socket inet tcp", sock(afInet, sockStream, 0), A, A},
			{"socket inet udp", sock(afInet, sockDgram, 0), A, A},
			{"socket inet6 udp", sock(afInet6, sockDgram, ipprotoUDP), A, A},
			{"socket netlink route", sock(afNetlink, sockRaw, 0), A, A},
			{"sendto fastopen", data{arch: arch.audit, nr: arch.sendto, arg3: msgFastopen}, E, E},
			{"sendmsg fastopen", data{arch: arch.audit, nr: arch.sendmsg, arg2: msgFastopen}, E, E},
			{"sendmsg", data{arch: arch.audit, nr: arch.sendmsg, arg2: 0x4000}, A, A},
			{"listen", data{arch: arch.audit, nr: arch.listen}, E, A},
			{"accept", data{arch: arch.audit, nr: arch.accept}, E, A},
			{"accept4", data{arch: arch.audit, nr: arch.accept4}, E, A},
			{"pair unix stream", data{arch: arch.audit, nr: arch.socketpair, arg0: afUnix, arg1: sockStream}, A, A},
			{"ptrace", data{arch: arch.audit, nr: arch.ptrace}, E, E},
		} {
			assert.Equal(t, c.ports, verdict(t, ports, c.d), "%s %s under --net-tcp", goarch, c.name)
			assert.Equal(t, c.ep, verdict(t, eph, c.d), "%s %s under --net-tcp ephemeral", goarch, c.name)
		}
	}
	assert.Equal(t, filterOpts{net: netTCPPorts}, filterOptsOf(&wall{netTCP: []uint16{443}}))
	assert.Equal(t, filterOpts{net: netTCPPorts, listen: true}, filterOptsOf(&wall{netTCP: []uint16{443}, netEphemeral: true}))
}

// TestSeccompFilterMemfdAndExecveat verifies that executable memfd_create (missing
// MFD_NOEXEC_SEAL or carrying MFD_EXEC) and execveat(AT_EMPTY_PATH) return EPERM on
// both amd64 and arm64 under every netRule mode, while sealed non-exec memfd_create
// and path-based execveat remain allowed.
func TestSeccompFilterMemfdAndExecveat(t *testing.T) {
	t.Parallel()
	const (
		testMfdNoexecSeal = 0x0008
		testMfdExec       = 0x0010
		testMfdCloexec    = 0x0001
		testAtEmptyPath   = 0x1000
	)
	nrs := map[string]struct{ memfd, execveat uint32 }{
		"amd64": {memfd: 319, execveat: 322},
		"arm64": {memfd: 279, execveat: 281},
	}
	for goarch, nr := range nrs {
		arch := archTable[goarch]
		for i, o := range allOpts {
			prog, _ := buildFilter(arch, o)
			for _, tc := range []struct {
				name string
				d    data
				want uint32
			}{
				{"memfd_create(0)", data{arch: arch.audit, nr: nr.memfd, arg1: 0}, E},
				{"memfd_create(MFD_CLOEXEC)", data{arch: arch.audit, nr: nr.memfd, arg1: testMfdCloexec}, E},
				{"memfd_create(MFD_EXEC)", data{arch: arch.audit, nr: nr.memfd, arg1: testMfdExec}, E},
				{"memfd_create(MFD_NOEXEC_SEAL|MFD_EXEC)", data{arch: arch.audit, nr: nr.memfd, arg1: testMfdNoexecSeal | testMfdExec}, E},
				{"memfd_create(MFD_NOEXEC_SEAL)", data{arch: arch.audit, nr: nr.memfd, arg1: testMfdNoexecSeal}, A},
				{"memfd_create(MFD_NOEXEC_SEAL|MFD_CLOEXEC)", data{arch: arch.audit, nr: nr.memfd, arg1: testMfdNoexecSeal | testMfdCloexec}, A},
				{"execveat(AT_EMPTY_PATH)", data{arch: arch.audit, nr: nr.execveat, arg4: testAtEmptyPath}, E},
				{"execveat(0)", data{arch: arch.audit, nr: nr.execveat, arg4: 0}, A},
			} {
				assert.Equal(t, tc.want, verdict(t, prog, tc.d), "%s %s under %s", goarch, tc.name, optsNames[i])
			}
		}
	}
}
