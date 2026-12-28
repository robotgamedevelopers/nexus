// nexus engine: the outbound tools' wiring (outbound_tools.h).
#include "app/engine/outbound_tools.h"

#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <random>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {
namespace {

constexpr std::size_t kMaxCredentialsBytes = 1024 * 1024;  // v1 credentials.cpp kMaxBytes
constexpr const char* kCredentialsRefused = "CREDENTIALS REFUSED";

// v1 cleanOneLine.
std::string clean_one_line(std::string_view s) {
    std::string out;
    for (const unsigned char c : s) {
        if (c < 0x20u || c == 0x7Fu) {
            if (!out.empty() && out.back() != ' ') out.push_back(' ');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

bool is_forbidden_key(std::string_view k) {
    return k == "ai" || k == "account" || k == "credential" || k == "secret" || k == "mailbox" || k == "from" ||
           k == "password" || k == "user" || k == "as";
}

// v1 isSecretName.
bool is_secret_name(std::string_view n) {
    if (n.empty() || n.size() > 128) return false;
    auto letter = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
    if (!letter(n.front())) return false;
    for (const char c : n) {
        if (!letter(c) && !(c >= '0' && c <= '9')) return false;
    }
    return true;
}

// v1 isMailHost.
bool is_mail_host(std::string_view s) {
    if (s.empty() || s.size() > 253 || !std::isalnum(static_cast<unsigned char>(s.front()))) return false;
    for (const unsigned char c : s) {
        if (!std::isalnum(c) && c != '.' && c != '-') return false;
    }
    return true;
}

// v1 isEmailAddress.
bool is_email_address(std::string_view s) {
    if (s.size() < 3 || s.size() > 254) return false;
    const std::size_t at = s.find('@');
    if (at == std::string_view::npos || at == 0 || s.find('@', at + 1) != std::string_view::npos) return false;
    const std::string_view local = s.substr(0, at), dom = s.substr(at + 1);
    for (const unsigned char c : local) {
        if (!std::isalnum(c) && c != '.' && c != '_' && c != '+' && c != '-') return false;
    }
    return is_mail_host(dom) && dom.find('.') != std::string_view::npos;
}

bool port_of(std::string_view s, std::uint16_t& out) {
    if (s.empty() || s.size() > 5) return false;
    unsigned v = 0;
    for (const char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10u + static_cast<unsigned>(c - '0');
    }
    if (v < 1 || v > 65535) return false;
    out = static_cast<std::uint16_t>(v);
    return true;
}

std::string policy_refusal(const std::string& why) {
    return std::string(kCredentialsRefused) + ": the server policy's credentials decision: " + why;
}

broker::BrokerInfraResult result(bool ok, bool refused, std::string text, const std::string& action,
                                 const std::string& target, const broker::CallerContext& caller,
                                 const std::string& service = "mail") {
    broker::BrokerInfraResult r;
    r.ok = ok;
    r.refused = refused;
    r.text = std::move(text);
    r.capability = action.empty() ? service : service + "." + action;
    r.target = target;
    r.action = action;
    r.domain = caller.access_domain();
    return r;
}

// The coordinator's deadline is this much later than the mail call's own, which ends every wait but a host lookup: a
// call that runs out of time then says so in v1's words, and the coordinator ends only one that does not end itself.
constexpr std::uint64_t kDeadlineSlackMs = 2000;

// A plan whose work answers at once: a refusal decided on the loop, delivered as every answer is.
AsyncMcpToolPlan answer_now(broker::BrokerInfraResult r) {
    AsyncMcpToolPlan plan;
    plan.work = [r = std::move(r)](const std::atomic<bool>&) { return r; };
    return plan;
}

std::string message_token() {
    // email.utils.make_msgid's shape: <UTC time>.<process>.<random>.
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &t);
#else
    gmtime_r(&t, &utc);
#endif
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y%m%d%H%M%S", &utc);
    std::random_device rd;
    const std::uint64_t r = (std::uint64_t(rd()) << 32) ^ rd();
#if defined(_WIN32)
    const long pid = 0;
#else
    const long pid = static_cast<long>(::getpid());
#endif
    return std::string(stamp) + "." + std::to_string(pid) + "." + std::to_string(r % 100000000000000000ull);
}

}  // namespace

bool parse_mail_arguments(const broker::JsonValue& args, outbound::MailRequest& out, std::string& why) {
    out = outbound::MailRequest{};
    why.clear();
    if (!args.is_object()) {
        why = "nexus_mail arguments must be a JSON object.";
        return false;
    }
    for (const auto& [k, v] : args.object_val) {
        if (is_forbidden_key(k)) {
            why = outbound::kMailCrossAiRefusal;
            return false;
        }
        if (k != "action" && k != "folder" && k != "uid" && k != "to" && k != "subject" && k != "body" &&
            k != "limit") {
            why = "Unknown field \"" + clean_one_line(k) + "\".";
            return false;
        }
        if (v.is_null()) continue;
        if (k == "limit") {
            const double num = v.is_number() ? v.as_double() : -1.0;
            if (!v.is_number() || num < 1 || num > 50 || num != static_cast<double>(static_cast<int>(num))) {
                why = "limit must be an integer from 1 to 50.";
                return false;
            }
            out.limit = static_cast<int>(num);
            continue;
        }
        if (k == "to") {
            if (!v.is_array()) {
                why = "to must be an array of recipient email addresses.";
                return false;
            }
            for (const auto& e : v.array_val) {
                if (!e.is_string()) {
                    why = "each recipient in to must be a string.";
                    return false;
                }
                out.to.push_back(e.string_val);
            }
            continue;
        }
        if (!v.is_string()) {
            why = k + " must be a string.";
            return false;
        }
        if (k == "action") out.action = v.string_val;
        else if (k == "folder") out.folder = v.string_val.empty() ? std::string("INBOX") : v.string_val;
        else if (k == "uid") out.uid = v.string_val;
        else if (k == "subject") out.subject = v.string_val;
        else if (k == "body") out.body = v.string_val;
    }
    if (out.action.empty()) {
        why = "action is required (list, read, send, or reply).";
        return false;
    }
    return outbound::validate_mail_request(out, why);
}

bool parse_discord_arguments(const broker::JsonValue& args, outbound::DiscordRequest& out, std::string& why) {
    out = outbound::DiscordRequest{};
    why.clear();
    if (!args.is_object()) {
        why = "nexus_discord arguments must be a JSON object.";
        return false;
    }
    for (const auto& [k, v] : args.object_val) {
        if (is_forbidden_key(k) || k == "bot" || k == "token") {
            why = outbound::kDiscordCrossAiRefusal;
            return false;
        }
        std::string* into = k == "action"       ? &out.action
                            : k == "guild_id"   ? &out.guild_id
                            : k == "channel_id" ? &out.channel_id
                            : k == "message_id" ? &out.message_id
                            : k == "text"       ? &out.text
                            : k == "emoji"      ? &out.emoji
                                                : nullptr;
        if (into == nullptr && k != "limit") {
            why = "Unknown field \"" + clean_one_line(k) + "\".";
            return false;
        }
        if (v.is_null()) continue;
        if (into == nullptr) {
            const double num = v.is_number() ? v.as_double() : -1.0;
            if (num < 1 || num > outbound::kDiscordMaxLimit || num != static_cast<double>(static_cast<int>(num))) {
                why = "limit must be 1 to 50.";
                return false;
            }
            out.limit = static_cast<int>(num);
        } else if (!v.is_string()) {
            why = k + " must be a string.";
            return false;
        } else {
            *into = v.string_val;
        }
    }
    return outbound::validate_discord_request(out, why);
}

bool parse_bsky_arguments(const broker::JsonValue& args, outbound::BskyRequest& out, std::string& why) {
    out = outbound::BskyRequest{};
    why.clear();
    if (!args.is_object()) {
        why = "nexus_bsky arguments must be a JSON object.";
        return false;
    }
    for (const auto& [k, v] : args.object_val) {
        if (is_forbidden_key(k) || k == "handle") {
            why = outbound::kBskyCrossAiRefusal;
            return false;
        }
        std::string* into = k == "action"  ? &out.action
                            : k == "text"  ? &out.text
                            : k == "uri"   ? &out.uri
                            : k == "cid"   ? &out.cid
                            : k == "actor" ? &out.actor
                                           : nullptr;
        if (into == nullptr && k != "limit") {
            why = "Unknown field \"" + clean_one_line(k) + "\".";
            return false;
        }
        if (v.is_null()) continue;
        if (into == nullptr) {
            const double num = v.is_number() ? v.as_double() : -1.0;
            if (num < 1 || num > 50 || num != static_cast<double>(static_cast<int>(num))) {
                why = "limit must be an integer from 1 to 50.";
                return false;
            }
            out.limit = static_cast<int>(num);
        } else if (!v.is_string()) {
            why = k + " must be a string.";
            return false;
        } else {
            *into = v.string_val;
        }
    }
    if (out.action.empty()) {
        why = "action is required (timeline, notifications, post, reply, or follow).";
        return false;
    }
    return outbound::validate_bsky_request(out, why);
}

bool read_credentials_file(const std::string& path, std::string& text, bool& present, std::string& why) {
    text.clear();
    present = false;
    why.clear();
#if defined(_WIN32)
    why = "cannot read " + path + " on this platform";
    return false;
#else
    const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        if (errno == ENOENT) return true;
        why = "cannot open " + path + ": " + std::strerror(errno);
        return false;
    }
    struct stat st{};
    if (::fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid() || (st.st_mode & 0022)) {
        ::close(fd);
        why = path + " is not a file of this login's that only it can write";
        return false;
    }
    std::array<char, 8192> chunk{};
    while (text.size() <= kMaxCredentialsBytes) {
        const ssize_t count = ::read(fd, chunk.data(), chunk.size());
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) {
            why = "cannot read " + path + ": " + std::strerror(errno);
            ::close(fd);
            text.clear();
            return false;
        }
        if (count == 0) break;
        text.append(chunk.data(), static_cast<std::size_t>(count));
    }
    ::close(fd);
    if (text.size() > kMaxCredentialsBytes) {
        text.clear();
        why = path + " is too large (more than 1 MiB)";
        return false;
    }
    present = true;
    return true;
#endif
}

