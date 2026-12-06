// nexus application, layer A7: nexus_own, post-quantum nexus_ssh, SEC-02 nexus_github, and scoped nexus_secrets.
#include "app/broker/ssh_github.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace nexus::app::broker {
namespace {

bool has_nul(std::string_view s) { return s.find('\0') != std::string_view::npos; }

void wipe_secret(std::string& s) {
    if (!s.empty()) {
        volatile char* p = &s[0];
        for (std::size_t i = 0; i < s.size(); ++i) p[i] = '\0';
        s.clear();
    }
}

bool valid_secret_name(std::string_view s) {
    if (s.empty() || s.size() > 128) return false;
    if (!std::isalnum(static_cast<unsigned char>(s.front()))) return false;
    for (const unsigned char c : s) {
        if (!std::isalnum(c) && c != '.' && c != '_' && c != ':' && c != '-') return false;
    }
    return s.find("..") == std::string_view::npos;
}

bool decode_next_utf8(std::string_view s, std::size_t& i, std::uint32_t& out_cp) {
    const unsigned char b = static_cast<unsigned char>(s[i]);
    std::size_t len = (b < 0x80u) ? 1 : ((b & 0xE0u) == 0xC0u) ? 2 : ((b & 0xF0u) == 0xE0u) ? 3 : ((b & 0xF8u) == 0xF0u) ? 4 : 0;
    if (len == 0 || i + len > s.size()) return false;
    std::uint32_t cp = (len == 1) ? b : (b & (0x7Fu >> len));
    for (std::size_t j = 1; j < len; ++j) {
        const unsigned char c = static_cast<unsigned char>(s[i + j]);
        if ((c & 0xC0u) != 0x80u) return false;
        cp = (cp << 6) | (c & 0x3Fu);
    }
    if ((len == 2 && cp < 0x80u) || (len == 3 && cp < 0x800u) || (len == 4 && cp < 0x10000u) ||
        (cp >= 0xD800u && cp <= 0xDFFFu) || cp > 0x10FFFFu) return false;
    i += len; out_cp = cp; return true;
}

bool is_bidi_or_ctrl(std::uint32_t cp) {
    return cp < 0x20u || cp == 0x7Fu || (cp >= 0x80u && cp <= 0x9Fu) || cp == 0x061Cu ||
           (cp >= 0x200Bu && cp <= 0x200Fu) || (cp >= 0x202Au && cp <= 0x202Eu) ||
           (cp >= 0x2066u && cp <= 0x2069u) || cp == 0xFEFFu;
}

bool valid_session_name(std::string_view name, std::string& why) {
    if (name.empty() || name.size() > 64) {
        why = "refused: session name must be 1..64 bytes";
        return false;
    }
    if (name.front() == ' ' || name.back() == ' ') {
        why = "refused: session name cannot have leading or trailing space";
        return false;
    }
    std::size_t i = 0;
    while (i < name.size()) {
        std::uint32_t cp = 0;
        if (!decode_next_utf8(name, i, cp)) {
            why = "refused: session name must be valid UTF-8";
            return false;
        }
        if (is_bidi_or_ctrl(cp)) {
            why = "refused: session name cannot contain control or BiDi characters";
            return false;
        }
        if (cp >= 'A' && cp <= 'Z') {
            why = "refused: session name must be lowercase";
            return false;
        }
    }
    return true;
}

bool valid_session_brief(std::string_view brief, std::string& why) {
    if (brief.empty() || brief.size() > 256u * 1024u) {
        why = "refused: brief must be non-empty and <= 256 KiB";
        return false;
    }
    bool has_non_ws = false;
    std::size_t i = 0;
    while (i < brief.size()) {
        std::uint32_t cp = 0;
        if (!decode_next_utf8(brief, i, cp)) {
            why = "refused: brief must be valid UTF-8";
            return false;
        }
        if (cp == 0u) {
            why = "refused: brief cannot contain NUL bytes";
            return false;
        }
        if (cp > ' ') has_non_ws = true;
    }
    if (!has_non_ws) {
        why = "refused: brief must not be whitespace-only";
        return false;
    }
    return true;
}

bool valid_ssh_name(std::string_view s) {
    if (s.empty() || s.size() > 128) return false;
    if (!std::isalnum(static_cast<unsigned char>(s.front()))) return false;
    for (const unsigned char c : s) {
        if (!std::isalnum(c) && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

bool has_path_part(std::string_view path, std::string_view part) {
    std::size_t pos = 0;
    while (pos <= path.size()) {
        const std::size_t slash = path.find('/', pos);
        const std::string_view token =
            path.substr(pos, slash == std::string_view::npos ? std::string_view::npos : slash - pos);
        if (token == part) return true;
        if (slash == std::string_view::npos) break;
        pos = slash + 1;
    }
    return false;
}

bool valid_until(std::string_view s) {
    if (s.empty()) return true;
    if (s.front() == '+') {
        if (s.size() < 3 || s.size() > 8) return false;
        if (s.back() != 'm' && s.back() != 'h') return false;
        if (s[1] < '1' || s[1] > '9') return false;
        for (std::size_t i = 1; i + 1 < s.size(); ++i) {
            if (s[i] < '0' || s[i] > '9') return false;
        }
        return true;
    }
    if (s.size() == 20 && s[4] == '-' && s[7] == '-' && s[10] == 'T' && s[13] == ':' && s[16] == ':' &&
        s[19] == 'Z') {
        for (std::size_t i = 0; i < s.size(); ++i) {
            if (i == 4 || i == 7 || i == 10 || i == 13 || i == 16 || i == 19) continue;
            if (s[i] < '0' || s[i] > '9') return false;
        }
        return true;
    }
    return false;
}

bool check_unknown_keys(const JsonValue& obj, const std::set<std::string_view>& allowed,
                        const std::set<std::string_view>& spoof_keys, std::string& why) {
    if (!obj.is_object()) {
        why = "arguments must be a JSON object";
        return false;
    }
    for (const auto& kv : obj.object_val) {
        if (spoof_keys.count(kv.first)) {
            why = "REFUSED: forbidden identity/credential selector key '" + kv.first +
                  "'; caller identity is bound by server session";
            return false;
        }
        if (!allowed.count(kv.first)) {
            why = "unknown argument key '" + kv.first + "'";
            return false;
        }
    }
    return true;
}

std::string join_strings(const std::vector<std::string>& items, const char* sep) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out += sep;
        out += items[i];
    }
    return out;
}

std::string ssh_job_key(const std::string& ai, const std::string& host, const std::string& job) {
    return ai + "|" + host + "|" + job;
}

std::string extract_job_id(std::string_view out_text) {
    const std::size_t at = out_text.find("JOB_ID:");
    if (at == std::string_view::npos) return {};
    std::size_t i = at + 7;
    std::string id;
    while (i < out_text.size()) {
        const unsigned char c = static_cast<unsigned char>(out_text[i]);
        if (std::isalnum(c) || c == '-' || c == '_') {
            id.push_back(static_cast<char>(c));
            ++i;
        } else {
            break;
        }
    }
    return id;
}

BrokerInfraResult make_ok(std::string action, std::string target, std::string cap, AccessDomain dom,
                          std::vector<std::string> keys, std::string text) {
    return BrokerInfraResult{true, false, std::move(text), std::move(cap), std::move(target), std::move(action), dom,
                             std::move(keys)};
}

BrokerInfraResult make_refusal(std::string action, std::string target, std::string cap, AccessDomain dom,
                               std::vector<std::string> keys, std::string reason) {
    BrokerInfraResult r;
    r.ok = false;
    r.refused = true;
    r.action = std::move(action);
    r.target = std::move(target);
    r.capability = std::move(cap);
    r.domain = dom;
    r.key_names = std::move(keys);
    r.text = std::move(reason);
    return r;
}

std::vector<std::string> clean_ssh_env(const std::vector<std::string>& inherited, const std::string& agent_sock,
                                       const std::vector<std::string>& key_names) {
    std::vector<std::string> env;
    bool has_path = false;
    for (const std::string& e : inherited) {
        if (e.find('=') == std::string::npos) continue;
        if (e.rfind("SSH_", 0) == 0 || e.rfind("NEXUS_SSH_", 0) == 0) continue;
        if (e.rfind("PATH=", 0) == 0) has_path = true;
        env.push_back(e);
    }
    if (!has_path) env.emplace_back("PATH=/usr/bin:/bin");
    env.push_back("SSH_AUTH_SOCK=" + agent_sock);
    env.push_back("NEXUS_SSH_VAULT_KEYS=" + join_strings(key_names, ","));
    return env;
}

std::vector<std::string> clean_gh_env(const std::vector<std::string>& inherited, const BrokerDirectory& dir) {
    std::vector<std::string> env;
    for (const std::string& e : inherited) {
        const auto eq = e.find('=');
        if (eq == std::string::npos) continue;
        const std::string_view name(e.data(), eq);
        if (name.rfind("GH_", 0) == 0 || name.rfind("GITHUB_", 0) == 0 || name == "XDG_DATA_HOME" ||
            name == "XDG_STATE_HOME" || name == "NO_COLOR" || name == "BROWSER" || name == "EDITOR") {
            continue;
        }
        env.push_back(e);
    }
    const std::string cfg = dir.github_config_dir.empty() ? "/tmp/nexus-gh-empty" : dir.github_config_dir;
    env.push_back("GH_CONFIG_DIR=" + cfg);
    env.push_back("XDG_DATA_HOME=" + cfg);
    env.push_back("XDG_STATE_HOME=" + cfg);
    env.push_back("GH_PROMPT_DISABLED=1");
    env.push_back("GH_BROWSER=false");
    env.push_back("BROWSER=/usr/bin/false");
    env.push_back("GH_EDITOR=false");
    env.push_back("NO_COLOR=1");
    if (!dir.github_secret_name.empty()) env.push_back("NEXUS_GITHUB_TOKEN_KEY=" + dir.github_secret_name);
    return env;
}

std::string env_key_name(std::string_view entry) {
    const auto eq = entry.find('=');
    return eq == std::string_view::npos ? std::string() : std::string(entry.substr(0, eq));
}

}  // namespace

bool OwnedWorkLedger::declare(const std::string& ai_name, const std::string& what, const std::string& until,
                              const std::string& how_to_stop, std::string& out_id, std::string& why) {
    out_id.clear();
    why.clear();
    if (ai_name.empty()) {
        why = "empty caller ai";
        return false;
    }
    if (what.empty() || what.size() > 200) {
        why = "what must be 1 to 200 bytes";
        return false;
    }
    if (!valid_until(until)) {
        why = "until must match +<N>m/+<N>h or UTC YYYY-MM-DDTHH:MM:SSZ";
        return false;
    }
    if (how_to_stop.size() > 400) {
        why = "how_to_stop must be at most 400 bytes";
        return false;
    }
    std::lock_guard<std::mutex> lock(mu_);
    out_id = "own-" + std::to_string(++next_id_);
    items_.push_back(OwnedWorkItem{out_id, ai_name, what, until, how_to_stop});
    return true;
}

bool OwnedWorkLedger::release(const std::string& ai_name, const std::string& id, std::string& why) {
    why.clear();
    if (id.rfind("own-", 0) != 0) {
        why = "id must match own-<n>";
        return false;
    }
    std::lock_guard<std::mutex> lock(mu_);
    for (auto it = items_.begin(); it != items_.end(); ++it) {
        if (it->id == id) {
            if (it->ai_name != ai_name) {
                why = "REFUSED: work item " + id + " is owned by another AI";
                return false;
            }
            items_.erase(it);
            return true;
        }
    }
    why = "unknown work item " + id;
    return false;
}

std::vector<OwnedWorkItem> OwnedWorkLedger::list(const std::string& ai_name) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<OwnedWorkItem> out;
    for (const auto& item : items_) {
        if (item.ai_name == ai_name) out.push_back(item);
    }
    return out;
}

