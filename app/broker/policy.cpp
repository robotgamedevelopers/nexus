// nexus application, layer A7: access domains, PQ-crypto verification, owner key isolation, GitHub floor, redactor.
#include "app/broker/policy.h"

#include <algorithm>
#include <array>
#include <cctype>

namespace nexus::app::broker {
namespace {

std::string to_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool valid_ai_token(std::string_view s) {
    if (s.empty() || s.size() > 64) return false;
    const unsigned char f = static_cast<unsigned char>(s.front());
    if (!std::isalnum(f)) return false;
    for (const unsigned char c : s) {
        if (!std::isalnum(c) && c != '_' && c != '-' && c != '.') return false;
    }
    return true;
}

std::string upper_secret_ai(std::string_view ai) {
    std::string out;
    out.reserve(ai.size());
    for (const unsigned char c : ai) {
        if (std::isalnum(c)) out.push_back(static_cast<char>(std::toupper(c)));
        else out.push_back('_');
    }
    return out;
}

bool is_allowed_pq_kex(std::string_view kex) {
    static constexpr std::array<const char*, 7> kAllowed = {
        "x25519mlkem768",
        "mlkem768x25519",
        "mlkem768",
        "mlkem1024",
        "secp256r1mlkem768",
        "secp384r1mlkem1024",
        "sntrup761x25519",
    };
    const std::string low = to_lower(kex);
    for (const char* item : kAllowed) {
        if (low == item) return true;
    }
    return false;
}

bool is_allowed_256_aead(std::string_view cipher) {
    static constexpr std::array<const char*, 4> kAllowed = {
        "tls_aes_256_gcm_sha384",
        "tls_chacha20_poly1305_sha256",
        "aes_256_gcm",
        "chacha20_poly1305",
    };
    const std::string low = to_lower(cipher);
    for (const char* item : kAllowed) {
        if (low == item) return true;
    }
    return false;
}

bool has_option(const std::vector<std::string>& argv, std::string_view needle) {
    for (const auto& arg : argv) {
        if (arg == needle) return true;
    }
    return false;
}

std::string strip_token_prefix(std::string_view text, std::string_view prefix) {
    std::string out;
    out.reserve(text.size());
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t at = text.find(prefix, pos);
        if (at == std::string_view::npos) {
            out.append(text.substr(pos));
            break;
        }
        out.append(text.substr(pos, at - pos));
        out.append(prefix);
        std::size_t end = at + prefix.size();
        bool saw_tok = false;
        while (end < text.size()) {
            const unsigned char c = static_cast<unsigned char>(text[end]);
            if (std::isalnum(c) || c == '_' || c == '-' || c == '.' || c == '+' || c == '/' || c == '=') {
                saw_tok = true;
                ++end;
            } else {
                break;
            }
        }
        if (saw_tok) out.append("<REDACTED>");
        pos = end;
    }
    return out;
}

void strip_control_and_bidi(std::string& text) {
    std::string clean;
    clean.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char b = static_cast<unsigned char>(text[i]);
        if (b < 0x20u) {
            clean.push_back((b == '\n' || b == '\t') ? static_cast<char>(b) : ' ');
            ++i;
            continue;
        }
        if (b == 0x7Fu) {
            ++i;
            continue;
        }
        // Strip UTF-8 C1 controls (U+0080..009F) and Bidi/LS/PS characters (U+200E..200F, U+2028..202E, U+2066..2069).
        if (b == 0xC2u && i + 1 < text.size()) {
            const unsigned char b1 = static_cast<unsigned char>(text[i + 1]);
            if (b1 >= 0x80u && b1 <= 0x9Fu) {
                i += 2;
                continue;
            }
        }
        if (b == 0xE2u && i + 2 < text.size()) {
            const unsigned char b1 = static_cast<unsigned char>(text[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(text[i + 2]);
            if (b1 == 0x80u && ((b2 == 0x8Eu || b2 == 0x8Fu) || (b2 >= 0xA8u && b2 <= 0xAEu))) {
                i += 3;
                continue;
            }
            if (b1 == 0x81u && (b2 >= 0xA6u && b2 <= 0xA9u)) {
                i += 3;
                continue;
            }
        }
        clean.push_back(static_cast<char>(b));
        ++i;
    }
    text.swap(clean);
}

std::string extract_repo_owner(std::string_view repo) {
    const std::size_t slash = repo.find('/');
    return slash == std::string_view::npos ? std::string() : to_lower(repo.substr(0, slash));
}

}  // namespace

const char* access_domain_name(AccessDomain domain) {
    return domain == AccessDomain::mas_bandwidth ? "mas-bandwidth" : "robotgamedevelopers";
}

AccessDomain classify_access_domain(std::string_view workspace_org) {
    if (workspace_org == "mas-bandwidth") return AccessDomain::mas_bandwidth;
    return AccessDomain::robotgamedevelopers;
}

bool CallerContext::is_valid() const {
    const std::string& acct = bound_account();
    return valid_ai_token(ai_name) && !owner.empty() && !session_id.empty() &&
           valid_ai_token(acct);
}

bool verify_pq_tls(const PqTlsSessionInfo& info, std::string& why) {
    why.clear();
    if (!info.peer_verified) {
        why = "PQ-TLS refused: peer certificate verification required";
        return false;
    }
    if (info.tls_version != "TLSv1.3") {
        why = "PQ-TLS refused: requires TLSv1.3, got '" + info.tls_version + "'";
        return false;
    }
    if (!is_allowed_pq_kex(info.kex)) {
        why = "PQ-TLS refused: classical or unknown key exchange '" + info.kex +
              "' rejected (requires post-quantum hybrid X25519MLKEM768/MLKEM)";
        return false;
    }
    if (!is_allowed_256_aead(info.cipher)) {
        why = "PQ-TLS refused: cipher '" + info.cipher + "' rejected (requires 256-bit AEAD)";
        return false;
    }
    return true;
}

bool verify_pq_ssh_argv(const std::vector<std::string>& argv, std::string& why) {
    why.clear();
    if (!has_option(argv, "/dev/null") || !has_option(argv, "IdentitiesOnly=yes") ||
        !has_option(argv, "BatchMode=yes") || !has_option(argv, "StrictHostKeyChecking=yes") ||
        !has_option(argv, "ForwardAgent=no") || !has_option(argv, "ClearAllForwardings=yes")) {
        why = "PQ-SSH refused: missing mandatory SSH isolation options";
        return false;
    }
    if (!has_option(argv, std::string("KexAlgorithms=") + kPqSshKex)) {
        why = "PQ-SSH refused: missing post-quantum KexAlgorithms";
        return false;
    }
    if (!has_option(argv, std::string("Ciphers=") + kPqSshCiphers)) {
        why = "PQ-SSH refused: missing 256-bit AEAD SSH Ciphers";
        return false;
    }
    return true;
}

bool resolve_ssh_keys(const CallerContext& caller, std::vector<std::string>& out_keys, std::string& why) {
    out_keys.clear();
    why.clear();
    if (!caller.is_valid()) {
        why = "CREDENTIAL REFUSED: invalid server caller identity";
        return false;
    }
    const std::string tag = upper_secret_ai(caller.ai_name);
    const AccessDomain domain = caller.access_domain();
    out_keys.push_back("ID_" + tag);
    // Owner + mas-bandwidth domain unlocks both robot and mas keys (mas reads robot, never the reverse).
    if (to_lower(caller.owner) == "glenn" && domain == AccessDomain::mas_bandwidth) {
        out_keys.push_back("ID_" + tag + "_MAS");
    }
    return true;
}

std::string github_security_floor(const std::vector<std::string>& args, std::string& out_repo, bool& out_writes) {
    out_repo.clear();
    out_writes = false;
    if (args.empty()) return "SEC-02 REFUSED: provide gh subcommand arguments";

    static constexpr std::array<const char*, 12> kBlockedTop = {
        "auth", "config", "secret", "variable", "ssh-key", "gpg-key",
        "codespace", "extension", "extensions", "ext", "alias", "gist",
    };
    const std::string cmd0 = to_lower(args[0]);
    for (const char* b : kBlockedTop) {
        if (cmd0 == b) {
            return "SEC-02 REFUSED: gh " + args[0] + " cannot run via broker because it reaches credentials or config";
        }
    }

    if (args.size() >= 2) {
        const std::string cmd1 = to_lower(args[1]);
        const std::string pair = cmd0 + " " + cmd1;
        static constexpr std::array<const char*, 16> kBlockedPairs = {
            "pr checkout", "issue develop", "run download", "release download", "release verify-asset",
            "repo clone", "repo fork", "repo sync", "repo create", "repo edit", "repo rename",
            "repo archive", "repo delete", "repo deploy-key", "repo autolink", "repo set-default",
        };
        for (const char* bp : kBlockedPairs) {
            if (pair == bp) {
                return "SEC-02 REFUSED: gh " + pair + " is disallowed in central broker mode";
            }
        }
        if (pair == "release delete") return "SEC-02 REFUSED: gh release delete is disallowed";
        if (cmd1 == "create" || cmd1 == "merge" || cmd1 == "close" || cmd1 == "reopen" || cmd1 == "edit" ||
            cmd1 == "comment" || cmd1 == "review" || cmd1 == "rerun" || cmd1 == "cancel" || cmd1 == "delete" ||
            cmd1 == "upload" || cmd1 == "run" || cmd1 == "enable" || cmd1 == "disable" || cmd1 == "lock" ||
            cmd1 == "unlock" || cmd1 == "ready" || cmd1 == "revert" || cmd1 == "update-branch") {
            out_writes = true;
        }
    }

    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        const std::string low = to_lower(a);
        if (low == "--web" || low == "-w" || low == "--editor" || low == "-e") {
            return "SEC-02 REFUSED: interactive flag " + a + " is not allowed";
        }
        if (low == "--input" || low == "--body-file" || low == "--field" || low == "--notes-file" ||
            low == "--recover" || low == "--attach" || a == "-F" || a == "-T" ||
            low.rfind("--input=", 0) == 0 || low.rfind("--body-file=", 0) == 0 ||
            low.rfind("--field=", 0) == 0 || low.rfind("--notes-file=", 0) == 0) {
            return "SEC-02 REFUSED: file/env reading flag " + a + " is blocked (pass inline values)";
        }
        if ((low == "--repo" || a == "-R") && i + 1 < args.size()) {
            out_repo = args[i + 1];
        } else if (low.rfind("--repo=", 0) == 0) {
            out_repo = a.substr(7);
        } else if (a.rfind("-R", 0) == 0 && a.size() > 2) {
            out_repo = a.substr(2);
        }
        if ((low == "-x" || low == "--method") && i + 1 < args.size()) {
            const std::string m = to_lower(args[i + 1]);
            if (m != "get" && m != "head") out_writes = true;
        }
        std::string jq_expr;
        if ((low == "--jq" || a == "-q") && i + 1 < args.size()) jq_expr = args[i + 1];
        else if (low.rfind("--jq=", 0) == 0) jq_expr = a.substr(5);
        else if (a.rfind("-q", 0) == 0 && a.size() > 2) jq_expr = a.substr(2);
        if (!jq_expr.empty() && to_lower(jq_expr).find("env") != std::string::npos) {
            return "SEC-02 REFUSED: --jq expression cannot inspect env";
        }
    }
    if (out_repo.empty() && cmd0 == "api") {
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (!args[i].empty() && args[i][0] != '-' && args[i].rfind("repos/", 0) == 0) {
                const std::string_view rest(args[i].data() + 6, args[i].size() - 6);
                const std::size_t s1 = rest.find('/');
                if (s1 != std::string_view::npos) {
                    const std::size_t s2 = rest.find('/', s1 + 1);
                    out_repo = std::string(rest.substr(0, s2));
                    break;
                }
            }
        }
    }
    return {};
}

