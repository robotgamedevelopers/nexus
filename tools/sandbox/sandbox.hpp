#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace sandbox {

struct Refusal {
    std::string reason;
    std::string text;
};

inline Refusal refuse(std::string reason, std::string text) {
    return Refusal{std::move(reason), std::move(text)};
}

// Outer wall (outer.cpp).
extern const char* const kOuterReadVariable;
extern const char* const kOuterWriteVariable;

struct OuterWall {
    std::vector<std::string> reads;
    std::vector<std::string> writes;
    std::vector<std::string> homes;

    bool holds(const std::string& resolved, const std::vector<std::string>& roots) const;
    bool floor(const std::string& root) const;
};

std::optional<std::string> env_lookup(const std::vector<std::string>& env, const std::string& name);
std::optional<OuterWall> outer_wall_of(const std::vector<std::string>& env);
std::vector<std::string> outer_env(const std::vector<std::string>& env);

// Path, string, and spec helpers (spec.cpp).
std::string clean_path(const std::string& path);
std::optional<std::string> eval_symlinks(const std::string& path);
std::string go_quote(const std::string& s);
bool split_host_port(const std::string& hp, std::string& host, std::string& port);
bool env_name_ok(const std::string& name);
bool pos_int_ok(const std::string& val);
std::string replace_newlines(std::string s);

struct Spec {
    std::vector<std::string> reads;
    std::vector<std::string> writes;
    std::vector<std::string> denies;
    std::vector<std::string> deny_sockets;
    std::vector<std::string> net_allow;
    std::vector<std::string> pass_env;
    bool net_deny = false;
    bool gpu = false;
    std::vector<std::string> argv;
    std::optional<OuterWall> outer;
};

struct Wall {
    std::vector<std::string> reads;
    std::vector<std::string> writes;
    std::vector<std::string> link_spellings;
    std::vector<std::string> denies;
    std::vector<std::string> deny_sockets;
    std::vector<std::string> opt_roots;
    bool net_deny = false;
    bool gpu = false;
    bool no_unix = false;
    std::vector<std::uint16_t> net_ports;
    std::vector<std::string> pass_env;
    std::string command;
    std::vector<std::string> argv;

    std::vector<std::string> reach(const std::string& os) const;
};

const std::vector<std::string>& system_roots(const std::string& os);
std::string bad_path(const std::string& os, const std::string& path);
bool under_any(const std::string& path, const std::vector<std::string>& roots);
std::string wall_line(const Wall& w);
std::optional<Refusal> outside_cwd(const std::string& dir, const Wall& w, const std::string& os);
std::vector<std::string> developer_dir(const std::string& link);
std::vector<std::string> passed_env(const std::vector<std::string>& env, const std::vector<std::string>& extra);
std::vector<Refusal> missing_env(const std::vector<std::string>& env, const std::vector<std::string>& names);

Spec parse_args(const std::vector<std::string>& args, std::vector<Refusal>& bad);
std::optional<Wall> build(const Spec& s, const std::string& os, std::vector<Refusal>& bad,
                          const std::vector<std::string>& env = {});
std::optional<Wall> parse_and_build(const std::vector<std::string>& args, const std::vector<std::string>& env,
                                    std::vector<std::string>& pass_env, std::vector<Refusal>& bad,
                                    const std::string& os = "");
std::string host_os();
std::string signal_text(int sig);

// Landlock ruleset planning (rules.cpp).
inline constexpr std::uint64_t kFsExecute = 1ULL << 0;
inline constexpr std::uint64_t kFsWriteFile = 1ULL << 1;
inline constexpr std::uint64_t kFsReadFile = 1ULL << 2;
inline constexpr std::uint64_t kFsReadDir = 1ULL << 3;
inline constexpr std::uint64_t kFsMakeAll = 0x1FF0ULL;
inline constexpr std::uint64_t kFsRefer = 1ULL << 13;
inline constexpr std::uint64_t kFsTruncate = 1ULL << 14;
inline constexpr std::uint64_t kFsIoctlDev = 1ULL << 15;
inline constexpr std::uint64_t kNetBindTCP = 1ULL << 0;
inline constexpr std::uint64_t kNetConnectTCP = 1ULL << 1;
inline constexpr std::uint64_t kScopeAbstractUnix = 1ULL << 0;
inline constexpr std::uint64_t kScopeSignal = 1ULL << 1;
inline constexpr std::uint64_t kReadMask = kFsExecute | kFsReadFile | kFsReadDir;
inline constexpr int kMinABI = 6;
inline constexpr int kMaxABI = 6;

const std::vector<std::string>& linux_read_roots();
const std::vector<std::string>& linux_read_files();
const std::vector<std::string>& linux_write_files();
const std::vector<std::string>& linux_write_dirs();

std::uint64_t handled_fs(int abi);
std::uint64_t file_mask(int abi);

struct Rule {
    std::string path;
    std::uint64_t mask = 0;
    bool must = false;
};

struct Ruleset {
    std::uint64_t fs = 0;
    std::uint64_t net = 0;
    std::uint64_t scope = 0;
    std::vector<Rule> rules;
    std::vector<std::uint16_t> connect_ports;
};

// Seccomp classic-BPF program (bpf.cpp).
inline constexpr std::uint32_t kSecRetKill = 0x80000000U;
inline constexpr std::uint32_t kSecRetErrnoEPERM = 0x00050000U | 1U;
inline constexpr std::uint32_t kSecRetAllow = 0x7fff0000U;
inline constexpr std::uint32_t kX32Bit = 0x40000000U;