void OwnedWorkLedger::link_ssh_job(const std::string& ai_name, const std::string& host, const std::string& job_id,
                                   const std::string& own_id) {
    std::lock_guard<std::mutex> lock(mu_);
    ssh_jobs_[ssh_job_key(ai_name, host, job_id)] = own_id;
}

bool OwnedWorkLedger::take_ssh_job_own_id(const std::string& ai_name, const std::string& host, const std::string& job_id,
                                          std::string& out_own_id) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = ssh_jobs_.find(ssh_job_key(ai_name, host, job_id));
    if (it == ssh_jobs_.end()) return false;
    out_own_id = it->second;
    ssh_jobs_.erase(it);
    return true;
}

BrokerInfraResult handle_own(const CallerContext& caller, const JsonValue& args, OwnedWorkLedger& ledger) {
    static const std::set<std::string_view> allowed = {"action", "id", "what", "until", "how_to_stop"};
    static const std::set<std::string_view> spoof = {"ai", "owner", "as"};
    std::string why;
    if (!check_unknown_keys(args, allowed, spoof, why)) {
        return make_refusal("", "", "own", caller.access_domain(), {}, why);
    }
    std::string action;
    if (!args.get_string("action", action)) {
        return make_refusal("", "", "own", caller.access_domain(), {}, "nexus_own: action is required");
    }
    if (action == "declare") {
        std::string what, until, how;
        args.get_string("what", what);
        args.get_string("until", until);
        args.get_string("how_to_stop", how);
        std::string id;
        if (!ledger.declare(caller.ai_name, what, until, how, id, why)) {
            return make_refusal(action, "", "own.declare", caller.access_domain(), {}, "REFUSED: " + why);
        }
        return make_ok(action, id, "own.declare", caller.access_domain(), {}, "Declared " + id + ": " + what);
    }
    if (action == "release") {
        std::string id;
        args.get_string("id", id);
        if (!ledger.release(caller.ai_name, id, why)) {
            return make_refusal(action, id, "own.release", caller.access_domain(), {}, why);
        }
        return make_ok(action, id, "own.release", caller.access_domain(), {}, "Released " + id);
    }
    if (action == "list") {
        const auto items = ledger.list(caller.ai_name);
        BrokerInfraResult ok;
        ok.ok = true;
        ok.action = action;
        ok.capability = "own.list";
        ok.domain = caller.access_domain();
        if (items.empty()) {
            ok.text = "In flight for " + caller.ai_name + ": (none)";
        } else {
            ok.text = "In flight for " + caller.ai_name + ":\n";
            for (const auto& it : items) {
                ok.text += "- " + it.id + ": " + it.what;
                if (!it.until.empty()) ok.text += " (until " + it.until + ")";
                if (!it.how_to_stop.empty()) ok.text += " [stop: " + it.how_to_stop + "]";
                ok.text += "\n";
            }
        }
        return ok;
    }
    return make_refusal(action, "", "own", caller.access_domain(), {}, "nexus_own: unknown action '" + action + "'");
}

