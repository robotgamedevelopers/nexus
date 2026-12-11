#include "sandbox.hpp"

#include <map>
#include <stdexcept>

namespace sandbox {

namespace {

const ArchNums kAmd64 = {
    0xc000003eU, 41, 53, 101, 425, 426, 427, 44, 46, 307, 50, 43, 288,
};

const ArchNums kArm64 = {
    0xc00000b7U, 198, 199, 117, 425, 426, 427, 206, 211, 269, 201, 202, 242,
};

}  // namespace

const ArchNums* find_arch(const std::string& arch) {
    if (arch == "amd64") return &kAmd64;
    if (arch == "arm64") return &kArm64;
    return nullptr;
}

std::vector<std::string> known_arches() {
    return {"amd64", "arm64"};
}

FilterOpts filter_opts_of(const Wall& w) {
    FilterOpts o;
    if (w.net_deny && !w.net_ports.empty()) {
        o.net = NetRule::TCPOnly;
    } else if (w.net_deny) {
        o.net = NetRule::Closed;
    }
    return o;
}

std::vector<SockFilter> assemble(const std::vector<Insn>& src) {
    std::map<std::string, std::size_t> at;
    for (std::size_t i = 0; i < src.size(); ++i) {
        if (!src[i].label.empty()) {
            at[src[i].label] = i;
        }
    }
    auto off = [&](std::size_t i, const std::string& label) -> std::uint8_t {
        if (label.empty()) return 0;
        const auto it = at.find(label);
        if (it == at.end() || it->second <= i || (it->second - i - 1) > 255) {
            throw std::runtime_error("seccomp: bad jump to " + label);
        }
        return static_cast<std::uint8_t>(it->second - i - 1);
    };
    std::vector<SockFilter> out(src.size());
    for (std::size_t i = 0; i < src.size(); ++i) {
        const Insn& in = src[i];
        if (in.code == kBpfJmpJA) {
            out[i] = SockFilter{in.code, 0, 0, static_cast<std::uint32_t>(off(i, in.jt))};
        } else {
            out[i] = SockFilter{in.code, off(i, in.jt), off(i, in.jf), in.k};
        }
    }
    return out;
}

std::vector<SockFilter> build_filter(const ArchNums& arch, FilterOpts opts, std::vector<std::string>* names) {
    std::vector<std::string> local_names;
    std::vector<std::string>& out_names = names ? *names : local_names;
    out_names.clear();

    std::vector<Insn> p = {
        {"", kBpfLdWAbs, kOffArch, "", ""},
        {"", kBpfJeqK, arch.audit, "", "kill"},
        {"", kBpfLdWAbs, kOffNr, "", ""},
        {"", kBpfJgeK, kX32Bit, "kill", ""},
    };
    out_names.push_back("kill: another architecture's syscall (i386, x32 compat)");
    out_names.push_back("kill: an x32 syscall number");

    p.push_back({"", kBpfJeqK, arch.socket, "socket", ""});
    p.push_back({"", kBpfJeqK, arch.socketpair, "pair", ""});
    for (std::uint32_t nr : {arch.ptrace, arch.uring_setup, arch.uring_enter, arch.uring_register}) {
        p.push_back({"", kBpfJeqK, nr, "eperm", ""});
    }
    out_names.push_back("eperm: ptrace");
    out_names.push_back("eperm: io_uring_setup, io_uring_enter, io_uring_register");

    if (opts.net == NetRule::TCPOnly) {
        p.push_back({"", kBpfJeqK, arch.sendto, "flags3", ""});
        p.push_back({"", kBpfJeqK, arch.sendmmsg, "flags3", ""});
        p.push_back({"", kBpfJeqK, arch.sendmsg, "flags2", ""});
        p.push_back({"", kBpfJeqK, arch.listen, "eperm", ""});
        p.push_back({"", kBpfJeqK, arch.accept, "eperm", ""});
        p.push_back({"", kBpfJeqK, arch.accept4, "eperm", ""});
        out_names.push_back("eperm: sendto, sendmsg, sendmmsg with MSG_FASTOPEN (a connect Landlock does not see)");
        out_names.push_back("eperm: listen, accept, accept4 on every socket, unix ones included (listen auto-binds a port Landlock does not see)");
    }
    p.push_back({"", kBpfJmpJA, 0, "allow", ""});

    if (opts.net == NetRule::TCPOnly) {
        p.push_back({"flags3", kBpfLdWAbs, kOffArg3, "", ""});
        p.push_back({"", kBpfJmpJA, 0, "fastopen", ""});
        p.push_back({"flags2", kBpfLdWAbs, kOffArg2, "", ""});
        p.push_back({"fastopen", kBpfAndK, kMsgFastopen, "", ""});
        p.push_back({"", kBpfJeqK, 0, "allow", "eperm"});
    }

    out_names.push_back("eperm: socket(AF_UNIX)");
    p.push_back({"socket", kBpfLdWAbs, kOffArg0, "", ""});
    p.push_back({"", kBpfJeqK, kAfUnix, "eperm", ""});

    switch (opts.net) {
        case NetRule::Open:
            p.push_back({"", kBpfJmpJA, 0, "allow", ""});
            break;
        case NetRule::Closed:
            p.push_back({"", kBpfJeqK, kAfNetlink, "netlink", ""});
            p.push_back({"", kBpfJmpJA, 0, "eperm", ""});
            out_names.push_back("eperm: socket of every family but AF_UNIX and AF_NETLINK (no TCP, UDP, raw or packet socket)");
            break;
        case NetRule::TCPOnly:
            p.push_back({"", kBpfJeqK, kAfNetlink, "netlink", ""});
            p.push_back({"", kBpfJeqK, kAfInet, "inet", ""});
            p.push_back({"", kBpfJeqK, kAfInet6, "inet", "eperm"});
            p.push_back({"inet", kBpfLdWAbs, kOffArg1, "", ""});
            p.push_back({"", kBpfAndK, kSockTypeMask, "", ""});
            p.push_back({"", kBpfJeqK, kSockStream, "", "eperm"});
            p.push_back({"", kBpfLdWAbs, kOffArg2, "", ""});
            p.push_back({"", kBpfJeqK, 0, "allow", ""});
            p.push_back({"", kBpfJeqK, kIpprotoTCP, "allow", "eperm"});
            out_names.push_back("eperm: socket(AF_INET or AF_INET6) unless SOCK_STREAM with protocol 0 or IPPROTO_TCP (no UDP, raw, ICMP, SCTP or MPTCP)");
            out_names.push_back("eperm: socket of every other family but AF_UNIX and AF_NETLINK (no packet socket)");
            break;
    }

    if (opts.net != NetRule::Open) {
        p.push_back({"netlink", kBpfLdWAbs, kOffArg2, "", ""});
        p.push_back({"", kBpfJeqK, kNetlinkRoute, "allow", "eperm"});
        out_names.push_back("eperm: socket(AF_NETLINK) unless NETLINK_ROUTE (no sock_diag, which lists other processes' connections)");
    }

    std::string pair_not_unix = "allow";
    if (opts.net != NetRule::Open) {
        pair_not_unix = "eperm";
        out_names.push_back("eperm: socketpair of any family but AF_UNIX");
    }
    p.push_back({"pair", kBpfLdWAbs, kOffArg0, "", ""});
    p.push_back({"", kBpfJeqK, kAfUnix, "", pair_not_unix});
    p.push_back({"", kBpfLdWAbs, kOffArg1, "", ""});
    p.push_back({"", kBpfAndK, kSockTypeMask, "", ""});
    p.push_back({"", kBpfJeqK, kSockStream, "allow", "eperm"});

    out_names.push_back("eperm: socketpair(AF_UNIX) unless SOCK_STREAM");
    out_names.push_back("allow: everything else");

    p.push_back({"allow", kBpfRetK, kSecRetAllow, "", ""});
    p.push_back({"eperm", kBpfRetK, kSecRetErrnoEPERM, "", ""});
    p.push_back({"kill", kBpfRetK, kSecRetKill, "", ""});
    return assemble(p);
}

}  // namespace sandbox
