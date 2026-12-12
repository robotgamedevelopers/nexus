#include "edges/edges.h"
#include "common/structural_scan.h"

#include <algorithm>
#include <chrono>
#include <thread>
#if !defined(_WIN32)
#include <cerrno>
#include <poll.h>
#endif
#include <cctype>
#include <cstring>

namespace nexus::app::edges {

namespace {


bool has_dotdot_segment(const std::string& p) {
    std::size_t i = 0;
    while (i <= p.size()) {
        std::size_t slash = p.find_first_of("/\\", i);
        if (slash == std::string::npos) slash = p.size();
        if (p.substr(i, slash - i) == "..") return true;
        if (slash == p.size()) break;
        i = slash + 1;
    }
    return false;
}

bool has_control_or_newline(const std::string& p) {
    for (char ch : p) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7f) return true;
    }
    return false;
}

bool has_ssh_option_whitespace_or_quote(const std::string& p) {
    for (char ch : p) {
        const auto c = static_cast<unsigned char>(ch);
        if (c == ' ' || c == '\t' || c == '"' || c == '\'') return true;
    }
    return false;
}

bool is_null_known_hosts(const std::string& p) {
    std::string norm;
    norm.reserve(p.size());
    std::size_t i = 0;
    const bool rooted = !p.empty() && (p[0] == '/' || p[0] == '\\');
    while (i <= p.size()) {
        std::size_t slash = p.find_first_of("/\\", i);
        if (slash == std::string::npos) slash = p.size();
        const std::string seg = p.substr(i, slash - i);
        if (!seg.empty() && seg != ".") {
            if (!norm.empty() || rooted) norm.push_back('/');
            for (char ch : seg) {
                norm.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
            }
        }
        if (slash == p.size()) break;
        i = slash + 1;
    }
    if (norm == "/dev/null" || norm == "none" || norm == "nul" || norm == "/nul") return true;
    if (norm.size() == 6 && std::isalpha(static_cast<unsigned char>(norm[0])) && norm[1] == ':' &&
        norm.substr(2) == "/nul") {
        return true;
    }
    return false;
}

bool contains_exact(const std::vector<std::string>& list, const std::string& value) {
    return std::find(list.begin(), list.end(), value) != list.end();
}

void replace_all(std::string& s, const std::string& needle, const std::string& replacement) {
    if (needle.empty()) return;
    std::size_t pos = 0;
    while ((pos = s.find(needle, pos)) != std::string::npos) {
        s.replace(pos, needle.size(), replacement);
        pos += replacement.size();
    }
}


bool match_glob(const char* pat, const char* txt) noexcept {
    const char* star_pat = nullptr;
    const char* star_txt = nullptr;
    while (*txt != '\0') {
        if (*pat == '*') {
            while (*pat == '*') ++pat;
            if (*pat == '\0') return true;
            star_pat = pat;
            star_txt = txt;
        } else if (*pat == *txt) {
            ++pat;
            ++txt;
        } else if (star_pat != nullptr) {
            pat = star_pat;
            txt = ++star_txt;
        } else {
            return false;
        }
    }
    while (*pat == '*') ++pat;
    return *pat == '\0';
}

}  // namespace