BrokerInfraResult handle_ssh(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                             const BrokerDirectory& dir, ProcessRunner& runner, OwnedWorkLedger& ledger,
                             const std::vector<std::string>& inherited_env) {
    static const std::set<std::string_view> allowed = {"action", "host", "command", "job", "timeoutSeconds", "path",
                                                       "remote"};
    static const std::set<std::string_view> spoof = {"ai", "user", "login", "key", "identity", "identity_file",
                                                       "ssh_auth_sock", "as", "from"};
    std::string why;
    if (!check_unknown_keys(args, allowed, spoof, why)) {
        return make_refusal("", "", "ssh", caller.access_domain(), {}, why);
    }
    std::string action, host, command, job, path, remote;
    if (!args.get_string("action", action) || !args.get_string("host", host)) {
        return make_refusal(action, host, "ssh", caller.access_domain(), {}, "nexus_ssh: action and host are required");
    }
    args.get_string("command", command);
    args.get_string("job", job);
    args.get_string("path", path);
    args.get_string("remote", remote);
    std::int64_t timeout_s = (action == "copy_to" || action == "copy_from") ? 600 : 150;
    if (const JsonValue* tv = args.find("timeoutSeconds")) {
        if (!tv->is_int() || tv->int_val < 0 || tv->int_val > 3600) {
            return make_refusal(action, host, "ssh", caller.access_domain(), {}, "nexus_ssh: timeoutSeconds must be 0..3600");
        }
        timeout_s = tv->int_val;
    }
    if (has_nul(host) || has_nul(command) || has_nul(job) || has_nul(path) || has_nul(remote)) {
        return make_refusal(action, host, "ssh", caller.access_domain(), {}, "nexus_ssh: NUL byte rejected");
    }
    if (!valid_ssh_name(host)) {
        return make_refusal(action, host, "ssh", caller.access_domain(), {}, "nexus_ssh: invalid fleet host name");
    }
    if (action == "run") {
        if (command.empty()) return make_refusal(action, host, "ssh.run", caller.access_domain(), {}, "nexus_ssh: command required");
    } else if (action == "wait") {
        if (job.empty()) return make_refusal(action, host, "ssh.wait", caller.access_domain(), {}, "nexus_ssh: job required");
    } else if (action == "copy_to" || action == "copy_from") {
        if (path.empty() || remote.empty() || remote.front() == '-' || has_path_part(path, ".git") ||
            has_path_part(path, "..")) {
            return make_refusal(action, host, "ssh." + action, caller.access_domain(), {}, "nexus_ssh: valid local path and remote path required (outside .git)");
        }
    } else {
        return make_refusal(action, host, "ssh", caller.access_domain(), {}, "nexus_ssh: action must be run, wait, copy_to, or copy_from");
    }

    PolicyQuery pq{caller, "nexus_ssh", action, host, action == "copy_to" || action == "run", args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) {
        return make_refusal(action, host, dec.capability, dec.domain, dec.key_names, dec.reason);
    }

    const auto it = dir.ssh_hosts.find(host);
    if (it == dir.ssh_hosts.end()) {
        return make_refusal(action, host, dec.capability, dec.domain, dec.key_names, "SSH REFUSED: host '" + host + "' not registered");
    }
    const SshHostEntry& entry = it->second;
    const std::string login = entry.user_override.empty() ? caller.ai_name : entry.user_override;
    const std::string known_hosts = dir.known_hosts_path.empty() ? "/tmp/nexus-known-hosts" : dir.known_hosts_path;
    const std::string agent_sock = dir.broker_agent_socket.empty() ? "/tmp/nexus-broker-agent.sock" : dir.broker_agent_socket;

    CommandSpec spec;
    const bool is_scp = (action == "copy_to" || action == "copy_from");
    spec.program = is_scp ? "/usr/bin/scp" : "/usr/bin/ssh";
    spec.argv.push_back(spec.program);
    if (is_scp) spec.argv.emplace_back("-q");
    const std::vector<std::pair<const char*, std::string>> opts = {
        {"IdentitiesOnly=", "yes"},
        {"IdentityAgent=", agent_sock},
        {"BatchMode=", "yes"},
        {"StrictHostKeyChecking=", "yes"},
        {"UserKnownHostsFile=", known_hosts},
        {"GlobalKnownHostsFile=", "/dev/null"},
        {"UpdateHostKeys=", "no"},
        {"ClearAllForwardings=", "yes"},
        {"ForwardAgent=", "no"},
        {"ForwardX11=", "no"},
        {"PermitLocalCommand=", "no"},
        {"ControlMaster=", "no"},
        {"ControlPath=", "none"},
        {"KexAlgorithms=", kPqSshKex},
        {"Ciphers=", kPqSshCiphers},
        {"HostKeyAlgorithms=", kPqSshHostKeys},
        {"PubkeyAcceptedAlgorithms=", kPqSshHostKeys},
        {"User=", login},
    };
    spec.argv.emplace_back("-F");
    spec.argv.emplace_back("/dev/null");
    for (const auto& kv : opts) {
        spec.argv.emplace_back("-o");
        spec.argv.push_back(std::string(kv.first) + kv.second);
    }
    if (!entry.host_key_alias.empty()) {
        spec.argv.emplace_back("-o");
        spec.argv.push_back("HostKeyAlias=" + entry.host_key_alias);
    }
    spec.argv.emplace_back("--");
    const std::string dest = entry.address.empty() ? entry.host : entry.address;
    if (action == "run") {
        spec.argv.push_back(dest);
        spec.argv.push_back(command);
    } else if (action == "wait") {
        spec.argv.push_back(dest);
        spec.argv.push_back("nexus-ssh-wait --job " + job);
    } else if (action == "copy_to") {
        spec.argv.push_back(path);
        spec.argv.push_back(dest + ":" + remote);
    } else {
        spec.argv.push_back(dest + ":" + remote);
        spec.argv.push_back(path);
    }

    if (!verify_pq_ssh_argv(spec.argv, why)) {
        return make_refusal(action, host, dec.capability, dec.domain, dec.key_names, why);
    }
    spec.env = clean_ssh_env(inherited_env, agent_sock, dec.key_names);

    const CommandOutput out = runner.run(spec, static_cast<int>(timeout_s), {});
    if (!out.spawn_error.empty()) {
        return BrokerInfraResult{false, false, "SSH ERROR: " + out.spawn_error, dec.capability, host, action,
                                 dec.domain, dec.key_names};
    }

    std::string body = out.stdout_text;
    if (!out.stderr_text.empty()) {
        if (!body.empty() && body.back() != '\n') body.push_back('\n');
        body += out.stderr_text;
    }

    if (action == "run") {
        std::string detected_job = extract_job_id(body);
        if (out.timed_out && detected_job.empty()) detected_job = "ssh-" + host + "-bg";
        if (!detected_job.empty()) {
            std::string own_id, own_err;
            if (ledger.declare(caller.ai_name, "ssh " + host + ": " + command.substr(0, 120), "+2h",
                               "nexus_ssh wait/stop on " + host + " job " + detected_job, own_id, own_err)) {
                ledger.link_ssh_job(caller.ai_name, host, detected_job, own_id);
                if (!body.empty() && body.back() != '\n') body.push_back('\n');
                body += "[nexus_own declared: " + own_id + " for ssh job " + detected_job + "]";
            }
        }
    } else if (action == "wait" && !out.timed_out && out.exit_code == 0) {
        std::string linked_own;
        if (ledger.take_ssh_job_own_id(caller.ai_name, host, job, linked_own)) {
            std::string rel_err;
            if (ledger.release(caller.ai_name, linked_own, rel_err)) {
                if (!body.empty() && body.back() != '\n') body.push_back('\n');
                body += "[nexus_own released: " + linked_own + "]";
            }
        }
    }

    BrokerInfraResult res;
    res.ok = !out.timed_out && out.exit_code == 0;
    res.action = action;
    res.target = host;
    res.capability = dec.capability;
    res.domain = dec.domain;
    res.key_names = dec.key_names;
    res.text = body + (body.empty() || body.back() == '\n' ? "" : "\n") +
               "Exit " + std::to_string(out.exit_code) + (out.timed_out ? " (timed out)" : "");
    return res;
}