namespace {
// Runs the policy's `decision` (a function of mail_credentials.star) for `ai` over the file; true when it says the call
// runs, with its answer in `a`.
bool decide(const OutboundTools& tools, const char* decision, const std::string& ai, const std::string& file_text,
            bool present, broker::JsonValue& a, std::string& why) {
    std::string file_json = "null";
    if (present) {
        broker::JsonValue parsed;
        std::string perr;
        if (!broker::parse_json(file_text, parsed, perr, /*reject_duplicate_keys=*/true, kMaxCredentialsBytes) ||
            !parsed.is_object()) {
            why = std::string(kCredentialsRefused) + ": credentials.json must be one JSON object, no key twice" +
                  (perr.empty() ? std::string() : ": " + perr);
            return false;
        }
        file_json = broker::dump_json(parsed);
    }
    if (!tools.starlark) {
        why = policy_refusal("no policy host");
        return false;
    }
    std::string answer_json, err;
    const std::string args = "[" + file_json + ", " + broker::dump_json(broker::JsonValue::make_string(ai)) + "]";
    if (!tools.starlark("scripts/policy/mail_credentials.star", decision, args, answer_json, err)) {
        why = policy_refusal(err.empty() ? std::string("the call failed") : err);
        return false;
    }
    if (!broker::parse_json(answer_json, a, err) || !a.is_object()) {
        why = policy_refusal("it must answer an object");
        return false;
    }
    std::string outcome, said;
    a.get_string("outcome", outcome);
    a.get_string("why", said);
    if (outcome != "ran") {
        why = said.empty() ? policy_refusal("it refused without saying why") : clean_one_line(said);
        return false;
    }
    return true;
}
}  // namespace