namespace {

bool is_allowed_pq_tls_kex(std::string_view group) noexcept {
    return group == "X25519MLKEM768" || group == "SecP256r1MLKEM768" ||
           group == "SecP384r1MLKEM1024" || group == "MLKEM1024";
}

bool is_allowed_pq_tls_cipher(std::string_view cipher) noexcept {
    return cipher == "TLS_AES_256_GCM_SHA384" || cipher == "TLS_CHACHA20_POLY1305_SHA256";
}

bool is_allowed_pq_ssh_kex(std::string_view alg) noexcept {
    return alg == "mlkem768x25519-sha256" || alg == "mlkem1024nistp384-sha384";
}

bool is_allowed_pq_ssh_cipher(std::string_view alg) noexcept {
    return alg == "aes256-gcm@openssh.com" || alg == "chacha20-poly1305@openssh.com";
}

bool is_allowed_pq_ssh_mac(std::string_view alg) noexcept {
    return alg == "hmac-sha2-512-etm@openssh.com" || alg == "hmac-sha2-256-etm@openssh.com";
}

// Parses a comma-separated OpenSSH algorithm list strictly (fail closed): refuses empty lists,
// OpenSSH list-modifier prefixes ('+', '-', '^') that merge with classical defaults, whitespace
// or control characters, and empty tokens (leading/trailing/repeated commas).
bool parse_ssh_algo_list(std::string_view list, std::vector<std::string_view>& out_tokens) {
    out_tokens.clear();
    if (list.empty()) return false;
    if (list[0] == '+' || list[0] == '-' || list[0] == '^') return false;
    std::size_t start = 0;
    while (start <= list.size()) {
        const std::size_t comma = list.find(',', start);
        const std::size_t end = (comma == std::string_view::npos) ? list.size() : comma;
        const std::string_view tok = list.substr(start, end - start);
        if (tok.empty()) return false;
        for (char ch : tok) {
            const auto c = static_cast<unsigned char>(ch);
            if (c <= 0x20 || c == 0x7f) return false;
        }
        out_tokens.push_back(tok);
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    return !out_tokens.empty();
}

}  // namespace

bool validate_pq_tls_policy(const PqTlsPolicy& policy, std::string& out_why) {
    if (policy.required_version != "TLSv1.3") {
        out_why = "pq-tls policy: required_version '" + policy.required_version + "' must be 'TLSv1.3'";
        return false;
    }
    if (policy.allowed_kex.empty()) {
        out_why = "pq-tls policy: allowed_kex must not be empty";
        return false;
    }
    for (const std::string& group : policy.allowed_kex) {
        if (!is_allowed_pq_tls_kex(group)) {
            out_why = "pq-tls policy: classical or disallowed KEX group '" + group + "'";
            return false;
        }
    }
    if (policy.allowed_ciphers.empty()) {
        out_why = "pq-tls policy: allowed_ciphers must not be empty";
        return false;
    }
    for (const std::string& cipher : policy.allowed_ciphers) {
        if (!is_allowed_pq_tls_cipher(cipher)) {
            out_why = "pq-tls policy: non-256-bit or disallowed cipher '" + cipher + "'";
            return false;
        }
    }
    if (!policy.require_peer_verified) {
        out_why = "pq-tls policy: require_peer_verified must remain true";
        return false;
    }
    out_why.clear();
    return true;
}

bool validate_pq_tls_handshake(const TlsHandshakeInfo& hs, const PqTlsPolicy& policy, std::string& out_why) {
    if (!validate_pq_tls_policy(policy, out_why)) {
        return false;
    }
    if (hs.tls_version != policy.required_version) {
        out_why = "pq-tls: TLS version '" + hs.tls_version + "' != required '" + policy.required_version + "'";
        return false;
    }
    if (!contains_exact(policy.allowed_kex, hs.kex_group)) {
        out_why = "pq-tls: classical or disallowed KEX group '" + hs.kex_group + "'";
        return false;
    }
    if (!contains_exact(policy.allowed_ciphers, hs.cipher_suite)) {
        out_why = "pq-tls: non-256-bit or disallowed cipher '" + hs.cipher_suite + "'";
        return false;
    }
    if (policy.require_peer_verified && !hs.peer_verified) {
        out_why = "pq-tls: peer certificate verification failed";
        return false;
    }
    out_why.clear();
    return true;
}

bool validate_pq_ssh_policy(const PqSshPolicy& policy, std::string& out_why) {
    std::vector<std::string_view> tokens;
    if (!parse_ssh_algo_list(policy.kex_algorithms, tokens)) {
        out_why = "pq-ssh: KexAlgorithms must be a strict list of PQ ML-KEM KEX algorithms without modifiers";
        return false;
    }
    for (std::string_view alg : tokens) {
        if (!is_allowed_pq_ssh_kex(alg)) {
            out_why = "pq-ssh: KexAlgorithms contains classical or disallowed algorithm '" + std::string(alg) + "'";
            return false;
        }
    }
    if (!parse_ssh_algo_list(policy.ciphers, tokens)) {
        out_why = "pq-ssh: Ciphers must be a strict list of 256-bit AEAD suites without modifiers";
        return false;
    }
    for (std::string_view alg : tokens) {
        if (!is_allowed_pq_ssh_cipher(alg)) {
            out_why = "pq-ssh: Ciphers contains non-256-bit or non-AEAD suite '" + std::string(alg) + "'";
            return false;
        }
    }
    if (!policy.macs.empty()) {
        if (!parse_ssh_algo_list(policy.macs, tokens)) {
            out_why = "pq-ssh: MACs must be a strict list of SHA-2 ETM MACs without modifiers";
            return false;
        }
        for (std::string_view alg : tokens) {
            if (!is_allowed_pq_ssh_mac(alg)) {
                out_why = "pq-ssh: MACs contains weak or non-ETM algorithm '" + std::string(alg) + "'";
                return false;
            }
        }
    }
    if (!policy.identities_only) {
        out_why = "pq-ssh: IdentitiesOnly must remain true";
        return false;
    }
    if (policy.forward_agent) {
        out_why = "pq-ssh: ForwardAgent must remain false for work-edge commands";
        return false;
    }
    if (!policy.strict_host_key_checking) {
        out_why = "pq-ssh: StrictHostKeyChecking must remain true";
        return false;
    }
    out_why.clear();
    return true;
}

Status build_pq_ssh_options(const PqSshPolicy& policy, const std::string& identity_file,
                            std::vector<std::string>& out_opts) {
    std::string why;
    if (!validate_pq_ssh_policy(policy, why)) {
        return Status{Code::invalid, 0, why};
    }
    out_opts.clear();
    out_opts.push_back("KexAlgorithms=" + policy.kex_algorithms);
    out_opts.push_back("Ciphers=" + policy.ciphers);
    if (!policy.macs.empty()) out_opts.push_back("MACs=" + policy.macs);
    out_opts.push_back(std::string("IdentitiesOnly=") + (policy.identities_only ? "yes" : "no"));
    out_opts.push_back(std::string("ForwardAgent=") + (policy.forward_agent ? "yes" : "no"));
    out_opts.push_back("BatchMode=yes");
    out_opts.push_back(std::string("StrictHostKeyChecking=") + (policy.strict_host_key_checking ? "yes" : "no"));
    if (!policy.user_known_hosts_file.empty()) {
        if (!is_absolute_executable_path(policy.user_known_hosts_file) ||
            has_dotdot_segment(policy.user_known_hosts_file) ||
            has_ssh_option_whitespace_or_quote(policy.user_known_hosts_file) ||
            is_null_known_hosts(policy.user_known_hosts_file)) {
            return Status{Code::invalid, 0, "pq-ssh: UserKnownHostsFile must be a clean absolute path (not /dev/null)"};
        }
        out_opts.push_back("UserKnownHostsFile=" + policy.user_known_hosts_file);
    }
    if (!identity_file.empty()) {
        if (!is_absolute_executable_path(identity_file) ||
            has_dotdot_segment(identity_file) ||
            has_ssh_option_whitespace_or_quote(identity_file)) {
            return Status{Code::invalid, 0, "pq-ssh: identity file must be a clean absolute path"};
        }
        out_opts.push_back("IdentityFile=" + identity_file);
    }
    return Status{};
}

Status build_git_ssh_command(const std::string& pinned_ssh_path, const PqSshPolicy& policy,
                             const std::string& identity_file, std::string& out_cmd) {
    if (!is_absolute_executable_path(pinned_ssh_path)) {
        return Status{Code::invalid, 0, "pq-ssh: pinned ssh path must be absolute"};
    }
    std::vector<std::string> opts;
    Status s = build_pq_ssh_options(policy, identity_file, opts);
    if (!s.ok()) return s;
    std::string cmd = shell_quote_posix(pinned_ssh_path);
    // No ssh config file: the server user's ~/.ssh/config (HostName, ProxyCommand, aliases) must not change which
    // host is dialled, so allowed_hosts names exactly the host ssh connects to.
#if defined(_WIN32)
    cmd += " -F NUL";
#else
    cmd += " -F /dev/null";
#endif
    for (const std::string& opt : opts) {
        cmd += " -o " + shell_quote_posix(opt);
    }
    out_cmd = std::move(cmd);
    return Status{};
}

void Redactor::set_scrubber(ScrubFn fn) { scrubber_ = std::move(fn); }

void Redactor::add_secret(std::string secret) {
    if (secret.size() >= 6 && std::find(secrets_.begin(), secrets_.end(), secret) == secrets_.end()) {
        secrets_.push_back(std::move(secret));
    }
}

std::string Redactor::redact(const std::string& input) const {
    std::string out = input;
    for (const std::string& sec : secrets_) {
        replace_all(out, sec, "[REDACTED]");
    }
    if (scrubber_) {
        return scrubber_(out);
    }
    structural_scan::StructuralOptions opts;
    opts.pem_label = "[REDACTED:PEM_KEY]";
    return structural_scan::scrub_structural(out, opts);
}

bool Redactor::contains_secret_shape(const std::string& input) {
    return structural_scan::contains_structural_secret(input);
}

bool is_hex40(const std::string& s) {
    if (s.size() != 40) return false;
    for (char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

bool is_absolute_executable_path(const std::string& path) {
    if (path.empty() || has_control_or_newline(path)) return false;
#if defined(_WIN32)
    return path.size() >= 3 && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':' &&
           (path[2] == '/' || path[2] == '\\');
#else
    return path[0] == '/';
#endif
}

bool is_safe_git_ref(const std::string& ref) {
    if (ref.empty() || ref[0] == '-' || ref.find("..") != std::string::npos || ref.find('\0') != std::string::npos) {
        return false;
    }
    for (char ch : ref) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7f || c == ' ' || c == '~' || c == '^' || c == ':') return false;
    }
    return true;
}

bool is_safe_rel_path(const std::string& path) {
    if (path.empty() || path[0] == '/' || path.find('\\') != std::string::npos || has_control_or_newline(path)) {
        return false;
    }
    if (path.size() >= 2 && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':') return false;
    std::size_t i = 0;
    while (i <= path.size()) {
        std::size_t slash = path.find('/', i);
        if (slash == std::string::npos) slash = path.size();
        const std::string seg = path.substr(i, slash - i);
        if (seg == "..") return false;
        if (slash == path.size()) break;
        i = slash + 1;
    }
    return true;
}

std::string shell_quote_posix(const std::string& arg) {
    std::string out = "'";
    for (char c : arg) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += "'";
    return out;
}

namespace {

// Puts a relative path or PATHS pattern in the form the matcher compares: leading "./" segments dropped.
// Answers false when the matcher cannot honour what is left, so it matches nothing and the caller refuses
// it rather than guess what it was meant to name:
//   - an unsafe path (see is_safe_rel_path);
//   - one empty or rooted once its "./" are dropped ("", "./", "././", "/", ".//x");
//   - one with an empty or "." segment inside it ("dir//", "a//b", "a/./b/", "a/."), which no path git
//     reports can match. A single trailing "/" (a directory pattern, "dir/") is the one empty segment kept.
bool normalize_rel_for_match(const std::string& raw, std::string& out) {
    out.clear();
    if (!is_safe_rel_path(raw)) return false;
    std::size_t i = 0;
    while (raw.size() - i >= 2 && raw[i] == '.' && raw[i + 1] == '/') i += 2;
    if (i == raw.size() || raw[i] == '/') return false;
    std::size_t seg = i;
    while (seg < raw.size()) {
        std::size_t slash = raw.find('/', seg);
        if (slash == std::string::npos) slash = raw.size();
        const std::size_t len = slash - seg;
        if (len == 0 && slash != raw.size()) return false;  // "//" inside
        if (len == 1 && raw[seg] == '.') return false;       // "/./" inside, or a trailing "/."
        if (slash == raw.size()) break;
        seg = slash + 1;
    }
    out.assign(raw, i, std::string::npos);
    return true;
}

}  // namespace

bool is_usable_allowed_pattern(const std::string& pattern) {
    std::string norm;
    return normalize_rel_for_match(pattern, norm);
}

bool path_matches_allowed_patterns(const std::string& rel_path, const std::vector<std::string>& allowed) {
    std::string norm;
    if (!normalize_rel_for_match(rel_path, norm)) return false;
    std::string pat;
    for (const std::string& raw : allowed) {
        if (!normalize_rel_for_match(raw, pat)) continue;
        if (pat.back() == '/') {
            if (norm.size() >= pat.size() && norm.compare(0, pat.size(), pat) == 0) return true;
        } else if (pat.find('*') != std::string::npos) {
            if (match_glob(pat.c_str(), norm.c_str())) return true;
        } else {
            if (norm == pat) return true;
            if (norm.size() > pat.size() && norm.compare(0, pat.size(), pat) == 0 && norm[pat.size()] == '/') {
                return true;
            }
        }
    }
    return false;
}

Status run_walled_command(JobManager& jobs, Clock& clock, const std::string& principal, const std::string& name,
                          const std::string& session_id, const std::vector<std::string>& argv,
                          const std::string& directory, const WallSpec& wall,
                          const std::vector<std::string>& env_entries, std::int64_t deadline_seconds,
                          const Redactor* redactor, CommandResult& out) {
    out = CommandResult{};
    if (argv.empty() || !is_absolute_executable_path(argv[0])) {
        return Status{Code::invalid, 0, "run_walled_command: argv[0] must be an exact pinned absolute path"};
    }
    JobSpec js;
    js.principal = principal;
    js.name = name;
    js.session_id = session_id;
    js.argv = argv;
    js.inherit_environment = false;  // fw-env: strip ambient env & SSH_AUTH_SOCK
    js.environment = env_entries;
    js.directory = directory;
    js.wall = wall;

    JobRecord rec;
    Status s = jobs.submit(js, rec);
    if (!s.ok()) return s;
    out.job_id = rec.id;

    // Drain stdout and stderr pipes simultaneously inside the deadline loop using non-blocking
    // reads + bounded poll so neither a hanging child nor a large stderr burst can deadlock or
    // overshoot deadline_seconds.
    // Only the job's stdout and stderr, chosen by channel name: never stdin, never the wall plan memfd the walled
    // child reads with --plan-fd (the engine's copy is closed at lend, and is not among the outputs anyway).
    const auto outputs = jobs.output_handles(rec.id);
    std::vector<bool> open(outputs.size(), false);
    for (std::size_t k = 0; k < outputs.size(); ++k) {
        open[k] = (outputs[k].handle != nullptr && outputs[k].handle->valid());
    }

    const std::int64_t start = clock.now_seconds();
    const auto steady_start = std::chrono::steady_clock::now();
    const auto wall_deadline =
        deadline_seconds > 0 ? (steady_start + std::chrono::seconds(deadline_seconds))
                             : std::chrono::steady_clock::time_point::max();

    auto deadline_expired = [&]() -> bool {
        if (deadline_seconds <= 0) {
            return false;
        }
        if ((clock.now_seconds() - start) >= deadline_seconds) {
            return true;
        }
        return std::chrono::steady_clock::now() >= wall_deadline;
    };

    char buf[4096];
    while (rec.state == JobState::running) {
        if (deadline_expired()) {
            out.timed_out = true;
            JobRecord canceled;
            Status cs = jobs.cancel(rec.id, canceled);
            if (!cs.ok()) {
                return cs;
            }
            rec = canceled;
            break;
        }

        bool any_progress = false;
        for (int round = 0; round < 16; ++round) {
            bool round_progress = false;
            for (std::size_t k = 0; k < outputs.size(); ++k) {
                if (!open[k]) {
                    continue;
                }
                std::size_t got = 0;
                const Status rs = core::platform::read_some_timeout(*outputs[k].handle, buf, sizeof buf, 0, got);
                if (rs.ok() && got > 0) {
                    (void)jobs.append_log(rec.id, std::string(buf, got), outputs[k].stream);
                    round_progress = true;
                    any_progress = true;
                } else if (rs.ok() && got == 0) {
                    open[k] = false;
                } else if (rs.code != Code::busy) {
                    open[k] = false;
                }
            }
            if (!round_progress || deadline_expired()) {
                break;
            }
        }

        Status ps = jobs.poll(rec.id, rec);
        if (!ps.ok()) {
            return ps;
        }
        if (rec.state != JobState::running) {
            break;
        }
        if (deadline_expired()) {
            continue;
        }

        if (!any_progress) {
            int wait_ms = 10;
            if (deadline_seconds > 0) {
                const auto now_s = std::chrono::steady_clock::now();
                const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(wall_deadline - now_s).count();
                if (rem <= 0) {
                    continue;
                }
                wait_ms = static_cast<int>(std::min<long long>(rem, 20));
                if (wait_ms < 1) {
                    wait_ms = 1;
                }
            }
#if !defined(_WIN32)
            std::vector<struct pollfd> pfds;
            for (std::size_t k = 0; k < outputs.size(); ++k) {
                if (open[k]) {
                    struct pollfd pfd{};
                    pfd.fd = static_cast<int>(outputs[k].handle->get());
                    pfd.events = POLLIN;
                    pfds.push_back(pfd);
                }
            }
            if (!pfds.empty()) {
                (void)::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), wait_ms);
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
            }
#else
            bool waited = false;
            for (std::size_t k = 0; k < outputs.size(); ++k) {
                if (open[k]) {
                    std::size_t got = 0;
                    const Status rs =
                        core::platform::read_some_timeout(*outputs[k].handle, buf, sizeof buf, wait_ms, got);
                    if (rs.ok() && got > 0) {
                        (void)jobs.append_log(rec.id, std::string(buf, got), outputs[k].stream);
                    } else if (rs.ok() && got == 0) {
                        open[k] = false;
                    } else if (rs.code != Code::busy) {
                        open[k] = false;
                    }
                    waited = true;
                    break;
                }
            }
            if (!waited) {
                std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
            }
#endif
        }
    }

    out.truncated = rec.log_truncated;
    const std::string raw = jobs.tail_log(rec.id);
    out.output = redactor != nullptr ? redactor->redact(raw) : raw;
    if (rec.has_exit_status) {
        out.signaled = rec.exit_status.signaled;
        out.exit_code = rec.exit_status.code;
    }
    return Status{};
}

}  // namespace nexus::app::edges