BrokerInfraResult handle_github(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                const BrokerDirectory& dir, ProcessRunner& runner,
                                const std::vector<std::string>& inherited_env) {
    static const std::set<std::string_view> allowed = {"args", "timeoutSeconds"};
    static const std::set<std::string_view> spoof = {"ai", "token", "gh_token", "github_token", "as", "credential"};
    std::string why;
    if (!check_unknown_keys(args, allowed, spoof, why)) {
        return make_refusal("", "", "github", caller.access_domain(), {}, why);
    }
    const JsonValue* arr = args.find("args");
    if (arr == nullptr || !arr->is_array() || arr->array_val.empty()) {
        return make_refusal("", "", "github", caller.access_domain(), {}, "nexus_github: non-empty args array required");
    }
    std::vector<std::string> gh_args;
    for (const auto& item : arr->array_val) {
        if (!item.is_string() || item.string_val.empty() || has_nul(item.string_val)) {
            return make_refusal("", "", "github", caller.access_domain(), {}, "nexus_github: every arg must be a non-empty string");
        }
        gh_args.push_back(item.string_val);
    }
    int timeout_s = 600;
    if (const JsonValue* tv = args.find("timeoutSeconds")) {
        if (!tv->is_int() || tv->int_val < 1 || tv->int_val > 3600) {
            return make_refusal(gh_args[0], "", "github", caller.access_domain(), {}, "nexus_github: timeoutSeconds must be 1..3600");
        }
        timeout_s = static_cast<int>(tv->int_val);
    }

    std::string repo;
    bool writes = false;
    if (const std::string floor_err = github_security_floor(gh_args, repo, writes); !floor_err.empty()) {
        return make_refusal(gh_args[0], repo, "github." + gh_args[0], caller.access_domain(), {}, floor_err);
    }

    PolicyQuery pq{caller, "nexus_github", gh_args[0], repo, writes, args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) {
        return make_refusal(gh_args[0], repo, dec.capability, dec.domain, dec.key_names, dec.reason);
    }

    CommandSpec spec;
    spec.program = "/usr/bin/gh";
    spec.argv.push_back("gh");
    spec.argv.insert(spec.argv.end(), gh_args.begin(), gh_args.end());
    spec.env = clean_gh_env(inherited_env, dir);

    const CommandOutput out = runner.run(spec, timeout_s, {});
    if (!out.spawn_error.empty()) {
        return BrokerInfraResult{false, false, "GITHUB ERROR: " + out.spawn_error, dec.capability, repo, gh_args[0],
                                 dec.domain, dec.key_names};
    }
    std::string text = out.stdout_text;
    if (!out.stderr_text.empty()) {
        if (!text.empty() && text.back() != '\n') text.push_back('\n');
        text += out.stderr_text;
    }
    BrokerInfraResult res;
    res.ok = !out.timed_out && out.exit_code == 0;
    res.action = gh_args[0];
    res.target = repo;
    res.capability = dec.capability;
    res.domain = dec.domain;
    res.key_names = dec.key_names;
    res.text = text.empty() ? ("Exit " + std::to_string(out.exit_code)) : text;
    return res;
}

