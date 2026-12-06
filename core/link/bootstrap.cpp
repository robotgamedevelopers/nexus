#include <algorithm>
#include <cctype>
#include <sstream>

#include "link/link.h"

namespace nexus::core::link {
namespace {

constexpr const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int b64_val(unsigned char c) noexcept {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    return c == '/' ? 63 : -1;
}

class ProcessCommandRunner final : public CommandRunner {
public:
    Status run(const std::vector<std::string>& argv, std::int64_t timeout_ms, Clock& clock,
               int& exit_code, std::string& output) override {
        exit_code = -1;
        output.clear();
        if (argv.empty()) return Status{Code::invalid, 0, "command runner: empty argv"};
        std::string resolved;
        Status rs = resolve_executable(argv[0], resolved);
        if (!rs.ok()) return rs;

        platform::Handle in_a, in_b, out_a, out_b;
        platform::Status ps = platform::local_pair(in_a, in_b);
        if (ps.ok()) ps = platform::local_pair(out_a, out_b);
        if (!ps.ok()) return Status{Code::os, ps.os_error, ps.what};

        platform::SpawnOptions spawn_opts;
        spawn_opts.argv = argv;
        spawn_opts.argv[0] = resolved;
        spawn_opts.handles = {{0, in_b.get()}, {1, out_b.get()}, {2, out_b.get()}};
        platform::Process child;
        ps = platform::Process::spawn(spawn_opts, child);
        in_a.reset();
        in_b.reset();
        out_b.reset();
        if (!ps.ok()) {
            Code c = ps.code == platform::Code::not_found ? Code::not_found
                     : (ps.code == platform::Code::invalid ? Code::invalid : Code::os);
            return Status{c, ps.os_error, ps.what};
        }
        return read_pipe_deadline(out_a, child, clock, timeout_ms, 65536, output, exit_code);
    }
};

std::string trim_copy(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

}  // namespace

CommandRunner& process_command_runner() {
    static ProcessCommandRunner runner;
    return runner;
}

bool ssh_host_usable(const std::string& target) {
    if (target.empty() || target.size() > 253 || target[0] == '-') return false;
    std::size_t at_count = 0, at_pos = std::string::npos;
    for (std::size_t i = 0; i < target.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(target[i]);
        if (c <= 0x20 || c >= 0x7f) return false;
        if (c == '@') {
            ++at_count;
            at_pos = i;
        }
    }
    if (at_count > 1) return false;
    if (at_count == 1 && (at_pos == 0 || at_pos + 1 >= target.size())) return false;
    std::string host = (at_count == 1) ? target.substr(at_pos + 1) : target;
    return !host.empty() && host[0] != '-';
}

std::string quote_shell_arg(const std::string& arg) {
    std::string out = "'";
    for (char c : arg) out += (c == '\'') ? "'\\''" : std::string(1, c);
    return out + "'";
}

std::string encode_key(const std::vector<std::uint8_t>& key) {
    std::string out;
    out.reserve(((key.size() + 2) / 3) * 4);
    for (std::size_t i = 0; i < key.size(); i += 3) {
        bool h1 = (i + 1) < key.size(), h2 = (i + 2) < key.size();
        std::uint32_t v = (std::uint32_t{key[i]} << 16) | (std::uint32_t{h1 ? key[i + 1] : 0u} << 8) |
                          std::uint32_t{h2 ? key[i + 2] : 0u};
        out.push_back(kB64[(v >> 18) & 0x3F]);
        out.push_back(kB64[(v >> 12) & 0x3F]);
        if (h1) out.push_back(kB64[(v >> 6) & 0x3F]);
        if (h2) out.push_back(kB64[v & 0x3F]);
    }
    return out;
}

Status decode_key(const std::string& text, std::vector<std::uint8_t>& out) {
    out.clear();
    if (text.empty() || text.size() > 64) return Status{Code::protocol, 0, "decode_key: bad length"};
    std::string raw = text;
    while (!raw.empty() && raw.back() == '=') raw.pop_back();
    if (raw.empty() || (raw.size() % 4) == 1 || (raw.size() != text.size() && ((text.size() - raw.size()) > 2 || (text.size() % 4) != 0))) {
        return Status{Code::protocol, 0, "decode_key: bad base64 framing"};
    }
    std::vector<std::uint8_t> dec;
    dec.reserve((raw.size() * 3) / 4);
    for (std::size_t i = 0; i < raw.size(); i += 4) {
        int a = b64_val(static_cast<unsigned char>(raw[i]));
        int b = (i + 1 < raw.size()) ? b64_val(static_cast<unsigned char>(raw[i + 1])) : -1;
        int c = (i + 2 < raw.size()) ? b64_val(static_cast<unsigned char>(raw[i + 2])) : -2;
        int d = (i + 3 < raw.size()) ? b64_val(static_cast<unsigned char>(raw[i + 3])) : -2;
        if (a < 0 || b < 0 || c == -1 || d == -1 || (c == -2 && d >= 0)) {
            return Status{Code::protocol, 0, "decode_key: invalid character"};
        }
        std::uint32_t v = (static_cast<std::uint32_t>(a) << 18) | (static_cast<std::uint32_t>(b) << 12) |
                          (static_cast<std::uint32_t>(c >= 0 ? c : 0) << 6) | static_cast<std::uint32_t>(d >= 0 ? d : 0);
        dec.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
        if (c >= 0) dec.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
        else if ((v & 0xFFFFu) != 0) { secure_zero(dec.data(), dec.size()); return Status{Code::protocol, 0, "decode_key: non-zero pad bits"}; }
        if (d >= 0) dec.push_back(static_cast<std::uint8_t>(v & 0xFF));
        else if ((v & 0xFFu) != 0) { secure_zero(dec.data(), dec.size()); return Status{Code::protocol, 0, "decode_key: non-zero pad bits"}; }
    }
    if (dec.size() != kAes256KeyBytes) {
        secure_zero(dec.data(), dec.size());
        return Status{Code::protocol, 0, "decode_key: post-quantum policy requires 256-bit (32-byte) key"};
    }
    out = std::move(dec);
    return Status{};
}

std::string format_connect_line(std::uint16_t port, const std::vector<std::uint8_t>& key) {
    return "NEXUS CONNECT " + std::to_string(port) + " " + encode_key(key) + "\n";
}

Status parse_connect(const std::string& output, ConnectInfo& out) {
    out = ConnectInfo{};
    std::istringstream iss(output);
    std::string line;
    bool found = false;
    constexpr const char kPrefix[] = "NEXUS CONNECT ";
    while (std::getline(iss, line)) {
        line = trim_copy(line);
        if (line.compare(0, sizeof(kPrefix) - 1, kPrefix) != 0) continue;
        std::istringstream ls(line.substr(sizeof(kPrefix) - 1));
        std::string port_str, key_str, extra;
        if (!(ls >> port_str >> key_str) || (ls >> extra)) return Status{Code::protocol, 0, "malformed NEXUS CONNECT"};
        unsigned long pv = 0;
        for (char c : port_str) {
            if (!std::isdigit(static_cast<unsigned char>(c))) return Status{Code::protocol, 0, "bad connect port"};
            pv = pv * 10 + static_cast<unsigned long>(c - '0');
            if (pv > 65535) return Status{Code::protocol, 0, "port out of range"};
        }
        if (pv == 0) return Status{Code::protocol, 0, "zero port"};
        std::vector<std::uint8_t> key;
        Status ks = decode_key(key_str, key);
        if (!ks.ok()) return ks;
        if (found) {
            secure_zero(key.data(), key.size());
            return Status{Code::protocol, 0, "duplicate NEXUS CONNECT line"};
        }
        out.port = static_cast<std::uint16_t>(pv);
        out.key = std::move(key);
        found = true;
    }
    return found ? Status{} : Status{Code::protocol, 0, "missing NEXUS CONNECT line"};
}

std::vector<std::string> resolve_host_argv(const BootstrapOptions& opts) {
    std::vector<std::string> argv = {
        opts.ssh_program, "-G", "-o", "BatchMode=yes",
        "-o", std::string("KexAlgorithms=") + kPqKexAlgorithms,
        "-o", std::string("Ciphers=") + kPqSshCiphers,
    };
    if (opts.ssh_port > 0) { argv.push_back("-p"); argv.push_back(std::to_string(opts.ssh_port)); }
    argv.push_back("--");
    argv.push_back(opts.target);
    return argv;
}

std::vector<std::string> bootstrap_argv(const BootstrapOptions& opts) {
    std::int64_t secs = opts.timeout_ms > 0 ? std::clamp<std::int64_t>((opts.timeout_ms + 999) / 1000, 1, 120) : 15;
    std::vector<std::string> argv = {
        opts.ssh_program, "-T", "-o", "BatchMode=yes", "-o", "ConnectTimeout=" + std::to_string(secs),
        "-o", std::string("KexAlgorithms=") + kPqKexAlgorithms,
        "-o", std::string("Ciphers=") + kPqSshCiphers,
    };
    if (opts.ssh_port > 0) { argv.push_back("-p"); argv.push_back(std::to_string(opts.ssh_port)); }
    argv.push_back("--");
    argv.push_back(opts.target);
    std::string cmd = opts.remote_command;
    if (!opts.bind_address.empty()) cmd += " --bind " + quote_shell_arg(opts.bind_address);
    for (const auto& extra : opts.extra_remote_args) cmd += " " + quote_shell_arg(extra);
    argv.push_back(std::move(cmd));
    return argv;
}

Status resolve_host(const BootstrapOptions& opts, Clock& clock, CommandRunner& runner, std::string& out_host) {
    out_host.clear();
    if (!ssh_host_usable(opts.target) || opts.ssh_program.empty() || opts.ssh_port < 0 || opts.ssh_port > 65535) {
        return Status{Code::invalid, 0, "resolve_host: invalid options"};
    }
    int code = -1;
    std::string out;
    Status rs = runner.run(resolve_host_argv(opts), opts.timeout_ms, clock, code, out);
    if (!rs.ok()) return rs;
    if (code != 0) return Status{Code::os, code, "ssh -G exited " + std::to_string(code)};
    std::istringstream iss(out);
    std::string line, host;
    while (std::getline(iss, line)) {
        line = trim_copy(line);
        if (line.compare(0, 9, "hostname ") == 0) {
            std::string val = trim_copy(line.substr(9));
            if (!val.empty()) host = val;
        } else if (line.compare(0, 14, "kexalgorithms ") == 0) {
            if (line.find("mlkem768") == std::string::npos && line.find("sntrup761") == std::string::npos) {
                return Status{Code::protocol, 0, "ssh -G kexalgorithms lacks post-quantum hybrid KEX"};
            }
        } else if (line.compare(0, 8, "ciphers ") == 0) {
            if (line.find("128") != std::string::npos || line.find("3des") != std::string::npos ||
                line.find("arcfour") != std::string::npos) {
                return Status{Code::protocol, 0, "ssh -G ciphers allows non-256-bit weak cipher"};
            }
        }
    }
    if (host.empty()) return Status{Code::protocol, 0, "ssh -G returned no hostname"};
    out_host = std::move(host);
    return Status{};
}

Status bootstrap(const BootstrapOptions& opts, Clock& clock, CommandRunner& runner, BootstrapResult& out) {
    out = BootstrapResult{};
    if (!ssh_host_usable(opts.target) || opts.ssh_program.empty() || opts.remote_command.empty() ||
        (!opts.bind_address.empty() && !udp_address_usable(opts.bind_address))) {
        return Status{Code::invalid, 0, "bootstrap: invalid options"};
    }
    std::string target_host;
    if (opts.resolve_via_ssh) {
        Status hs = resolve_host(opts, clock, runner, target_host);
        if (!hs.ok()) return hs;
    } else {
        std::size_t at = opts.target.find('@');
        target_host = (at == std::string::npos) ? opts.target : opts.target.substr(at + 1);
    }
    std::string ip;
    Status ips = resolve_host_address(target_host, ip);
    if (!ips.ok()) return ips;
    int code = -1;
    std::string raw;
    Status rs = runner.run(bootstrap_argv(opts), opts.timeout_ms, clock, code, raw);
    if (!rs.ok()) return rs;
    if (code != 0) return Status{Code::os, code, "ssh bootstrap exited " + std::to_string(code)};
    ConnectInfo ci;
    Status cs = parse_connect(raw, ci);
    if (!cs.ok()) return cs;
    out.host = std::move(ip);
    out.connect = std::move(ci);
    return Status{};
}

}  // namespace nexus::core::link