inline constexpr std::uint16_t kBpfLdWAbs = 0x20U;
inline constexpr std::uint16_t kBpfJeqK = 0x15U;
inline constexpr std::uint16_t kBpfJgeK = 0x35U;
inline constexpr std::uint16_t kBpfJmpJA = 0x05U;
inline constexpr std::uint16_t kBpfAndK = 0x54U;
inline constexpr std::uint16_t kBpfRetK = 0x06U;

inline constexpr std::uint32_t kOffNr = 0;
inline constexpr std::uint32_t kOffArch = 4;
inline constexpr std::uint32_t kOffArg0 = 16;
inline constexpr std::uint32_t kOffArg1 = 24;
inline constexpr std::uint32_t kOffArg2 = 32;
inline constexpr std::uint32_t kOffArg3 = 40;

inline constexpr std::uint32_t kAfUnix = 1;
inline constexpr std::uint32_t kAfInet = 2;
inline constexpr std::uint32_t kAfInet6 = 10;
inline constexpr std::uint32_t kAfNetlink = 16;
inline constexpr std::uint32_t kNetlinkRoute = 0;
inline constexpr std::uint32_t kMsgFastopen = 0x20000000U;
inline constexpr std::uint32_t kSockStream = 1;
inline constexpr std::uint32_t kSockTypeMask = 0xfU;
inline constexpr std::uint32_t kIpprotoTCP = 6;

struct ArchNums {
    std::uint32_t audit = 0;
    std::uint32_t socket = 0;
    std::uint32_t socketpair = 0;
    std::uint32_t ptrace = 0;
    std::uint32_t uring_setup = 0;
    std::uint32_t uring_enter = 0;
    std::uint32_t uring_register = 0;
    std::uint32_t sendto = 0;
    std::uint32_t sendmsg = 0;
    std::uint32_t sendmmsg = 0;
    std::uint32_t listen = 0;
    std::uint32_t accept = 0;
    std::uint32_t accept4 = 0;
};

const ArchNums* find_arch(const std::string& arch);
std::vector<std::string> known_arches();

enum class NetRule { Open, Closed, TCPOnly };

struct FilterOpts {
    NetRule net = NetRule::Open;
    bool operator==(const FilterOpts& o) const { return net == o.net; }
};

FilterOpts filter_opts_of(const Wall& w);

struct Insn {
    std::string label;
    std::uint16_t code = 0;
    std::uint32_t k = 0;
    std::string jt;
    std::string jf;
};

struct SockFilter {
    std::uint16_t code = 0;
    std::uint8_t jt = 0;
    std::uint8_t jf = 0;
    std::uint32_t k = 0;
};

std::vector<SockFilter> assemble(const std::vector<Insn>& src);
std::vector<SockFilter> build_filter(const ArchNums& arch, FilterOpts opts, std::vector<std::string>* names = nullptr);

struct LinuxHost {
    bool landlock = false;
    int abi = 0;
    bool seccomp = false;
    std::string resolver_dir;
};

struct LinuxPlan {
    int abi = 0;
    Ruleset rs;
    FilterOpts filter;
};

Ruleset build_ruleset(const Wall& w, int abi, const std::string& resolver_dir);
std::optional<LinuxPlan> plan_linux(const Wall& w, const LinuxHost& h, std::vector<Refusal>& bad);
std::string resolver_dir_of(const std::string& conf);

// Darwin Seatbelt profile (profile.cpp).
const std::vector<std::string>& darwin_roots();
std::string darwin_sb_template();
std::vector<std::string> ancestors(const std::vector<std::string>& paths);
std::vector<std::string> link_literals(const std::vector<std::string>& spellings);
bool darwin_profile(const Wall& w, std::string& text, std::vector<std::string>& params, std::string& err);

// Runtime / OS backends (closefds.cpp, wall.cpp, supervise.cpp, probe.cpp).
std::string fd_dir();
bool close_inherited_fds(const std::string& dir, std::string& err);

const char* backend_name();
struct CheckResult {
    bool ok = false;
    std::string abi;
    bool net_ok = false;
    std::string note;
    std::string err;
};
CheckResult wall_check();
std::vector<Refusal> exec_wall(const Wall& w, const std::vector<std::string>& env);

#ifdef __linux__
bool still_at(int fd, const std::string& path, std::string& err);
const ArchNums* native_arch();
bool seccomp_available();
#endif

std::string self_executable(std::string& err);
int supervise(const std::vector<std::string>& args, const std::vector<std::string>& env,
              const std::function<void(const std::string&)>& write_err);
int run_child_quiet(const std::vector<std::string>& argv, const std::string& cwd,
                    const std::vector<std::string>& env);

extern const char* const kClientVerb;
extern const char* const kApplyVerb;

int probe(const std::function<void(const std::string&)>& write_out, const std::vector<std::string>& env);
int probe_client(const std::vector<std::string>& args);

// CLI (cli.cpp).
int report(const std::function<void(const std::string&)>& write_err, const std::string& verb,
           const std::vector<Refusal>& bad);
int sandbox_run(const std::vector<std::string>& args,
                const std::function<void(const std::string&)>& write_out,
                const std::function<void(const std::string&)>& write_err,
                const std::vector<std::string>& env);

}  // namespace sandbox