bool resolve_discord_account(const OutboundTools& tools, const std::string& ai, const std::string& file_text,
                             bool present, outbound::DiscordAccount& out, std::string& why) {
    out = outbound::DiscordAccount{};
    broker::JsonValue a;
    if (!decide(tools, "decide_discord", ai, file_text, present, a, why)) return false;
    std::string kind, secret, from, api, said;
    a.get_string("kind", kind);
    a.get_string("secret", secret);
    a.get_string("from", from);
    a.get_string("api", api);
    a.get_string("why", said);
    if (kind != "discord" || from != "ai" || !is_secret_name(secret) || secret.rfind("DISCORD_", 0) != 0 || !said.empty()) {
        why = "Refused: Discord bot credential must come from ais.<ai>.discord with a DISCORD_ secret.";
        return false;
    }
    if (!api.empty() && api.rfind("https://", 0) != 0) {  // the policy, v1's, still takes its tests' http://127.0.0.1
        why = "Discord API endpoint must be an https:// URL.";
        return false;
    }
    out.seat = ai;
    out.secret_name = secret;
    if (!api.empty()) out.api = api;
    return true;
}

bool resolve_bsky_account(const OutboundTools& tools, const std::string& ai, const std::string& file_text,
                          bool present, outbound::BskyAccount& out, std::string& why) {
    out = outbound::BskyAccount{};
    broker::JsonValue a;
    if (!decide(tools, "decide_bsky", ai, file_text, present, a, why)) return false;
    std::string kind, secret, from, handle, pds, said;
    a.get_string("kind", kind);
    a.get_string("secret", secret);
    a.get_string("from", from);
    a.get_string("account", handle);
    a.get_string("pds", pds);
    a.get_string("why", said);
    if (kind != "bsky" || from != "ai" || !is_secret_name(secret) || secret.rfind("BSKY_", 0) != 0 || handle.empty() ||
        pds.empty() || !said.empty()) {
        why = "Invalid Bluesky credential resolution.";
        return false;
    }
    if (pds.rfind("https://", 0) != 0) {  // the policy, v1's, still takes its tests' http://127.0.0.1:<port>
        why = "The Bluesky server (pds) must be an https:// URL.";
        return false;
    }
    out.seat = ai;
    out.secret_name = secret;
    out.handle = handle;
    out.pds = pds;
    return true;
}

