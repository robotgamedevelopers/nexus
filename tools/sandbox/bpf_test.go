package main

import (
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// data is the seccomp_data the interpreter evaluates against.
type data struct{ arch, nr, arg0, arg1, arg2, arg3 uint32 }

// verdict interprets the classic-BPF program the way the kernel does, for the opcodes
// the program uses, and returns its return value. A jump out of range or an unknown
// opcode fails the test: the kernel would reject that program.
func verdict(t *testing.T, p []sockFilter, d data) uint32 {
	t.Helper()
	field := map[uint32]uint32{offArch: d.arch, offNr: d.nr, offArg0: d.arg0, offArg1: d.arg1, offArg2: d.arg2, offArg3: d.arg3}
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
	sysGetpid     = 39 // amd64; on arm64 172. Only "not a filtered number" matters.
)

var (
	allOpts   = []filterOpts{{}, {net: netClosed}, {net: netTCPOnly}, {noSSH: true}}
	optsNames = []string{"default", "--net-deny", "--net-allow", "--no-ssh"}
)

const (
	A = secRetAllow
	E = secRetErrnoEPERM
	K = secRetKill
)

// TestSeccompFilter runs every rule through the interpreter, for each architecture's
// numbers and each set of flags. The want column is, in allOpts order: default,
// --net-deny, --net-allow, --no-ssh.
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
			want [4]uint32
		}{
			{"wrong arch", data{arch: arch.audit ^ 1, nr: sysGetpid}, [4]uint32{K, K, K, K}},
			{"x32 nr", data{arch: arch.audit, nr: x32Bit | arch.socket, arg0: afInet}, [4]uint32{K, K, K, K}},
			{"getpid", data{arch: arch.audit, nr: sysGetpid}, [4]uint32{A, A, A, A}},
			{"ptrace", data{arch: arch.audit, nr: arch.ptrace}, [4]uint32{E, E, E, E}},
			{"io_uring_setup", data{arch: arch.audit, nr: arch.uringSetup}, [4]uint32{E, E, E, E}},
			{"io_uring_enter", data{arch: arch.audit, nr: arch.uringEnter}, [4]uint32{E, E, E, E}},
			{"io_uring_register", data{arch: arch.audit, nr: arch.uringRegister}, [4]uint32{E, E, E, E}},

			{"socket unix stream", sock(afUnix, sockStream, 0), [4]uint32{E, E, E, E}},
			{"socket unix dgram", sock(afUnix, sockDgram, 0), [4]uint32{E, E, E, E}},
			{"socket netlink", sock(afNetlink, sockRaw|sockCloexec, 0), [4]uint32{A, A, A, A}},

			{"socket inet tcp", sock(afInet, sockStream, 0), [4]uint32{A, E, A, A}},
			{"socket inet tcp explicit", sock(afInet, sockStream|sockNonblock|sockCloexec, ipprotoTCP), [4]uint32{A, E, A, A}},
			{"socket inet6 tcp", sock(afInet6, sockStream|sockCloexec, 0), [4]uint32{A, E, A, A}},
			{"socket inet udp", sock(afInet, sockDgram, 0), [4]uint32{A, E, E, A}},
			{"socket inet6 udp", sock(afInet6, sockDgram|sockNonblock, ipprotoUDP), [4]uint32{A, E, E, A}},
			{"socket inet icmp ping", sock(afInet, sockDgram, ipprotoICMP), [4]uint32{A, E, E, A}},
			{"socket inet raw", sock(afInet, sockRaw, ipprotoUDP), [4]uint32{A, E, E, A}},
			{"socket inet sctp stream", sock(afInet, sockStream, ipprotoSCTP), [4]uint32{A, E, E, A}},
			{"socket inet sctp seqpacket", sock(afInet6, sockSeqpacket, ipprotoSCTP), [4]uint32{A, E, E, A}},
			{"socket inet mptcp", sock(afInet, sockStream, ipprotoMPTCP), [4]uint32{A, E, E, E}},
			{"socket inet6 mptcp", sock(afInet6, sockStream|sockCloexec, ipprotoMPTCP), [4]uint32{A, E, E, E}},
			{"socket packet", sock(afPacket, sockRaw, 0x0300), [4]uint32{A, E, E, A}},
			{"socket smc", sock(afSMC, sockStream, 0), [4]uint32{A, E, E, A}},
			{"socket vsock", sock(afVsock, sockStream, 0), [4]uint32{A, E, E, A}},
			{"socket alg", sock(afAlg, 5, 0), [4]uint32{A, E, E, A}},

			{"socket netlink sock_diag", sock(afNetlink, sockRaw, 4), [4]uint32{A, E, E, A}},
			{"socket netlink uevent", sock(afNetlink, sockDgram, 15), [4]uint32{A, E, E, A}},

			{"sendto", data{arch: arch.audit, nr: arch.sendto, arg3: 0x40}, [4]uint32{A, A, A, A}},
			{"sendto fastopen", data{arch: arch.audit, nr: arch.sendto, arg3: msgFastopen | 0x40}, [4]uint32{A, A, E, E}},
			{"sendto fastopen in arg2 only", data{arch: arch.audit, nr: arch.sendto, arg2: msgFastopen}, [4]uint32{A, A, A, A}},
			{"sendmsg", data{arch: arch.audit, nr: arch.sendmsg, arg2: 0x4000}, [4]uint32{A, A, A, A}},
			{"sendmsg fastopen", data{arch: arch.audit, nr: arch.sendmsg, arg2: msgFastopen}, [4]uint32{A, A, E, E}},
			{"sendmmsg fastopen", data{arch: arch.audit, nr: arch.sendmmsg, arg3: msgFastopen}, [4]uint32{A, A, E, E}},
			{"sendmmsg", data{arch: arch.audit, nr: arch.sendmmsg, arg2: msgFastopen}, [4]uint32{A, A, A, A}},
			{"listen", data{arch: arch.audit, nr: arch.listen}, [4]uint32{A, A, E, A}},
			{"accept", data{arch: arch.audit, nr: arch.accept}, [4]uint32{A, A, E, A}},
			{"accept4", data{arch: arch.audit, nr: arch.accept4}, [4]uint32{A, A, E, A}},

			{"pair unix stream", pair(afUnix, sockStream|sockCloexec), [4]uint32{A, A, A, A}},
			{"pair unix seqpacket", pair(afUnix, sockSeqpacket|sockNonblock), [4]uint32{E, E, E, E}},
			{"pair unix dgram", pair(afUnix, sockDgram), [4]uint32{E, E, E, E}},
			{"pair inet", pair(afInet, sockStream), [4]uint32{A, E, E, A}},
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
	assert.Equal(t, []string{"kill: another architecture's syscall (i386, x32 compat)", "kill: an x32 syscall number",
		"eperm: ptrace", "eperm: io_uring_setup, io_uring_enter, io_uring_register", "eperm: socket(AF_UNIX)",
		"eperm: socketpair(AF_UNIX) unless SOCK_STREAM", "allow: everything else"}, open, "AF_UNIX is refused under every set of flags")
	_, closed := buildFilter(archTable["amd64"], filterOpts{net: netClosed})
	assert.Contains(t, closed, "eperm: socket(AF_UNIX)")
	assert.Contains(t, closed, "eperm: socket of every family but AF_UNIX and AF_NETLINK (no TCP, UDP, raw or packet socket)")
	assert.Contains(t, closed, "eperm: socketpair of any family but AF_UNIX")
	assert.Contains(t, closed, "eperm: socketpair(AF_UNIX) unless SOCK_STREAM")
	_, tcp := buildFilter(archTable["arm64"], filterOpts{net: netTCPOnly})
	assert.Contains(t, tcp, "eperm: socket(AF_INET or AF_INET6) unless SOCK_STREAM with protocol 0 or IPPROTO_TCP (no UDP, raw, ICMP, SCTP or MPTCP)")
	_, noSSH := buildFilter(archTable["amd64"], filterOpts{noSSH: true})
	assert.Contains(t, noSSH, "eperm: sendto, sendmsg, sendmmsg with MSG_FASTOPEN (a connect to port 22 Landlock does not see)")
	assert.Contains(t, noSSH, "eperm: socket(AF_INET or AF_INET6, IPPROTO_MPTCP) (a connect to port 22 Landlock does not see)")
}

func TestFilterOptsOf(t *testing.T) {
	t.Parallel()
	assert.Equal(t, filterOpts{}, filterOptsOf(&wall{}))
	assert.Equal(t, filterOpts{net: netClosed}, filterOptsOf(&wall{netDeny: true}))
	assert.Equal(t, filterOpts{net: netTCPOnly}, filterOptsOf(&wall{netDeny: true, netPorts: []uint16{8080}}))
	assert.Equal(t, filterOpts{noSSH: true}, filterOptsOf(&wall{noSSH: true}), "--no-ssh on an open network")
	assert.Equal(t, filterOpts{net: netClosed}, filterOptsOf(&wall{noSSH: true, netDeny: true}), "--net-deny closes port 22 already")
}

func TestAssembleRefusesABadJump(t *testing.T) {
	t.Parallel()
	assert.Panics(t, func() { assemble([]insn{{code: bpfJmpJA, jt: "nowhere"}}) })
	assert.Panics(t, func() { assemble([]insn{{label: "back", code: bpfRetK}, {code: bpfJmpJA, jt: "back"}}) })
}
