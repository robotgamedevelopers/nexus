#include <algorithm>
#include <cctype>
#include <sstream>
#include <string_view>

#include "link/link.h"

namespace nexus::core::link {
namespace {

constexpr const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// Zeroes a buffer that held key bytes, however the function leaves (#1082 M-03).
template <typename Buf>
struct ScrubBuf {
    Buf& b;
    ~ScrubBuf() { if (!b.empty()) secure_zero(&b[0], b.size()); }
};

// Every comma-separated token of ssh -G's list is one of the allowed tokens, exactly (#1082 C-07): a substring test
// let "curve25519-sha256,mlkem768x25519-sha256" or "mlkem768x25519-sha256-evil" through.
bool csv_tokens_allowed(std::string_view list, std::string_view allow) {
    if (list.empty()) return false;
    for (std::size_t p = 0; p <= list.size();) {
        const std::size_t c = list.find(',', p);
        const std::string_view tok = list.substr(p, c == std::string_view::npos ? c : c - p);
        bool match = false;
        for (std::size_t q = 0; !tok.empty() && q <= allow.size();) {
            const std::size_t d = allow.find(',', q);
            if (tok == allow.substr(q, d == std::string_view::npos ? d : d - q)) { match = true; break; }
            if (d == std::string_view::npos) break;
            q = d + 1;
        }
        if (!match) return false;
        if (c == std::string_view::npos) break;
        p = c + 1;
    }
    return true;
}

int b64_val(unsigned char c) noexcept {
    if (c >= 'A' && c <= 'Z') return c - 'A'; else if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    return (c >= '0' && c <= '9') ? (c - '0' + 52) : (c == '+' ? 62 : (c == '/' ? 63 : -1));
}

class ProcessCommandRunner final : public CommandRunner {
public: Status run(const std::vector<std::string>& argv, const std::string& input, std::int64_t timeout_ms,
               Clock& clock, int& exit_code, std::string& output) override {
        exit_code = -1;
        output.clear(); if (argv.empty()) return Status{Code::invalid, 0, "command runner: empty argv"};
        std::string resolved;
        if (Status rs = resolve_executable(argv[0], resolved); !rs.ok()) return rs;

        platform::Handle in_a, in_b, out_a, out_b;
        platform::Status ps = platform::local_pair(in_a, in_b);
        if (ps.ok()) ps = platform::local_pair(out_a, out_b);
        if (!ps.ok()) return Status{Code::os, ps.os_error, ps.what};

        platform::SpawnOptions spawn_opts;
        spawn_opts.argv = argv;
        spawn_opts.argv[0] = resolved;
        // Standard output alone is read for the CONNECT line; standard error is kept apart from it, as the desktop
        // window does (src/link/bootstrap.cpp): ssh's own warnings, a logout file, or a server that logs after it
        // printed its line come there, and the line must stay the last of standard output, whole. It goes to this
        // process's own standard error (the log), where it is seen; none when this process has none.
        spawn_opts.handles = {{0, in_b.get()}, {1, out_b.get()}};
        if (const platform::native_handle err = platform::standard_handle(2); err != platform::invalid_handle)
            spawn_opts.handles.push_back({2, err});
        platform::Process child;
        ps = platform::Process::spawn(spawn_opts, child);
        in_b.reset(); out_b.reset();
        // The input (the bootstrap's nonce: a few bytes, which the pair's buffer holds whether or not the child reads),
        // then its end. A failed write (a child that ended at once) is not an error here: its output says the rest.
        if (ps.ok() && !input.empty()) (void)platform::write_all(in_a, input.data(), input.size());
        in_a.reset();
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

CommandRunner& process_command_runner() { static ProcessCommandRunner runner; return runner; }

bool ssh_host_usable(const std::string& target) {
    if (target.empty() || target.size() > 253 || target[0] == '-') return false;
    std::size_t at_count = 0, at_pos = std::string::npos;
    for (std::size_t i = 0; i < target.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(target[i]);
        if (c <= 0x20 || c >= 0x7f) return false;
        if (c == '@') { ++at_count; at_pos = i; }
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
        out.push_back(kB64[(v >> 18) & 0x3F]); out.push_back(kB64[(v >> 12) & 0x3F]);
        if (h1) { out.push_back(kB64[(v >> 6) & 0x3F]); } if (h2) { out.push_back(kB64[v & 0x3F]); }
    }
    return out;
}

Status decode_key(const std::string& text, std::vector<std::uint8_t>& out) {
    out.clear(); if (text.empty() || text.size() > 64) return Status{Code::protocol, 0, "decode_key: bad length"};
    std::string raw = text;
    ScrubBuf<std::string> scrub_raw{raw};
    while (!raw.empty() && raw.back() == '=') raw.pop_back();
    if (raw.empty() || (raw.size() % 4) == 1 || (raw.size() != text.size() && ((text.size() - raw.size()) > 2 || (text.size() % 4) != 0))) return Status{Code::protocol, 0, "decode_key: bad base64 framing"};
    std::vector<std::uint8_t> dec;
    ScrubBuf<std::vector<std::uint8_t>> scrub_dec{dec};
    dec.reserve((raw.size() * 3) / 4);
    for (std::size_t i = 0; i < raw.size(); i += 4) {
        int a = b64_val(static_cast<unsigned char>(raw[i]));
        int b = (i + 1 < raw.size()) ? b64_val(static_cast<unsigned char>(raw[i + 1])) : -1;
        int c = (i + 2 < raw.size()) ? b64_val(static_cast<unsigned char>(raw[i + 2])) : -2;
        int d = (i + 3 < raw.size()) ? b64_val(static_cast<unsigned char>(raw[i + 3])) : -2;
        if (a < 0 || b < 0 || c == -1 || d == -1 || (c == -2 && d >= 0)) return Status{Code::protocol, 0, "decode_key: invalid character"};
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

bool connect_nonce_usable(std::string_view nonce) {
    return nonce.size() == kConnectNonceDigits &&
           std::all_of(nonce.begin(), nonce.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

Status make_connect_nonce(std::string& out) {
    out.clear();
    std::uint8_t bytes[kConnectNonceDigits / 2];
    if (platform::Status rs = platform::random_bytes(bytes, sizeof bytes); !rs.ok()) return Status{Code::os, rs.os_error, rs.what};
    static constexpr char kHex[] = "0123456789abcdef";
    for (std::uint8_t b : bytes) { out.push_back(kHex[b >> 4]); out.push_back(kHex[b & 15]); }
    secure_zero(bytes, sizeof bytes);
    return Status{};
}

Status read_connect_nonce(std::string_view input, std::string& nonce) {
    nonce.clear();
    std::string_view line = input.substr(0, std::min(input.size(), kConnectNonceMaxInput));
    const std::size_t nl = line.find('\n');
    if (nl != std::string_view::npos) line = line.substr(0, nl);
    else if (input.size() > kConnectNonceMaxInput) return Status{Code::protocol, 0, "the nonce on standard input is too long"};
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.empty()) return Status{Code::protocol, 0, "no nonce came on standard input"};
    if (!connect_nonce_usable(line)) return Status{Code::protocol, 0, "the nonce on standard input is not 32 lowercase hex digits"};
    nonce.assign(line);
    return Status{};
}

std::string format_connect_line(std::uint16_t port, const std::vector<std::uint8_t>& key, std::string_view nonce) {
    return "NEXUS CONNECT " + std::to_string(port) + " " + encode_key(key) +
           (nonce.empty() ? std::string() : " nonce " + std::string(nonce)) + "\n";
}

namespace {

// Parsed in place, over views of the output: no stream or line copy holds the key text (#1082 M-03). The line is the
// last non-empty one, whole, and the only CONNECT line (audit r2, identity): a login file's text comes before the
// server's line, so a second line, text glued onto the server's (which then no longer starts a line), or text after
// it is refused; and with `expected` (the bootstrap's nonce), the line must carry it.
Status parse_connect_line(const std::string& output, const std::string_view* expected, ConnectInfo& out) {
    out = ConnectInfo{};
    bool found = false;
    bool last_is_connect = false;
    std::string_view nonce;
    constexpr std::string_view kPrefix = "NEXUS CONNECT ";
    auto trim = [](std::string_view v) {
        while (!v.empty() && (v.front() == ' ' || v.front() == '\t' || v.front() == '\r' || v.front() == '\n')) v.remove_prefix(1);
        while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r' || v.back() == '\n')) v.remove_suffix(1);
        return v;
    };
    auto next_token = [](std::string_view v, std::size_t& pos) {
        while (pos < v.size() && (v[pos] == ' ' || v[pos] == '\t')) ++pos;
        const std::size_t start = pos;
        while (pos < v.size() && v[pos] != ' ' && v[pos] != '\t') ++pos;
        return v.substr(start, pos - start);
    };
    for (std::size_t pos = 0; pos < output.size();) {
        const std::size_t nl = output.find('\n', pos);
        const std::string_view line = trim(std::string_view(output).substr(pos, nl == std::string::npos ? std::string::npos : nl - pos));
        pos = nl == std::string::npos ? output.size() : nl + 1;
        if (line.empty()) continue;
        last_is_connect = false;
        if (line.substr(0, kPrefix.size()) != kPrefix) continue;
        std::size_t p = kPrefix.size();
        const std::string_view port_tok = next_token(line, p), key_tok = next_token(line, p), word = next_token(line, p);
        const std::string_view nonce_tok = next_token(line, p), extra = next_token(line, p);
        if (port_tok.empty() || key_tok.empty() || !extra.empty() ||
            (!word.empty() && (word != "nonce" || !connect_nonce_usable(nonce_tok))))
            return Status{Code::protocol, 0, "malformed NEXUS CONNECT"};
        unsigned long pv = 0;
        for (char c : port_tok) {
            if (!std::isdigit(static_cast<unsigned char>(c))) return Status{Code::protocol, 0, "bad connect port"};
            pv = pv * 10 + static_cast<unsigned long>(c - '0');
            if (pv > 65535) return Status{Code::protocol, 0, "port out of range"};
        }
        if (pv == 0) return Status{Code::protocol, 0, "zero port"};
        std::string key_str(key_tok);
        ScrubBuf<std::string> scrub_key{key_str};
        std::vector<std::uint8_t> key;
        if (Status ks = decode_key(key_str, key); !ks.ok()) return ks;
        if (found) {
            secure_zero(key.data(), key.size());
            out = ConnectInfo{};
            return Status{Code::protocol, 0, "duplicate NEXUS CONNECT line"};
        }
        out.port = static_cast<std::uint16_t>(pv); out.key = std::move(key);
        nonce = nonce_tok;
        found = true;
        last_is_connect = true;
    }
    if (!found) return Status{Code::protocol, 0, "missing NEXUS CONNECT line"};
    if (!last_is_connect) {
        out = ConnectInfo{};
        return Status{Code::protocol, 0, "the NEXUS CONNECT line is not the last line, whole"};
    }
    if (expected != nullptr) {
        if (nonce.empty()) {
            out = ConnectInfo{};
            return Status{Code::protocol, 0, "the NEXUS CONNECT line has no nonce (a server from before it: update it)"};
        }
        // Compared in full: how far a wrong one matched says nothing.
        unsigned char differs = expected->size() == nonce.size() ? 0 : 1;
        for (std::size_t i = 0; i < nonce.size() && i < expected->size(); ++i)
            differs |= static_cast<unsigned char>((*expected)[i] ^ nonce[i]);
        if (differs != 0) {
            out = ConnectInfo{};
            return Status{Code::protocol, 0, "the NEXUS CONNECT line does not carry this bootstrap's nonce"};
        }
    }
    return Status{};
}

}  // namespace

Status parse_connect(const std::string& output, ConnectInfo& out) { return parse_connect_line(output, nullptr, out); }

Status parse_connect(const std::string& output, std::string_view expected_nonce, ConnectInfo& out) {
    if (!connect_nonce_usable(expected_nonce)) { out = ConnectInfo{}; return Status{Code::invalid, 0, "parse_connect: bad nonce"}; }
    return parse_connect_line(output, &expected_nonce, out);
}

static std::vector<std::string> ssh_base_argv(const BootstrapOptions& opts, const char* flag, bool with_timeout) {
    // No connection sharing (#1082 H-02): a ControlMaster socket would carry the bootstrap over a connection whose KEX
    // and ciphers this argv never chose.
    std::vector<std::string> argv = {
        opts.ssh_program, flag, "-o", "BatchMode=yes", "-o", "ControlMaster=no", "-o", "ControlPersist=no",
        "-o", "ControlPath=none", "-o", std::string("KexAlgorithms=") + kPqKexAlgorithms,
        "-o", std::string("Ciphers=") + kPqSshCiphers,
    };
    if (with_timeout) {
        std::int64_t secs = opts.timeout_ms > 0 ? std::clamp<std::int64_t>((opts.timeout_ms + 999) / 1000, 1, 120) : 15;
        argv.push_back("-o"); argv.push_back("ConnectTimeout=" + std::to_string(secs));
    }
    if (opts.ssh_port > 0) { argv.push_back("-p"); argv.push_back(std::to_string(opts.ssh_port)); }
    argv.push_back("--"); argv.push_back(opts.target);
    return argv;
}
std::vector<std::string> resolve_host_argv(const BootstrapOptions& opts) { return ssh_base_argv(opts, "-G", false); }
std::vector<std::string> bootstrap_argv(const BootstrapOptions& opts) {
    auto argv = ssh_base_argv(opts, "-T", true);
    // Where the nonce is, never the nonce: bootstrap writes it on standard input, which neither ps nor this line shows.
    std::string cmd = std::string("env ") + kConnectNonceVariable + "=" + kConnectNonceOnStdin + " " + opts.remote_command;
    if (!opts.bind_address.empty()) cmd += " --bind " + quote_shell_arg(opts.bind_address);
    for (const auto& extra : opts.extra_remote_args) cmd += " " + quote_shell_arg(extra);
    argv.push_back(std::move(cmd));
    return argv;
}

Status resolve_host(const BootstrapOptions& opts, Clock& clock, CommandRunner& runner, std::string& out_host) {
    out_host.clear(); if (!ssh_host_usable(opts.target) || opts.ssh_program.empty() || opts.ssh_port < 0 || opts.ssh_port > 65535) return Status{Code::invalid, 0, "resolve_host: invalid options"};
    int code = -1; std::string out;
    if (Status rs = runner.run(resolve_host_argv(opts), std::string(), opts.timeout_ms, clock, code, out); !rs.ok()) return rs;
    if (code != 0) return Status{Code::os, code, "ssh -G exited " + std::to_string(code)};
    std::istringstream iss(out);
    std::string line, host; bool saw_kex = false, saw_ciphers = false;
    while (std::getline(iss, line)) {
        line = trim_copy(line);
        if (line.compare(0, 9, "hostname ") == 0) {
            std::string val = trim_copy(line.substr(9));
            if (!val.empty()) host = val;
        } else if (line.compare(0, 14, "kexalgorithms ") == 0) {
            saw_kex = true;
            if (!csv_tokens_allowed(trim_copy(line.substr(14)), kPqKexAlgorithms))
                return Status{Code::protocol, 0, "ssh -G kexalgorithms allows a KEX that is not post-quantum hybrid"};
        } else if (line.compare(0, 8, "ciphers ") == 0) {
            saw_ciphers = true;
            if (!csv_tokens_allowed(trim_copy(line.substr(8)), kPqSshCiphers))
                return Status{Code::protocol, 0, "ssh -G ciphers allows a cipher that is not a 256-bit one"};
        }
    }
    if (host.empty() || !saw_kex || !saw_ciphers) return Status{Code::protocol, 0, "ssh -G omitted hostname, kexalgorithms, or ciphers"};
    out_host = std::move(host);
    return Status{};
}

Status bootstrap(const BootstrapOptions& opts, Clock& clock, CommandRunner& runner, BootstrapResult& out) {
    out = BootstrapResult{}; if (!ssh_host_usable(opts.target) || opts.ssh_program.empty() || opts.remote_command.empty() ||
        (!opts.bind_address.empty() && !udp_address_usable(opts.bind_address))) {
        return Status{Code::invalid, 0, "bootstrap: invalid options"};
    }
    std::string target_host;
    if (opts.resolve_via_ssh) {
        if (Status hs = resolve_host(opts, clock, runner, target_host); !hs.ok()) return hs;
    } else {
        std::size_t at = opts.target.find('@');
        target_host = (at == std::string::npos) ? opts.target : opts.target.substr(at + 1);
    }
    std::string ip;
    if (Status ips = resolve_host_address(target_host, ip); !ips.ok()) return ips;
    std::string nonce;
    if (Status ns = make_connect_nonce(nonce); !ns.ok()) return ns;
    ScrubBuf<std::string> scrub_nonce{nonce};
    int code = -1; std::string raw;
    ScrubBuf<std::string> scrub_raw{raw};
    if (Status rs = runner.run(bootstrap_argv(opts), nonce + "\n", opts.timeout_ms, clock, code, raw); !rs.ok()) return rs;
    // A command that did not exit 0 is never read: a login file's line stands alone when nexus-server is missing.
    if (code != 0) return Status{Code::os, code, "ssh bootstrap exited " + std::to_string(code)};
    ConnectInfo ci;
    if (Status cs = parse_connect(raw, nonce, ci); !cs.ok()) return cs;
    out.host = std::move(ip); out.connect = std::move(ci);
    return Status{};
}

}  // namespace nexus::core::link