bool resolve_mail_account(const OutboundTools& tools, const std::string& ai, const std::string& file_text,
                          bool present, outbound::MailAccount& out, std::string& why) {
    out = outbound::MailAccount{};
    broker::JsonValue a;
    if (!decide(tools, "decide_mail", ai, file_text, present, a, why)) return false;
    auto field = [&](const char* k) {
        std::string v;
        a.get_string(k, v);
        return v;
    };
    const std::string kind = field("kind"), name = field("name"), account = field("account"),
                      secret = field("secret"), from = field("from"), host = field("host"), tls = field("tls");
    std::uint16_t imap = 0, smtp = 0;
    const bool valid_tls = tls == "true" || (tls == "false" && host == "127.0.0.1");
    if (kind != "mail" || name.empty() || !is_email_address(account) || !is_secret_name(secret) ||
        secret.rfind("MOX_", 0) != 0 || from != "ai" || !is_mail_host(host) || !port_of(field("imap_port"), imap) ||
        !port_of(field("smtp_port"), smtp) || !valid_tls || !field("why").empty()) {
        why = policy_refusal(
            "a mail call that runs must name its own AI mailbox, address, MOX_ secret, host, ports, and tls");
        return false;
    }
    out.seat = ai;
    out.address = account;
    out.host = host;
    out.imap_port = imap;
    out.smtp_port = smtp;
    out.secret_name = secret;
    out.tls = tls == "true";
    return true;
}