DefaultPolicyEvaluator::DefaultPolicyEvaluator(BrokerDirectory dir) : dir_(std::move(dir)) {}

PolicyDecision DefaultPolicyEvaluator::evaluate(const PolicyQuery& query) const {
    PolicyDecision dec;
    dec.domain = query.caller.access_domain();

    if (!query.caller.is_valid()) {
        dec.allowed = false;
        dec.reason = "POLICY REFUSED: invalid server caller identity";
        return dec;
    }

    if (query.tool == "nexus_secrets") {
        dec.capability = "secrets." + query.action;
        if (query.action == "exec") {
            if (!query.caller.is_admin || query.caller.is_child) {
                dec.allowed = false;
                dec.reason = "SEC REFUSED (v2-secrets-exec-scope): nexus_secrets exec is allowed only for "
                             "non-child admin AIs; use brokered tools (nexus_ssh, nexus_github, nexus_bsky, "
                             "nexus_mail, nexus_discord) instead.";
                return dec;
            }
        } else if (query.action == "set" && query.caller.is_child) {
            dec.allowed = false;
            dec.reason = "refused: child subagents cannot open interactive vault secret prompt";
            return dec;
        } else if ((query.action == "grant" || query.action == "seat add" ||
                    query.action == "seat remove" || query.action == "init") &&
                   (!query.caller.is_admin || query.caller.is_child)) {
            dec.allowed = false;
            dec.reason = "SEC REFUSED: nexus_secrets " + query.action + " requires non-child admin AI";
            return dec;
        }
        dec.allowed = true;
    } else if (query.tool == "nexus_session_open") {
        dec.capability = "session.open";
        if (query.caller.is_child) {
            dec.allowed = false;
            dec.reason = "SEC REFUSED: child subagents cannot open secondary top-level sessions";
            return dec;
        }
        dec.allowed = true;
    } else if (query.tool == "nexus_ssh") {
        dec.capability = "ssh." + query.action;
        std::string why;
        if (!resolve_ssh_keys(query.caller, dec.key_names, why)) {
            dec.allowed = false;
            dec.reason = why;
            return dec;
        }
        const auto it = dir_.ssh_hosts.find(query.target);
        if (it == dir_.ssh_hosts.end()) {
            dec.allowed = false;
            dec.reason = "SSH REFUSED: unknown fleet host '" + query.target + "'";
            return dec;
        }
        if (it->second.domain == AccessDomain::mas_bandwidth &&
            (dec.domain != AccessDomain::mas_bandwidth || to_lower(query.caller.owner) != "glenn")) {
            dec.allowed = false;
            dec.reason = "SSH REFUSED: host '" + query.target + "' requires owner glenn in mas-bandwidth domain "
                         "(current domain=" + std::string(access_domain_name(dec.domain)) + ")";
            return dec;
        }
        dec.allowed = true;
    } else if (query.tool == "nexus_github") {
        dec.capability = "github." + query.action;
        const std::string repo_owner = extract_repo_owner(query.target);
        if (repo_owner == "mas-bandwidth" &&
            (dec.domain != AccessDomain::mas_bandwidth || to_lower(query.caller.owner) != "glenn")) {
            dec.allowed = false;
            dec.reason = "SEC-02 REFUSED: repository '" + query.target +
                         "' requires owner glenn in mas-bandwidth domain";
            return dec;
        }
        if (!dir_.github_secret_name.empty()) dec.key_names.push_back(dir_.github_secret_name);
        dec.allowed = true;
    } else if (query.tool == "nexus_bsky") {
        dec.capability = "bsky." + query.action;
        const auto it = dir_.bsky_accounts.find(query.caller.ai_name);
        if (it == dir_.bsky_accounts.end()) {
            dec.allowed = false;
            dec.reason = "BSKY REFUSED: no Bluesky account configured for AI '" + query.caller.ai_name + "'";
            return dec;
        }
        dec.key_names.push_back(it->second.secret_name);
        dec.allowed = true;
    } else if (query.tool == "nexus_mail") {
        dec.capability = "mail." + query.action;
        const auto it = dir_.mail_accounts.find(query.caller.ai_name);
        if (it == dir_.mail_accounts.end()) {
            dec.allowed = false;
            dec.reason = "MAIL REFUSED: no Mox mailbox configured for AI '" + query.caller.ai_name + "'";
            return dec;
        }
        dec.key_names.push_back(it->second.secret_name);
        dec.allowed = true;
    } else if (query.tool == "nexus_discord") {
        dec.capability = "discord." + query.action;
        const auto it = dir_.discord_accounts.find(query.caller.ai_name);
        if (it == dir_.discord_accounts.end()) {
            dec.allowed = false;
            dec.reason = "DISCORD REFUSED: no Discord bot configured for AI '" + query.caller.ai_name + "'";
            return dec;
        }
        dec.key_names.push_back(it->second.secret_name);
        dec.allowed = true;
    } else {
        dec.capability = query.tool + (query.action.empty() ? "" : "." + query.action);
        dec.allowed = true;
    }

    if (hook_ != nullptr && dec.allowed) {
        const PolicyDecision hook_dec = hook_->evaluate(query);
        if (!hook_dec.allowed) {
            dec.allowed = false;
            dec.reason = hook_dec.reason.empty() ? "POLICY REFUSED by Starlark rule" : hook_dec.reason;
            return dec;
        }
    }
    return dec;
}

void DefaultSecretRedactor::register_secret(std::string value) {
    if (value.empty()) return;
    std::lock_guard<std::mutex> lock(mu_);
    if (std::find(secrets_.begin(), secrets_.end(), value) == secrets_.end()) {
        secrets_.push_back(std::move(value));
        std::sort(secrets_.begin(), secrets_.end(),
                  [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
    }
}

std::string DefaultSecretRedactor::redact(std::string_view input) const {
    std::string out(input);
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (const std::string& sec : secrets_) {
            if (sec.empty()) continue;
            std::size_t pos = 0;
            while ((pos = out.find(sec, pos)) != std::string::npos) {
                out.replace(pos, sec.size(), "<REDACTED>");
                pos += 10;
            }
        }
    }
    out = strip_token_prefix(out, "Bearer ");
    out = strip_token_prefix(out, "Basic ");
    for (const char* prefix : {"ghp_", "gho_", "ghu_", "ghs_", "github_pat_"}) {
        out = strip_token_prefix(out, prefix);
    }
    strip_control_and_bidi(out);
    return out;
}

}  // namespace nexus::app::broker