BrokerInfraResult handle_secrets(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                 const BrokerDirectory& dir, ProcessRunner& runner,
                                 const std::vector<std::string>& inherited_env, VaultPromptHost* vault_prompt,
                                 VaultSecretStore* vault_store, SecretRedactor* redactor) {
    static const std::set<std::string_view> allowed = {"action", "name", "seat", "publicKey", "names", "only",
                                                       "command", "cwd", "timeoutSeconds"};
    static const std::set<std::string_view> spoof = {"ai", "account", "owner", "session_id", "is_admin", "admin"};
    std::string why;
    if (!check_unknown_keys(args, allowed, spoof, why)) {
        return make_refusal("", "", "secrets", caller.access_domain(), {}, why);
    }
    std::string action;
    if (!args.get_string("action", action)) {
        return make_refusal("", "", "secrets", caller.access_domain(), {}, "nexus_secrets: action required");
    }
    if (action != "names" && action != "init" && action != "seat add" && action != "seat list" &&
        action != "seat remove" && action != "set" && action != "grant" && action != "exec") {
        return make_refusal(action, "", "secrets." + action, caller.access_domain(), {}, "nexus_secrets: unsupported action '" + action + "'");
    }

    std::string target;
    args.get_string("name", target);
    PolicyQuery pq{caller, "nexus_secrets", action, target, action == "exec", args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) {
        return make_refusal(action, target, dec.capability, dec.domain, dec.key_names, dec.reason);
    }

    if (action == "names") {
        return make_ok(action, "", dec.capability, dec.domain, {},
                       dir.known_secret_names.empty() ? "(no configured secret names)" : join_strings(dir.known_secret_names, "\n"));
    }

    if (action == "exec") {
        const JsonValue* cmd_val = args.find("command");
        if (cmd_val == nullptr || !cmd_val->is_array() || cmd_val->array_val.empty()) {
            return make_refusal(action, target, dec.capability, dec.domain, {}, "nexus_secrets exec: non-empty command array required");
        }
        std::vector<std::string> argv;
        for (const auto& item : cmd_val->array_val) {
            if (!item.is_string() || item.string_val.empty() || has_nul(item.string_val)) {
                return make_refusal(action, target, dec.capability, dec.domain, {}, "nexus_secrets exec: invalid command element");
            }
            argv.push_back(item.string_val);
        }
        std::vector<std::string> only;
        if (const JsonValue* ov = args.find("only")) {
            if (!ov->is_array()) {
                return make_refusal(action, target, dec.capability, dec.domain, {}, "nexus_secrets exec: only must be array of secret names");
            }
            for (const auto& s : ov->array_val) {
                if (!s.is_string() || s.string_val.empty()) {
                    return make_refusal(action, target, dec.capability, dec.domain, {}, "nexus_secrets exec: invalid secret name in only");
                }
                only.push_back(s.string_val);
            }
        }
        int timeout_s = 120;
        if (const JsonValue* tv = args.find("timeoutSeconds")) {
            if (!tv->is_int() || tv->int_val < 1 || tv->int_val > 3600) {
                return make_refusal(action, target, dec.capability, dec.domain, {}, "nexus_secrets exec: timeoutSeconds must be 1..3600");
            }
            timeout_s = static_cast<int>(tv->int_val);
        }
        CommandSpec spec;
        spec.program = argv[0];
        spec.argv = std::move(argv);
        args.get_string("cwd", spec.cwd);
        for (const std::string& e : inherited_env) {
            const std::string k = env_key_name(e);
            if (!k.empty()) spec.env.push_back(e);
        }
        if (!only.empty()) spec.env.push_back("NEXUS_SECRETS_ONLY=" + join_strings(only, ","));

        const CommandOutput out = runner.run(spec, timeout_s, {});
        std::string body = out.stdout_text;
        if (!out.stderr_text.empty()) {
            if (!body.empty() && body.back() != '\n') body.push_back('\n');
            body += out.stderr_text;
        }
        if (!body.empty() && body.back() != '\n') body.push_back('\n');
        body += "SECRETS EXEC EXIT " + std::to_string(out.exit_code);
        return BrokerInfraResult{!out.timed_out && out.exit_code == 0, false, body, dec.capability, target, action,
                                 dec.domain, only};
    }

    if (action == "set") {
        if (!valid_secret_name(target)) {
            return make_refusal(action, target, dec.capability, dec.domain, {}, "refused: invalid secret name for nexus_secrets set");
        }
        if (vault_prompt == nullptr) {
            return make_refusal(action, target, dec.capability, dec.domain, {}, "refused: window vault prompt unavailable");
        }
        const std::string& acct = caller.bound_account();
        const std::string vault_path = "vault/" + caller.ai_name + "/" + acct;
        VaultPromptRequest req{caller.ai_name, acct, caller.session_id, target, vault_path};
        VaultPromptAnswer ans = vault_prompt->prompt_secret(req);
        if (!ans.secret_value.empty() && redactor != nullptr) {
            redactor->register_secret(ans.secret_value);
        }
        switch (ans.outcome) {
            case VaultPromptOutcome::Cancelled:
                wipe_secret(ans.secret_value);
                return make_refusal(action, target, dec.capability, dec.domain, {}, "cancelled");
            case VaultPromptOutcome::Refused:
                wipe_secret(ans.secret_value);
                return make_refusal(action, target, dec.capability, dec.domain, {},
                                    "refused: " + (ans.reason.empty() ? "prompt refused" : ans.reason));
            case VaultPromptOutcome::Stored: {
                if (ans.secret_value.empty()) {
                    wipe_secret(ans.secret_value);
                    return make_refusal(action, target, dec.capability, dec.domain, {}, "refused: empty secret value");
                }
                if (vault_store == nullptr) {
                    wipe_secret(ans.secret_value);
                    return make_refusal(action, target, dec.capability, dec.domain, {}, "refused: vault store unavailable");
                }
                std::string store_err;
                const bool wrote = vault_store->write_secret(vault_path, target, ans.secret_value, store_err);
                wipe_secret(ans.secret_value);
                if (!wrote) {
                    return make_refusal(action, target, dec.capability, dec.domain, {},
                                        "refused: " + (store_err.empty() ? "vault write failed" : store_err));
                }
                return BrokerInfraResult{true, false, "stored", dec.capability, target, action, dec.domain, {target}};
            }
        }
        wipe_secret(ans.secret_value);
        return make_refusal(action, target, dec.capability, dec.domain, {}, "refused: unexpected prompt outcome");
    }

    return make_ok(action, target, dec.capability, dec.domain, {}, "nexus_secrets " + action + ": ok");
}