std::shared_ptr<OutboundTools> make_outbound_tools(const std::string& state_dir,
                                                   std::shared_ptr<vault::WrapKeyStore> wrap_store,
                                                   const std::string& mas_owner, StarlarkCallFn starlark) {
    auto tools = std::make_shared<OutboundTools>();
    tools->credentials_path = state_dir + "/nexus-config/credentials.json";
    tools->starlark = std::move(starlark);
    tools->backend = outbound::make_system_tls_backend(tools->no_backend_why);
    tools->secrets = std::make_unique<outbound::VaultSecretSource>(state_dir + "/vault", std::move(wrap_store),
                                                                   mas_owner);
    if (tools->backend) {
        outbound::MailEnv env;
        env.unix_seconds = [] {
            return static_cast<std::int64_t>(
                std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
                    .count());
        };
        env.unique_token = message_token;
        tools->room = std::make_unique<outbound::AnswerRoom>();
        env.room = tools->room.get();
        const outbound::ClockMsFn clock = [] {
            return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                  std::chrono::steady_clock::now().time_since_epoch())
                                                  .count());
        };
        tools->mail = std::make_shared<const outbound::MailClient>(*tools->backend, tools->secrets.get(), clock, env);
        tools->discord = std::make_shared<const outbound::DiscordClient>(*tools->backend, tools->secrets.get(), clock,
                                                                          tools->room.get());
        tools->bsky = std::make_shared<const outbound::BskyClient>(*tools->backend, tools->secrets.get(), clock, [] {
            return static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                 std::chrono::system_clock::now().time_since_epoch())
                                                 .count());
        }, tools->room.get());
    }
    return tools;
}

namespace {
std::optional<AsyncMcpToolPlan> plan_discord(const std::shared_ptr<OutboundTools>& tools,
                                             const broker::CallerContext& caller, const broker::JsonValue& args) {
    outbound::DiscordRequest req;
    std::string why;
    const auto refuse = [&](const std::string& words) {
        return answer_now(result(false, true, words, req.action, req.channel_id, caller, "discord"));
    };
    if (!parse_discord_arguments(args, req, why)) return refuse(why);
    std::string text;
    bool present = false;
    if (!read_credentials_file(tools->credentials_path, text, present, why)) {
        return refuse(std::string(kCredentialsRefused) + ": " + why);
    }
    outbound::DiscordAccount account;
    if (!resolve_discord_account(*tools, caller.ai_name, text, present, account, why)) return refuse(why);
    if (!tools->discord) {
        return answer_now(result(false, false,
                                 "This nexus server cannot run Discord calls (" + tools->no_backend_why + ").",
                                 req.action, req.channel_id, caller, "discord"));
    }
    AsyncMcpToolPlan plan;
    plan.timeout_ms = outbound::kDiscordTimeoutMs + kDeadlineSlackMs;
    plan.holds_descriptor = true;
    const auto pause = std::make_shared<JobPause>();  // its waits for memory, which neither deadline counts
    plan.pause = pause;
    plan.work = [tools, account, req, caller, pause](const std::atomic<bool>& cancel) {
        const outbound::DiscordAnswer a = tools->discord->run(account, req, cancel, pause.get());
        const bool ok = a.outcome == outbound::Outcome::ok;
        broker::BrokerInfraResult r = result(ok, a.outcome == outbound::Outcome::refused, ok ? a.text : a.error,
                                             req.action, req.channel_id, caller, "discord");
        r.key_names = {account.secret_name};  // for the audit: the credential's name, never its value
        return r;
    };
    return plan;
}

std::optional<AsyncMcpToolPlan> plan_bsky(const std::shared_ptr<OutboundTools>& tools,
                                          const broker::CallerContext& caller, const broker::JsonValue& args) {
    outbound::BskyRequest req;
    std::string why;
    const auto refuse = [&](const std::string& words) {
        return answer_now(result(false, true, words, req.action, "", caller, "bsky"));
    };
    if (!parse_bsky_arguments(args, req, why)) return refuse(why);
    std::string text;
    bool present = false;
    if (!read_credentials_file(tools->credentials_path, text, present, why)) {
        return refuse(std::string(kCredentialsRefused) + ": " + why);
    }
    outbound::BskyAccount account;
    if (!resolve_bsky_account(*tools, caller.ai_name, text, present, account, why)) return refuse(why);
    if (!tools->bsky) {
        return answer_now(result(false, false,
                                 "This nexus server cannot run Bluesky commands (" + tools->no_backend_why + ").",
                                 req.action, account.handle, caller, "bsky"));
    }
    AsyncMcpToolPlan plan;
    plan.timeout_ms = outbound::kBskyTimeoutMs + kDeadlineSlackMs;
    plan.holds_descriptor = true;
    const auto pause = std::make_shared<JobPause>();  // its waits for memory, which neither deadline counts
    plan.pause = pause;
    plan.work = [tools, account, req, caller, pause](const std::atomic<bool>& cancel) {
        const outbound::BskyAnswer a = tools->bsky->run(account, req, cancel, pause.get());
        const bool ok = a.outcome == outbound::Outcome::ok;
        broker::BrokerInfraResult r = result(ok, a.outcome == outbound::Outcome::refused, ok ? a.text : a.error,
                                             req.action, account.handle, caller, "bsky");
        r.key_names = {account.secret_name};
        return r;
    };
    return plan;
}
}  // namespace

