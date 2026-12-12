#include "sandbox.hpp"

#include <algorithm>

namespace sandbox {

const std::vector<std::string>& linux_read_roots() {
    static const std::vector<std::string> kRoots = {
        "/usr", "/bin", "/sbin", "/lib", "/lib64", "/etc", "/run/systemd/resolve", "/proc",
    };
    return kRoots;
}

const std::vector<std::string>& linux_read_files() {
    static const std::vector<std::string> kFiles = {
        "/dev/zero", "/dev/full", "/dev/random", "/dev/urandom",
    };
    return kFiles;
}

const std::vector<std::string>& linux_write_files() {
    static const std::vector<std::string> kFiles = {
        "/dev/null", "/dev/tty",
    };
    return kFiles;
}

const std::vector<std::string>& linux_write_dirs() {
    static const std::vector<std::string> kDirs = {
        "/dev/shm",
    };
    return kDirs;
}

std::uint64_t handled_fs(int abi) {
    std::uint64_t fs = kFsExecute | kFsWriteFile | kFsReadFile | kFsReadDir | kFsMakeAll;
    if (abi >= 2) fs |= kFsRefer;
    if (abi >= 3) fs |= kFsTruncate;
    if (abi >= 5) fs |= kFsIoctlDev;
    return fs;
}

std::uint64_t file_mask(int abi) {
    return (kFsExecute | kFsReadFile | kFsWriteFile | kFsTruncate | kFsIoctlDev) & handled_fs(abi);
}

Ruleset build_ruleset(const Wall& w, int abi, const std::string& resolver_dir) {
    Ruleset rs;
    rs.fs = handled_fs(abi);
    if (abi >= 4 && w.net_deny) {
        rs.net = kNetBindTCP | kNetConnectTCP;
        rs.connect_ports = w.net_ports;
    }
    if (abi >= 6) {
        rs.scope = kScopeAbstractUnix | kScopeSignal;
    }
    std::vector<std::string> roots = linux_read_roots();
    if (!resolver_dir.empty() && std::find(roots.begin(), roots.end(), resolver_dir) == roots.end()) {
        roots.push_back(resolver_dir);
    }
    for (const auto& r : roots) {
        rs.rules.push_back(Rule{r, kReadMask, false});
    }
    for (const auto& f : linux_read_files()) {
        rs.rules.push_back(Rule{f, kFsReadFile, false});
    }
    const std::uint64_t fmask = file_mask(abi);
    for (const auto& f : linux_write_files()) {
        rs.rules.push_back(Rule{f, fmask, false});
    }
    for (const auto& d : linux_write_dirs()) {
        rs.rules.push_back(Rule{d, rs.fs & ~kFsReadDir, false});
    }
    for (const auto& r : w.reads) {
        rs.rules.push_back(Rule{r, kReadMask, true});
    }
    for (const auto& d : w.writes) {
        rs.rules.push_back(Rule{d, rs.fs, true});
    }
    return rs;
}

std::optional<LinuxPlan> plan_linux(const Wall& w, const LinuxHost& h, std::vector<Refusal>& bad) {
    if (!h.landlock) {
        bad.push_back(refuse("no_sandbox",
                             "this kernel has no landlock; this tool does not run a command it cannot contain"));
        return std::nullopt;
    }
    const int used = std::min(h.abi, kMaxABI);
    if (h.abi < kMinABI) {
        bad.push_back(refuse("abi_too_old",
                             "the wall needs landlock abi " + std::to_string(kMinABI) +
                                 " (kernel 6.12) to keep the command's signals inside it, and this kernel reports abi " +
                                 std::to_string(h.abi) + "; this tool does not run a command it cannot contain"));
    }
    if (w.net_deny && used < 4) {
        bad.push_back(refuse("net_unenforceable",
                             "--net-deny needs landlock abi 4 (kernel 6.7) and this kernel reports abi " +
                                 std::to_string(h.abi)));
    }
    if (w.net_deny && !h.seccomp) {
        bad.push_back(refuse("net_unenforceable",
                             "net-deny needs seccomp on this kernel: landlock fences TCP only, and without the seccomp filter UDP and raw sockets would stay open"));
    }
    if (!h.seccomp) {
        bad.push_back(refuse("no_seccomp",
                             "this kernel has no seccomp filter mode, so the same-uid unix-socket escape cannot be closed; this tool does not run a command it cannot contain"));
    }
    if (!bad.empty()) {
        return std::nullopt;
    }
    LinuxPlan p;
    p.abi = used;
    p.rs = build_ruleset(w, used, h.resolver_dir);
    p.filter = filter_opts_of(w);
    return p;
}

std::string resolver_dir_of(const std::string& conf) {
    auto resolved = eval_symlinks(conf);
    if (!resolved) return "";
    const std::size_t slash = resolved->rfind('/');
    if (slash == std::string::npos || slash == 0) return "";
    const std::string dir = resolved->substr(0, slash);
    if (dir == "/" || dir == ".") return "";
    return dir;
}

}  // namespace sandbox