BrokerInfraResult handle_session_open(const CallerContext& caller, const JsonValue& args,
                                      const PolicyEvaluator& policy, SessionManagerHost* session_host) {
    static const std::set<std::string_view> allowed = {"name", "brief"};
    static const std::set<std::string_view> spoof = {
        "ai", "account", "owner", "session_id", "is_admin", "admin", "is_child", "focus_steal",
        "auto_close_on_turn_end",
    };
    std::string why;
    if (!check_unknown_keys(args, allowed, spoof, why)) {
        return make_refusal("open", "", "session.open", caller.access_domain(), {}, why);
    }
    std::string name;
    if (!args.get_string("name", name) || !valid_session_name(name, why)) {
        return make_refusal("open", name, "session.open", caller.access_domain(), {},
                            why.empty() ? "refused: name string is required" : why);
    }
    std::string brief;
    if (!args.get_string("brief", brief) || !valid_session_brief(brief, why)) {
        return make_refusal("open", name, "session.open", caller.access_domain(), {},
                            why.empty() ? "refused: brief string is required" : why);
    }
    PolicyQuery pq{caller, "nexus_session_open", "open", name, true, args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) {
        return make_refusal("open", name, dec.capability, dec.domain, dec.key_names, dec.reason);
    }
    if (session_host == nullptr) {
        return make_refusal("open", name, dec.capability, dec.domain, {}, "refused: session manager host unavailable");
    }
    SessionOpenRequest req;
    req.ai = caller.ai_name;
    req.account = caller.bound_account();
    req.parent_session_id = caller.session_id;
    req.name = name;
    req.brief = brief;
    req.focus_steal = false;
    req.auto_close_on_turn_end = false;
    const SessionOpenResult res = session_host->open_secondary_session(req);
    if (!res.ok || res.session_id.empty() || has_nul(res.session_id)) {
        return make_refusal("open", name, dec.capability, dec.domain, {},
                            "refused: " + (res.error.empty() ? "failed to open secondary session" : res.error));
    }
    return BrokerInfraResult{true, false, "opened session " + res.session_id + " (" + name + ")", dec.capability,
                             res.session_id, "open", dec.domain, {}};
}

}  // namespace nexus::app::broker