std::optional<AsyncMcpToolPlan> plan_outbound_tool(const std::shared_ptr<OutboundTools>& tools,
                                                   const broker::CallerContext& caller, const std::string& tool,
                                                   const broker::JsonValue& args) {
    if (!tools) return std::nullopt;
    if (tool == "nexus_discord") return plan_discord(tools, caller, args);
    if (tool == "nexus_bsky") return plan_bsky(tools, caller, args);
    if (tool != "nexus_mail") return std::nullopt;
    outbound::MailRequest req;
    std::string why;
    // The AI is its connection's, never an argument's (parse_mail_arguments refuses every argument that names one).
    if (!parse_mail_arguments(args, req, why)) return answer_now(result(false, true, why, req.action, "", caller));
    std::string text;
    bool present = false;
    if (!read_credentials_file(tools->credentials_path, text, present, why)) {
        return answer_now(result(false, true, std::string(kCredentialsRefused) + ": " + why, req.action, "", caller));
    }
    outbound::MailAccount account;
    if (!resolve_mail_account(*tools, caller.ai_name, text, present, account, why)) {
        return answer_now(result(false, true, why, req.action, "", caller));
    }
    if (!tools->mail) {
        return answer_now(result(false, false,
                                 "This nexus server cannot run Mox email commands (" + tools->no_backend_why + ").",
                                 req.action, account.address, caller));
    }
    AsyncMcpToolPlan plan;
    plan.timeout_ms = tools->mail->timeout_ms() + kDeadlineSlackMs;
    plan.holds_descriptor = true;
    const auto pause = std::make_shared<JobPause>();  // its waits for memory, which neither deadline counts
    plan.pause = pause;
    plan.work = [tools, ai = caller.ai_name, account, req, caller, pause](const std::atomic<bool>& cancel) {
        const outbound::MailAnswer a = tools->mail->run(ai, account, req, cancel, pause.get());
        const bool ok = a.outcome == outbound::Outcome::ok;
        broker::BrokerInfraResult r = result(ok, a.outcome == outbound::Outcome::refused, ok ? a.text : a.error,
                                             req.action, account.address, caller);
        r.key_names = {account.secret_name};  // for the audit: the credential's name, never its value
        return r;
    };
    return plan;
}

}  // namespace nexus::app::engine
