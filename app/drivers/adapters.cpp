#include "adapters.h"
#include "harness_name.h"
#include "provider_refusal.h"
#include "muse_boot.h"
#include "wall_spec.h"
#include "agent_requests.h"
#include "grok_batch.h"
#include "login_words.h"
#include "reset_words.h"
#include "tool_line.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <tuple>
#include <utility>

#if !defined(_WIN32)
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <filesystem>
#include <fstream>
#endif

namespace nexus::app::drivers {

namespace {

bool is_valid_catalog_id(std::string_view s) {
    if (s.empty() || s.size() > 128) return false;
    if (!std::isalnum(static_cast<unsigned char>(s.front()))) return false;
    for (unsigned char c : s) {
        if (!(std::isalnum(c) || c == '.' || c == '_' || c == ':' || c == '/' || c == '-')) return false;
    }
    return true;
}

// Claude's names for a model, as v1.0.80 reads them (drivers/claude/src/catalog.ts).
// The context tag of an SDK value ("1m" for "claude-fable-5-2[1m]"), empty for a plain one or no SDK value.
std::string claude_context_tag(std::string_view value) {
    if (value.empty() || value.size() > 128 || value.back() != ']') return {};
    const auto open = value.rfind('[');
    if (open == std::string_view::npos || !is_valid_catalog_id(value.substr(0, open))) return {};
    const auto tag = value.substr(open + 1, value.size() - open - 2);
    if (tag.empty() || tag.size() > 16 ||
        !std::all_of(tag.begin(), tag.end(), [](unsigned char c) { return std::isalnum(c) != 0; })) {
        return {};
    }
    return std::string(tag);
}

// The context a value's tag names, in tokens; 0 for a plain value or another tag.
std::uint64_t claude_context_size(std::string_view value) {
    const std::string tag = claude_context_tag(value);
    if (tag.size() < 2 || tag.size() > 7) return 0;
    std::uint64_t n = 0;
    for (std::size_t i = 0; i + 1 < tag.size(); ++i) {
        if (tag[i] < '0' || tag[i] > '9') return 0;
        n = n * 10 + static_cast<std::uint64_t>(tag[i] - '0');
    }
    const char unit = tag.back();
    return unit == 'm' || unit == 'M' ? n * 1'000'000 : unit == 'k' || unit == 'K' ? n * 1'000 : 0;
}

// A Claude id's family: its words without the "claude-" prefix and the version numbers.
std::string claude_family(std::string_view id) {
    constexpr std::string_view kPrefix = "claude-";
    if (id.substr(0, kPrefix.size()) != kPrefix) return {};
    std::string family;
    std::size_t at = kPrefix.size();
    while (at <= id.size()) {
        const std::size_t end = std::min(id.find('-', at), id.size());
        const std::string_view word = id.substr(at, end - at);
        const bool number = !word.empty() && std::all_of(word.begin(), word.end(),
                                                         [](unsigned char c) { return std::isdigit(c) != 0; });
        if (!number) family += (family.empty() ? "" : "-") + std::string(word);
        at = end + 1;
    }
    return family;
}

// A clean name for a row whose value is none: its family, else its display name, else its family and context.
std::string claude_catalog_key(const std::string& value, const std::string& resolved, std::string display,
                               const std::set<std::string>& taken) {
    std::string tag = claude_context_tag(value);
    if (tag.empty()) return {};
    const auto lower = [](std::string& s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    };
    lower(tag);
    lower(display);
    const std::string family = claude_family(resolved);
    for (const std::string& key : {family, display, family.empty() ? std::string() : family + "-" + tag}) {
        if (key != "default" && is_valid_catalog_id(key) && taken.count(key) == 0) return key;
    }
    return {};
}

std::string safe_label_trunc(std::string_view s) {
    return proto::sanitize_child_label(s);
}

// v1 backends.py muse_usage: a session/tokenUsage is one model call's counts. promptTokens holds the cache reads and
// writes (counted out of the input); the context is totalTokens (else prompt plus output); the session's cost is
// Muse's own cumulative estimate, said only when no leg of it lacked a price.
void emit_muse_usage(const JsonValue& params, std::vector<proto::DriverMessage>& events_out) {
    const JsonValue* usage = params.get("usage");
    proto::Usage u;
    std::optional<std::uint64_t> read, write, out;
    if (usage && usage->is_object()) {
        read = usage->get_u64("cacheReadTokens");
        write = usage->get_u64("cacheWriteTokens");
        out = usage->get_u64("outputTokens");
    }
    if (auto prompt = params.get_u64("promptTokens")) {
        std::uint64_t in = *prompt;
        in -= std::min(in, read.value_or(0));
        in -= std::min(in, write.value_or(0));
        u.input = in;
    }
    u.output = out;
    u.cache_read = read;
    u.cache_write = write;
    u.context_used = params.get_u64("totalTokens");
    if (!u.context_used) {
        const auto pt = params.get_u64("promptTokens");
        if (pt && out) u.context_used = *pt + *out;
    }
    if (u.input || u.output || u.cache_read || u.cache_write || u.context_used) events_out.push_back(u);
    if (const JsonValue* cum = params.get("cumulative"); cum && cum->is_object()) {
        if (const JsonValue* cost = cum->get("cost"); cost && cost->is_object() &&
            cost->get_bool("partial") == std::optional<bool>(false)) {
            if (auto usd = cost->get_double("usd")) {
                proto::MeterUpdate mu;
                mu.cost_usd = usd;
                events_out.push_back(std::move(mu));
            }
        }
    }
}

// v1 grok_account.worker_effort: the effort a Grok worker type runs at (nexus-worker: medium, nexus-worker-<effort>:
// that one), "" for any other type; Grok reports no child's effort of its own.
std::string grok_worker_effort(std::string_view type) {
    constexpr std::string_view kWorker = "nexus-worker";
    if (type.substr(0, kWorker.size()) != kWorker) return {};
    std::string_view rest = type.substr(kWorker.size());
    if (rest.empty()) return "medium";
    if (rest.front() != '-') return {};
    rest.remove_prefix(1);
    if (rest.empty() || rest.size() > 16) return {};
    for (char c : rest) {
        if (c < 'a' || c > 'z') return {};
    }
    return std::string(rest);
}

void collect_acp_option_values(const JsonValue& options_val, std::vector<std::string>& out) {
    const auto* arr = options_val.as_array();
    if (!arr) return;
    for (const auto& item : *arr) {
        if (const JsonValue* nested = item.get("options")) {
            collect_acp_option_values(*nested, out);
        } else if (auto v = item.get_str("value"); v && is_valid_catalog_id(*v)) {
            if (std::find(out.begin(), out.end(), *v) == out.end()) out.push_back(*v);
        }
    }
}

const JsonValue* find_acp_config(const JsonValue& configs_arr, std::string_view category,
                                   std::string_view id_a, std::string_view id_b) {
    const auto* arr = configs_arr.as_array();
    if (!arr) return nullptr;
    for (const auto& item : *arr) {
        const auto cat = item.get_str("category");
        const auto id = item.get_str("id");
        if ((cat && *cat == category) || (id && (*id == id_a || *id == id_b))) {
            return &item;
        }
    }
    return nullptr;
}

std::optional<std::uint64_t> parse_iso8601_utc_seconds(std::string_view s) {
    if (s.size() < 20 || s[4] != '-' || s[7] != '-' || (s[10] != 'T' && s[10] != ' ') ||
        s[13] != ':' || s[16] != ':') {
        return std::nullopt;
    }
    auto num = [&](std::size_t pos, std::size_t len, int& out) -> bool {
        int v = 0;
        for (std::size_t i = 0; i < len; ++i) {
            const char c = s[pos + i];
            if (c < '0' || c > '9') return false;
            v = v * 10 + (c - '0');
        }
        out = v;
        return true;
    };
    int yr = 0, mo = 0, dy = 0, hr = 0, mn = 0, sc = 0;
    if (!num(0, 4, yr) || !num(5, 2, mo) || !num(8, 2, dy) ||
        !num(11, 2, hr) || !num(14, 2, mn) || !num(17, 2, sc)) {
        return std::nullopt;
    }
    if (mo < 1 || mo > 12 || dy < 1 || dy > 31 || hr > 23 || mn > 59 || sc > 60) return std::nullopt;
    std::int64_t y = yr - (mo <= 2 ? 1 : 0);
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const std::int64_t yoe = y - era * 400;
    const std::int64_t doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + dy - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const std::int64_t days = era * 146097 + doe - 719468;
    const std::int64_t secs = days * 86400 + hr * 3600 + mn * 60 + sc;
    return secs >= 0 ? std::optional<std::uint64_t>(static_cast<std::uint64_t>(secs)) : std::nullopt;
}

bool parse_acp_usage_fields(const JsonValue& u, proto::Usage& out) {
    bool any = false;
    auto pick_u64 = [&](std::initializer_list<const char*> keys, std::optional<std::uint64_t>& dst) {
        for (const char* k : keys) {
            if (auto v = u.get_u64(k)) {
                dst = v;
                any = true;
                return;
            }
        }
    };
    pick_u64({"inputTokens", "input_tokens", "promptTokens", "prompt_tokens"}, out.input);
    pick_u64({"outputTokens", "output_tokens", "completionTokens", "completion_tokens"}, out.output);
    pick_u64({"cachedReadTokens", "cacheReadTokens", "cachedTokens", "cached_tokens",
              "cached_read_tokens", "cache_read_input_tokens"}, out.cache_read);
    // v1 acp_usage: usage.get("cachedWriteTokens", usage.get("cacheCreationTokens")).
    pick_u64({"cachedWriteTokens", "cacheCreationTokens", "cache_creation_input_tokens"}, out.cache_write);
    pick_u64({"contextUsed", "context_used", "used", "usedTokens", "totalTokens", "total_tokens"}, out.context_used);
    pick_u64({"contextWindow", "context_window", "size", "sizeTokens"}, out.context_window);
    return any;
}

std::string build_jsonrpc_req(std::uint64_t req_id, std::string_view method, JsonValue params) {
    JsonValue::Object o;
    o["jsonrpc"] = "2.0";
    o["id"] = JsonValue(req_id);
    o["method"] = std::string(method);
    o["params"] = std::move(params);
    return JsonValue(std::move(o)).dump();
}

std::string build_jsonrpc_str_req(std::string req_id, std::string_view method, JsonValue params) {
    JsonValue::Object o;
    o["jsonrpc"] = "2.0";
    o["id"] = std::move(req_id);
    o["method"] = std::string(method);
    o["params"] = std::move(params);
    return JsonValue(std::move(o)).dump();
}

inline constexpr std::string_view kSilentTurnError =
    "model output must contain either output text or tool calls";
inline constexpr std::string_view kSteerIdPrefix = "nexus-steer-";

proto::Error codex_turn_failure(const JsonValue* failure, std::uint64_t turn) {
    proto::Error error;
    error.turn = turn;
    const JsonValue* info = failure ? failure->get("codexErrorInfo") : nullptr;
    if (!info && failure) info = failure->get("codex_error_info");
    std::string_view code;
    if (info) {
        if (const auto* name = info->as_string()) code = *name;
        else if (const auto* object = info->as_object(); object && !object->empty())
            code = object->begin()->first;
    }
    // By v1's rules (provider_refusal.h, backends.py turn_quota and turn_throttle at the turn's end): the older form names
    // the limit in the words it opens with, and an overload or a throttle is waited out, not tried again.
    const auto refused = failure ? provider_refusal(Harness::Codex, *failure, turn, 0).code : proto::ErrorCode::Harness;
    if (refused == proto::ErrorCode::RateLimit) return rate_limit_error(Harness::Codex, turn);
    if (code == "usageLimitExceeded" || refused == proto::ErrorCode::UsageLimit) {
        error.code = proto::ErrorCode::UsageLimit;
        error.cause = "Codex usage limit reached";
        return error;
    }
    error.code = proto::ErrorCode::Harness;
    error.cause = "Codex did not complete the turn (failed)";
    if (!code.empty()) {
        error.cause += " [";
        error.cause += code;
        error.cause += ']';
    }
    if (failure) {
        if (const auto message = failure->get_str("message"); message && !message->empty()) {
            error.cause += ": ";
            error.cause += *message;
        }
    }
    return error;
}

bool ascii_lower_contains(std::string_view hay, std::string_view needle_lower) {
    if (needle_lower.empty()) return true;
    if (hay.size() < needle_lower.size()) return false;
    for (std::size_t i = 0; i + needle_lower.size() <= hay.size(); ++i) {
        bool ok = true;
        for (std::size_t j = 0; j < needle_lower.size(); ++j) {
            const unsigned char ch = static_cast<unsigned char>(hay[i + j]);
            const char lc = (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : static_cast<char>(ch);
            if (lc != needle_lower[j]) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

std::string_view ltrim_ascii(std::string_view sv) {
    std::size_t i = 0;
    while (i < sv.size() && (sv[i] == ' ' || sv[i] == '\t' || sv[i] == '\n' || sv[i] == '\r')) ++i;
    return sv.substr(i);
}

std::string_view strip_nexus_lead(std::string_view prompt) {
    std::string_view s = ltrim_ascii(prompt);
    for (;;) {
        if (s.rfind("(nexus:", 0) == 0) {
            const auto pos = s.find(")\n\n");
            if (pos != std::string_view::npos) {
                s = ltrim_ascii(s.substr(pos + 3));
                continue;
            }
        }
        if (s.rfind("[nexus:", 0) == 0) {
            const auto pos = s.find("]\n\n");
            if (pos != std::string_view::npos) {
                s = ltrim_ascii(s.substr(pos + 3));
                continue;
            }
        }
        break;
    }
    return s;
}

bool starts_with_digits_and(std::string_view line, std::string_view rest_prefix) {
    std::size_t i = 0;
    while (i < line.size() && line[i] >= '0' && line[i] <= '9') ++i;
    if (i == 0) return false;
    return line.substr(i).rfind(rest_prefix, 0) == 0;
}

bool is_wake_or_peer_prompt_envelope(std::string_view prompt) {
    const std::string_view body = strip_nexus_lead(prompt);
    const auto nl = body.find('\n');
    const std::string_view line = (nl == std::string_view::npos) ? body : body.substr(0, nl);
    if ((line.rfind("Nexus message from ", 0) == 0 || line.rfind("Message from ", 0) == 0) &&
        line.find(" (id ") != std::string_view::npos && !line.empty() && line.back() == ')') {
        if (line.rfind("Nexus ", 0) == 0 || line.find(" on the message bus (id ") != std::string_view::npos) {
            return true;
        }
    }
    if (starts_with_digits_and(line, " messages from other AIs waited for you.")) return true;
    if ((line.rfind("Note from ", 0) == 0 || line.rfind("Timer from ", 0) == 0) &&
        line.find("; id nw-") != std::string_view::npos && !line.empty() && line.back() == ')') {
        return true;
    }
    if (line.rfind("Sub-agents finished", 0) == 0 ||
        starts_with_digits_and(line, " sub-agent finished") ||
        starts_with_digits_and(line, " sub-agents finished")) {
        return true;
    }
    return false;
}

std::optional<std::uint64_t> extract_steer_id_from_doc(const JsonValue& doc) {
    const auto sid = doc.get_str("id");
    if (!sid || sid->rfind(kSteerIdPrefix, 0) != 0) return std::nullopt;
    const std::string_view tail = std::string_view(*sid).substr(kSteerIdPrefix.size());
    if (tail.empty()) return std::nullopt;
    std::uint64_t val = 0;
    for (char c : tail) {
        if (c < '0' || c > '9') return std::nullopt;
        val = val * 10u + static_cast<std::uint64_t>(c - '0');
    }
    return val;
}

bool is_silent_turn_error_obj(const JsonValue& error_obj) {
    if (auto msg = error_obj.get_str("message"); msg && ascii_lower_contains(*msg, kSilentTurnError)) {
        return true;
    }
    if (const JsonValue* data = error_obj.get("data")) {
        if (auto ds = data->as_string(); ds && ascii_lower_contains(*ds, kSilentTurnError)) return true;
        const std::string dumped = data->dump();
        if (ascii_lower_contains(dumped, kSilentTurnError)) return true;
    }
    return false;
}

// v1 backends.py uncached: an ACP prompt's inputTokens holds its cached reads and writes (acp_usage); the input
// counted is what is left of it.
void uncache_input(proto::Usage& u) {
    if (!u.input) return;
    const std::uint64_t cached = u.cache_read.value_or(0) + u.cache_write.value_or(0);
    *u.input -= std::min(*u.input, cached);
}

bool extract_error_usage(const JsonValue& error_obj, proto::Usage& out) {
    if (const JsonValue* u = error_obj.get("usage"); u && u->is_object()) {
        if (parse_acp_usage_fields(*u, out)) {
            uncache_input(out);
            return true;
        }
    }
    if (const JsonValue* data = error_obj.get("data"); data && data->is_object()) {
        if (const JsonValue* du = data->get("usage"); du && du->is_object()) {
            if (parse_acp_usage_fields(*du, out)) {
                uncache_input(out);
                return true;
            }
        }
    }
    return false;
}

bool is_hex_uuid_36(std::string_view s) {
    if (s.size() != 36) return false;
    for (std::size_t i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (s[i] != '-') return false;
        } else {
            const char c = s[i];
            const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
            if (!hex) return false;
        }
    }
    return true;
}

std::string find_uuid_in_text(std::string_view s) {
    if (s.size() < 36) return {};
    for (std::size_t i = 0; i + 36 <= s.size(); ++i) {
        const std::string_view sub = s.substr(i, 36);
        if (is_hex_uuid_36(sub)) return std::string(sub);
    }
    return {};
}

std::string trim_ascii_copy(std::string_view sv) {
    std::size_t b = 0;
    while (b < sv.size() && (sv[b] == ' ' || sv[b] == '\t' || sv[b] == '\n' || sv[b] == '\r')) ++b;
    std::size_t e = sv.size();
    while (e > b && (sv[e - 1] == ' ' || sv[e - 1] == '\t' || sv[e - 1] == '\n' || sv[e - 1] == '\r')) --e;
    return std::string(sv.substr(b, e - b));
}

std::string lower_ascii_copy(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    }
    return out;
}

bool is_inactive_subagent_state(std::string_view state) {
    const std::string s = lower_ascii_copy(trim_ascii_copy(state));
    return s == "idle" || s == "stopped" || s == "killed" || s == "completed" || s == "done" ||
           s == "failed" || s == "terminated" || s == "exited" || s == "cancelled" || s == "canceled";
}

std::string collect_antigravity_tool_text(const JsonValue& upd) {
    std::vector<std::string> parts;
    if (const JsonValue* ro = upd.get("rawOutput")) {
        if (const auto* rs = ro->as_string()) parts.push_back(*rs);
    }
    if (const JsonValue* content = upd.get("content")) {
        if (const auto* cs = content->as_string()) {
            parts.push_back(*cs);
        } else if (content->is_object()) {
            const JsonValue* inner = content->get("content") && content->get("content")->is_object()
                                         ? content->get("content")
                                         : content;
            if (auto tx = inner->get_str("text")) parts.push_back(*tx);
        } else if (const auto* carr = content->as_array()) {
            for (const auto& item : *carr) {
                if (const auto* is = item.as_string()) {
                    parts.push_back(*is);
                } else if (item.is_object()) {
                    const JsonValue* inner = item.get("content") && item.get("content")->is_object()
                                                 ? item.get("content")
                                                 : &item;
                    if (auto tx = inner->get_str("text")) parts.push_back(*tx);
                }
            }
        }
    }
    if (parts.empty()) {
        if (const JsonValue* ro = upd.get("rawOutput"); ro && (ro->is_object() || ro->is_array())) {
            return ro->dump();
        }
        return {};
    }
    std::string joined = parts[0];
    for (std::size_t i = 1; i < parts.size(); ++i) {
        if (parts[i] != parts[0]) joined += "\n" + parts[i];
    }
    return joined;
}

std::string extract_conv_id_from_update(const JsonValue& upd) {
    for (const char* field : {"rawOutput", "output", "result"}) {
        if (const JsonValue* ro = upd.get(field); ro && ro->is_object()) {
            for (const char* k : {"conversationId", "ConversationId", "conversation_id", "subagentId"}) {
                if (auto cid = ro->get_str(k)) {
                    std::string trimmed = trim_ascii_copy(*cid);
                    if (!trimmed.empty()) return trimmed;
                }
            }
        }
    }
    const std::string text = collect_antigravity_tool_text(upd);
    if (!text.empty()) {
        const auto brace = text.find('{');
        if (brace != std::string::npos) {
            const auto close = text.rfind('}');
            if (close != std::string::npos && close > brace) {
                JsonValue parsed;
                if (parse_json(std::string_view(text).substr(brace, close - brace + 1), parsed).is_ok() &&
                    parsed.is_object()) {
                    for (const char* k : {"conversationId", "ConversationId", "conversation_id"}) {
                        if (auto cid = parsed.get_str(k)) {
                            std::string trimmed = trim_ascii_copy(*cid);
                            if (!trimmed.empty()) return trimmed;
                        }
                    }
                }
            }
        }
        const auto key_pos = text.find("\"conversationId\"");
        if (key_pos != std::string::npos) {
            const auto colon = text.find(':', key_pos + 16);
            if (colon != std::string::npos) {
                const auto q1 = text.find('"', colon + 1);
                const auto q2 = (q1 != std::string::npos) ? text.find('"', q1 + 1) : std::string::npos;
                if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1 + 1) {
                    std::string trimmed = trim_ascii_copy(std::string_view(text).substr(q1 + 1, q2 - q1 - 1));
                    if (!trimmed.empty()) return trimmed;
                }
            }
        }
        std::string u = find_uuid_in_text(text);
        if (!u.empty()) return u;
    }
    return {};
}

bool parse_managed_subagent_list(const JsonValue& upd, std::vector<JsonValue>& rows_out) {
    rows_out.clear();
    if (const JsonValue* ro = upd.get("rawOutput")) {
        if (const auto* arr = ro->as_array()) {
            for (const auto& r : *arr) {
                if (r.is_object()) rows_out.push_back(r);
            }
            return true;
        }
        if (ro->is_object()) {
            if (const JsonValue* sa = ro->get("subagents"); sa && sa->as_array()) {
                for (const auto& r : *sa->as_array()) {
                    if (r.is_object()) rows_out.push_back(r);
                }
                return true;
            }
        }
    }
    const std::string text = collect_antigravity_tool_text(upd);
    if (trim_ascii_copy(text).empty()) return false;
    const auto lb = text.find('[');
    const auto rb = text.rfind(']');
    if (lb != std::string::npos && rb != std::string::npos && rb >= lb) {
        JsonValue parsed;
        if (parse_json(std::string_view(text).substr(lb, rb - lb + 1), parsed).is_ok() && parsed.as_array()) {
            for (const auto& r : *parsed.as_array()) {
                if (r.is_object()) rows_out.push_back(r);
            }
            return true;
        }
    }
    if (ascii_lower_contains(text, "0 active") ||
        ascii_lower_contains(text, "no active subagent") ||
        ascii_lower_contains(text, "no active direct subagent")) {
        return true;
    }
    return false;
}

void extract_manage_subagents_fields(const JsonValue* src, std::string& action_out,
                                     std::vector<std::string>& ids_out) {
    if (!src || !src->is_object()) return;
    for (const char* ak : {"Action", "action"}) {
        if (auto act = src->get_str(ak); act && !act->empty()) {
            action_out = *act;
            break;
        }
    }
    for (const char* ik : {"ConversationIds", "conversation_ids", "conversationIds", "SubagentIds", "subagent_ids"}) {
        if (const JsonValue* arr_v = src->get(ik); arr_v && arr_v->as_array()) {
            for (const auto& elem : *arr_v->as_array()) {
                if (const auto* s = elem.as_string(); s && !s->empty()) {
                    if (std::find(ids_out.begin(), ids_out.end(), *s) == ids_out.end()) {
                        ids_out.push_back(*s);
                    }
                }
            }
        }
    }
    for (const char* sk : {"ConversationId", "conversation_id", "conversationId", "SubagentId"}) {
        if (auto s = src->get_str(sk); s && !s->empty()) {
            if (std::find(ids_out.begin(), ids_out.end(), *s) == ids_out.end()) {
                ids_out.push_back(*s);
            }
        }
    }
}

std::optional<double> parse_credit_amount(const JsonValue* v) {
    if (!v || v->is_bool()) return std::nullopt;
    if (auto d = v->as_double()) {
        return std::isfinite(*d) ? d : std::nullopt;
    }
    if (auto s = v->as_string()) {
        std::string trimmed(*s);
        while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.front()))) trimmed.erase(trimmed.begin());
        while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.back()))) trimmed.pop_back();
        if (trimmed.empty()) return std::nullopt;
        char* endp = nullptr;
        const double num = std::strtod(trimmed.c_str(), &endp);
        if (endp != trimmed.c_str() && *endp == '\0' && std::isfinite(num)) return num;
    }
    return std::nullopt;
}

bool doc_has_spendable_available_credits(const JsonValue& doc, const JsonValue* meta_agy) {
    std::vector<const JsonValue*> containers = {&doc};
    if (meta_agy && meta_agy->is_object()) containers.push_back(meta_agy);
    for (const char* k : {"paidTier", "currentTier", "tier"}) {
        if (const JsonValue* t = doc.get(k); t && t->is_object()) containers.push_back(t);
        if (meta_agy) {
            if (const JsonValue* t = meta_agy->get(k); t && t->is_object()) containers.push_back(t);
        }
    }
    for (const JsonValue* c : containers) {
        for (const char* arr_k : {"availableCredits", "credits"}) {
            const JsonValue* arr_v = c->get(arr_k);
            if (!arr_v || !arr_v->as_array()) continue;
            for (const auto& item : *arr_v->as_array()) {
                if (!item.is_object() || item.get_bool("disabled").value_or(false)) continue;
                double min_usable = 0.0;
                for (const char* mf : {"minimumCreditAmountForUsage", "minimumUsableCreditAmount"}) {
                    if (auto pm = parse_credit_amount(item.get(mf)); pm && *pm > min_usable) min_usable = *pm;
                }
                for (const char* af : {"creditAmount", "remainingAmount", "availableAmount", "amount", "balance"}) {
                    if (auto amt = parse_credit_amount(item.get(af)); amt && *amt > 0.0 && *amt >= min_usable) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

std::string base64_encode_bytes(const std::uint8_t* data, std::size_t len) {
    static constexpr char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2u) / 3u) * 4u);
    std::size_t i = 0;
    while (i + 3u <= len) {
        const std::uint32_t v = (static_cast<std::uint32_t>(data[i]) << 16) |
                                (static_cast<std::uint32_t>(data[i + 1]) << 8) |
                                static_cast<std::uint32_t>(data[i + 2]);
        out.push_back(kTab[(v >> 18) & 0x3Fu]);
        out.push_back(kTab[(v >> 12) & 0x3Fu]);
        out.push_back(kTab[(v >> 6) & 0x3Fu]);
        out.push_back(kTab[v & 0x3Fu]);
        i += 3u;
    }
    if (i < len) {
        std::uint32_t v = static_cast<std::uint32_t>(data[i]) << 16;
        if (i + 1u < len) v |= static_cast<std::uint32_t>(data[i + 1]) << 8;
        out.push_back(kTab[(v >> 18) & 0x3Fu]);
        out.push_back(kTab[(v >> 12) & 0x3Fu]);
        out.push_back((i + 1u < len) ? kTab[(v >> 6) & 0x3Fu] : '=');
        out.push_back('=');
    }
    return out;
}

bool is_valid_subagent_cid(std::string_view cid) {
    if (cid.empty() || cid.size() > 128) return false;
    const unsigned char first = static_cast<unsigned char>(cid.front());
    if (!std::isalnum(first)) return false;
    for (unsigned char c : cid) {
        if (!(std::isalnum(c) || c == '.' || c == '_' || c == '-')) return false;
    }
    return true;
}

std::pair<std::string, std::string> split_antigravity_model_id(
    std::string_view value, const std::vector<std::string>& offered) {
    const std::string raw = trim_ascii_copy(value);
    if (raw.empty()) return {"", ""};
    if (std::find(offered.begin(), offered.end(), raw) != offered.end()) {
        return {raw, ""};
    }
    static constexpr std::string_view kSuffixes[] = {
        "none", "minimal", "low", "medium", "high", "xhigh", "max", "ultra"
    };
    static constexpr std::string_view kTiered = "-tiered";
    for (std::string_view suf : kSuffixes) {
        if (raw.size() > suf.size() + 1 &&
            raw[raw.size() - suf.size() - 1] == '-' &&
            raw.compare(raw.size() - suf.size(), suf.size(), suf) == 0) {
            std::string stem = raw.substr(0, raw.size() - suf.size() - 1);
            if (stem.size() > kTiered.size() &&
                stem.compare(stem.size() - kTiered.size(), kTiered.size(), kTiered) == 0) {
                stem.resize(stem.size() - kTiered.size());
            }
            return {std::move(stem), std::string(suf)};
        }
    }
    if (raw.size() > kTiered.size() &&
        raw.compare(raw.size() - kTiered.size(), kTiered.size(), kTiered) == 0) {
        return {raw.substr(0, raw.size() - kTiered.size()), ""};
    }
    return {raw, ""};
}

std::optional<std::pair<std::string, std::string>> read_antigravity_transcript_run(
    const std::string& brain_dir, const std::string& account_home, const std::string& cid,
    const std::vector<std::string>& offered) {
    if (brain_dir.empty() || !is_valid_subagent_cid(cid)) return std::nullopt;
    static constexpr std::size_t kMaxTranscriptScan = 32768;

    std::string walk_root = brain_dir;
    std::vector<std::string> walk_segs;
    auto split_clean_rel = [](std::string_view rel, std::vector<std::string>& out) -> bool {
        out.clear();
        std::size_t pos = 0;
        while (pos < rel.size()) {
            const std::size_t sl = rel.find('/', pos);
            const std::string_view part = (sl == std::string_view::npos) ? rel.substr(pos) : rel.substr(pos, sl - pos);
            if (part.empty() || part == "." || part == ".." || part.find('\0') != std::string_view::npos) {
                return false;
            }
            out.emplace_back(part);
            if (sl == std::string_view::npos) break;
            pos = sl + 1;
        }
        return !out.empty();
    };
    static constexpr std::string_view kBrainSuffix = "/.gemini/antigravity-cli/brain";
    if (!account_home.empty() && brain_dir.size() > account_home.size() + 1 &&
        brain_dir.compare(0, account_home.size(), account_home) == 0 &&
        brain_dir[account_home.size()] == '/') {
        if (!split_clean_rel(std::string_view(brain_dir).substr(account_home.size() + 1), walk_segs)) {
            return std::nullopt;
        }
        walk_root = account_home;
    } else if (brain_dir.size() > kBrainSuffix.size() &&
               std::string_view(brain_dir).substr(brain_dir.size() - kBrainSuffix.size()) == kBrainSuffix) {
        walk_root = brain_dir.substr(0, brain_dir.size() - kBrainSuffix.size());
        walk_segs = {".gemini", "antigravity-cli", "brain"};
    }
    walk_segs.push_back(cid);
    walk_segs.push_back(".system_generated");
    walk_segs.push_back("logs");

    std::string raw;
#if !defined(_WIN32)
    struct stat rst{};
    if (::lstat(walk_root.c_str(), &rst) != 0 || S_ISLNK(rst.st_mode) || !S_ISDIR(rst.st_mode)) {
        return std::nullopt;
    }
    int fd = ::open(walk_root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return std::nullopt;
    const auto check_dir = [](int dfd) -> bool {
        struct stat st{};
        return ::fstat(dfd, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == ::getuid();
    };
    if (!check_dir(fd)) {
        ::close(fd);
        return std::nullopt;
    }
    for (const std::string& seg : walk_segs) {
        const int nxt = ::openat(fd, seg.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        ::close(fd);
        fd = nxt;
        if (fd < 0 || !check_dir(fd)) {
            if (fd >= 0) ::close(fd);
            return std::nullopt;
        }
    }
    const int file_fd = ::openat(fd, "transcript.jsonl", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    ::close(fd);
    if (file_fd < 0) return std::nullopt;
    struct stat fst{};
    if (::fstat(file_fd, &fst) != 0 || !S_ISREG(fst.st_mode) || fst.st_nlink != 1 ||
        fst.st_uid != ::getuid() || fst.st_size <= 0) {
        ::close(file_fd);
        return std::nullopt;
    }
    const std::size_t to_read =
        static_cast<std::size_t>(std::min<off_t>(fst.st_size, static_cast<off_t>(kMaxTranscriptScan)));
    raw.resize(to_read);
    std::size_t off = 0;
    while (off < to_read) {
        const ssize_t nr = ::read(file_fd, raw.data() + off, to_read - off);
        if (nr <= 0) break;
        off += static_cast<std::size_t>(nr);
    }
    ::close(file_fd);
    raw.resize(off);
#else
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path cur_p(walk_root);
    {
        const fs::file_status st = fs::symlink_status(cur_p, ec);
        if (ec || !fs::is_directory(st) || fs::is_symlink(st)) return std::nullopt;
    }
    for (const std::string& seg : walk_segs) {
        cur_p /= seg;
        const fs::file_status st = fs::symlink_status(cur_p, ec);
        if (ec || !fs::is_directory(st) || fs::is_symlink(st)) return std::nullopt;
    }
    const fs::path tp = cur_p / "transcript.jsonl";
    const fs::file_status tst = fs::symlink_status(tp, ec);
    if (ec || !fs::is_regular_file(tst) || fs::is_symlink(tst)) return std::nullopt;
    {
        std::ifstream in(tp, std::ios::binary);
        if (!in) return std::nullopt;
        raw.resize(kMaxTranscriptScan);
        in.read(raw.data(), static_cast<std::streamsize>(kMaxTranscriptScan));
        raw.resize(static_cast<std::size_t>(std::max<std::streamsize>(0, in.gcount())));
    }
#endif
    if (raw.empty()) return std::nullopt;
    std::size_t start = 0;
    while (start < raw.size()) {
        std::size_t nl = raw.find('\n', start);
        if (nl == std::string::npos) nl = raw.size();
        std::string_view line(raw.data() + start, nl - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        start = nl + 1;
        if (line.find("\"model\"") == std::string_view::npos) continue;
        JsonValue obj;
        if (!parse_json(line, obj).is_ok() || !obj.is_object()) continue;
        if (auto m = obj.get_str("model")) {
            const std::string trimmed = trim_ascii_copy(*m);
            if (!trimmed.empty()) {
                auto parsed = split_antigravity_model_id(trimmed, offered);
                if (!parsed.first.empty()) return parsed;
            }
        }
    }
    return std::nullopt;
}

std::optional<std::pair<std::string_view, std::string_view>> muse_role_defaults(std::string_view role) {
    if (role == "general-purpose" || role == "spark") {
        return std::pair<std::string_view, std::string_view>{"muse-spark-1.3", "medium"};
    }
    if (role == "wonder") {
        return std::pair<std::string_view, std::string_view>{"muse-wonder-1.0", "medium"};
    }
    return std::nullopt;
}

} // namespace

bool ModelCatalogStore::needs_refresh(const std::optional<HarnessCatalog>& current, std::uint64_t now_ms,
                                      std::uint64_t interval_ms) {
    if (!current.has_value() || current->models.empty()) return true;
    if (now_ms < current->refreshed_at_ms) return false;
    return (now_ms - current->refreshed_at_ms) >= interval_ms;
}

namespace {

std::string catalog_key(Harness harness, const std::string& account) {
    return std::string(harness_name(harness)) + (account.empty() ? "" : "/" + account);
}

std::optional<HarnessCatalog> read_catalog(const store::Bytes& raw, Harness harness) {
    JsonValue doc;
    if (!parse_json(std::string(raw.begin(), raw.end()), doc).is_ok()) return std::nullopt;
    HarnessCatalog cat;
    cat.harness = harness;
    cat.account = doc.get_str("account").value_or("");
    cat.refreshed_at_ms = doc.get_u64("refreshed_at_ms").value_or(0);
    if (const JsonValue* ma = doc.get("models"); ma && ma->as_array()) {
        for (const auto& item : *ma->as_array()) {
            auto id = item.get_str("id");
            if (!id) continue;
            CatalogModelEntry e;
            e.id = *id;
            e.is_default = item.get_bool("is_default").value_or(false);
            e.default_effort = item.get_str("default_effort").value_or("");
            e.resolved = item.get_str("resolved").value_or("");
            e.family = item.get_str("family").value_or("");
            e.context = item.get_str("context").value_or("");
            e.value = item.get_str("value").value_or("");
            if (const JsonValue* ea = item.get("efforts"); ea && ea->as_array()) {
                for (const auto& ev : *ea->as_array()) {
                    if (const auto* s = ev.as_string()) e.efforts.push_back(*s);
                }
            }
            cat.models.push_back(std::move(e));
        }
    }
    return cat;
}

} // namespace

std::string ModelCatalogStore::encode(const HarnessCatalog& cat) {
    JsonValue::Object root;
    root["harness"] = std::string(harness_name(cat.harness));
    if (!cat.account.empty()) root["account"] = cat.account;
    root["refreshed_at_ms"] = JsonValue(cat.refreshed_at_ms);
    JsonValue::Array arr;
    for (const auto& m : cat.models) {
        JsonValue::Object mo;
        mo["id"] = m.id;
        mo["is_default"] = m.is_default;
        if (!m.default_effort.empty()) mo["default_effort"] = m.default_effort;
        if (!m.resolved.empty()) mo["resolved"] = m.resolved;
        if (!m.family.empty()) mo["family"] = m.family;
        if (!m.context.empty()) mo["context"] = m.context;
        if (!m.value.empty()) mo["value"] = m.value;
        JsonValue::Array ea;
        for (const auto& e : m.efforts) ea.emplace_back(e);
        mo["efforts"] = JsonValue(std::move(ea));
        arr.emplace_back(std::move(mo));
    }
    root["models"] = JsonValue(std::move(arr));
    return JsonValue(std::move(root)).dump();
}

Status ModelCatalogStore::save(store::Store& st, const HarnessCatalog& cat) {
    const std::string dumped = encode(cat);
    const Bytes raw(dumped.begin(), dumped.end());
    return st.transact([&](store::Transaction& tx) {
        return tx.put(std::string(kKind), catalog_key(cat.harness, cat.account), raw, store::SchemaVersion{1, 0, 1});
    });
}

Status ModelCatalogStore::load(const store::Store& st, Harness harness, std::optional<HarnessCatalog>& out,
                               const std::string& account) {
    out.reset();
    const auto rec = st.get(std::string(kKind), catalog_key(harness, account));
    if (!rec.has_value()) return Status::ok();
    out = read_catalog(rec->value, harness);
    return out ? Status::ok() : Status::failed("the stored model catalog does not read");
}

std::vector<HarnessCatalog> ModelCatalogStore::load_all(const store::Store& st) {
    std::vector<HarnessCatalog> all;
    for (const auto& rec : st.list(std::string(kKind))) {
        const auto harness = parse_harness(rec.key.substr(0, rec.key.find('/')));
        if (!harness) continue;
        auto cat = read_catalog(rec.value, *harness);
        if (cat && !cat->models.empty() && rec.key == catalog_key(cat->harness, cat->account)) all.push_back(std::move(*cat));
    }
    return all;
}

Status parse_claude_catalog(const JsonValue& init_response, std::uint64_t now_ms, HarnessCatalog& out) {
    const JsonValue* arr = init_response.get("models");
    if (!arr || !arr->as_array() || arr->as_array()->empty()) {
        return Status::refused("Claude catalog missing models array");
    }
    // v1.0.80 drivers/claude/src/discovery.ts sessionModel and catalog.ts: each row by its value when that is a clean
    // name, else by a clean key made for it; "default" is no choice of its own.
    struct Row {
        std::string value, resolved, display, key;
        std::vector<std::string> efforts;
    };
    std::vector<Row> rows;
    std::set<std::string> taken;
    for (const auto& item : *arr->as_array()) {
        auto val = item.get_str("value");
        if (!val) continue;
        Row row;
        row.value = *val;
        row.resolved = item.get_str("resolvedModel").value_or("");
        row.display = item.get_str("displayName").value_or("");
        if (const JsonValue* ef = item.get("supportedEffortLevels"); ef && ef->as_array()) {
            for (const auto& lv : *ef->as_array()) {
                if (const auto* e = lv.as_string(); e && is_valid_catalog_id(*e)) row.efforts.push_back(*e);
            }
        }
        if (is_valid_catalog_id(row.value)) taken.insert(row.value);
        rows.push_back(std::move(row));
    }
    // The largest context is named first, so a family's plain key is its largest context's.
    std::vector<std::size_t> order(rows.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t x, std::size_t y) {
        return claude_context_size(rows[x].value) > claude_context_size(rows[y].value);
    });
    for (const std::size_t i : order) {
        Row& row = rows[i];
        if (row.value == "default") continue;
        row.key = is_valid_catalog_id(row.value) ? row.value : claude_catalog_key(row.value, row.resolved, row.display, taken);
        if (!row.key.empty()) taken.insert(row.key);
    }
    // Rows resolving to one id, that id itself or it with a context tag, are told apart by their context.
    std::map<std::string, std::vector<const Row*>> groups;
    for (const Row& row : rows) {
        if (row.key.empty() || claude_family(row.resolved).empty()) continue;
        if (row.value != row.resolved && row.value.rfind(row.resolved + "[", 0) != 0) continue;
        groups[row.resolved].push_back(&row);
    }
    std::map<std::string, std::pair<std::string, std::string>> told_apart;   // the family and the context
    for (const auto& [id, same] : groups) {
        std::set<std::string> tags;
        for (const Row* row : same) tags.insert(claude_context_tag(row->value));
        if (same.size() < 2 || tags.size() != same.size()) continue;
        for (const Row* row : same) {
            std::string tag = claude_context_tag(row->value);
            told_apart[row->key] = {claude_family(id), std::move(tag)};
        }
    }
    out = HarnessCatalog{Harness::Claude, now_ms, {}};
    for (Row& row : rows) {
        if (row.key.empty()) continue;
        CatalogModelEntry e;
        e.id = row.key;
        e.efforts = std::move(row.efforts);
        if (is_valid_catalog_id(row.resolved)) e.resolved = row.resolved;
        if (row.key != row.value) e.value = row.value;
        if (const auto of = told_apart.find(row.key); of != told_apart.end()) std::tie(e.family, e.context) = of->second;
        out.models.push_back(std::move(e));
    }
    return out.models.empty() ? Status::refused("Claude catalog had zero valid models") : Status::ok();
}

Status parse_codex_catalog(const JsonValue& model_list_result, std::uint64_t now_ms, HarnessCatalog& out) {
    const JsonValue* data = model_list_result.get("data");
    if (!data || !data->as_array()) return Status::refused("Codex catalog missing data array");
    out = HarnessCatalog{Harness::Codex, now_ms, {}};
    for (const auto& row : *data->as_array()) {
        if (row.get_bool("hidden").value_or(false)) continue;
        auto id = row.get_str("id");
        if (!id || !is_valid_catalog_id(*id)) continue;
        CatalogModelEntry e;
        e.id = *id;
        e.is_default = row.get_bool("isDefault").value_or(false);
        if (auto de = row.get_str("defaultReasoningEffort"); de && is_valid_catalog_id(*de)) e.default_effort = *de;
        if (auto target = row.get_str("model"); target && is_valid_catalog_id(*target)) e.resolved = *target;
        if (const JsonValue* se = row.get("supportedReasoningEfforts"); se && se->as_array()) {
            for (const auto& r : *se->as_array()) {
                if (auto ef = r.get_str("reasoningEffort"); ef && is_valid_catalog_id(*ef)) {
                    e.efforts.push_back(*ef);
                }
            }
        }
        out.models.push_back(std::move(e));
    }
    return out.models.empty() ? Status::refused("Codex catalog had zero visible models") : Status::ok();
}

Status parse_muse_catalog(const JsonValue& model_list_result, std::uint64_t now_ms, HarnessCatalog& out) {
    const JsonValue* models = model_list_result.get("models");
    if (!models || !models->as_array()) return Status::refused("Muse catalog missing models array");
    out = HarnessCatalog{Harness::Muse, now_ms, {}};
    for (const auto& row : *models->as_array()) {
        auto id = row.get_str("modelId");
        if (!id || !is_valid_catalog_id(*id)) continue;
        CatalogModelEntry e;
        e.id = *id;
        e.is_default = row.get_bool("isDefault").value_or(false);
        if (auto de = row.get_str("defaultReasoningEffort"); de && is_valid_catalog_id(*de)) {
            e.default_effort = *de;
        }
        if (const JsonValue* va = row.get("variants"); va && va->as_array()) {
            for (const auto& v : *va->as_array()) {
                if (const auto* s = v.as_string(); s && is_valid_catalog_id(*s)) e.efforts.push_back(*s);
            }
        }
        out.models.push_back(std::move(e));
    }
    return out.models.empty() ? Status::refused("Muse catalog had zero valid models") : Status::ok();
}

Status parse_acp_catalog(Harness h, const JsonValue& session_new_result, std::uint64_t now_ms, HarnessCatalog& out) {
    out = HarnessCatalog{h, now_ms, {}};
    std::vector<std::string> model_ids;
    std::vector<std::string> effort_ids;
    std::string current_model;
    std::string current_effort;
    if (const JsonValue* cfgs = session_new_result.get("configOptions")) {
        if (const JsonValue* mc = find_acp_config(*cfgs, "model", "model", "model")) {
            if (const JsonValue* opts = mc->get("options")) collect_acp_option_values(*opts, model_ids);
            current_model = mc->get_str("currentValue").value_or("");
        }
        if (const JsonValue* ec = find_acp_config(*cfgs, "thought_level", "reasoning_effort", "effort")) {
            if (const JsonValue* opts = ec->get("options")) collect_acp_option_values(*opts, effort_ids);
            if (auto ce = ec->get_str("currentValue"); ce && is_valid_catalog_id(*ce)) {
                current_effort = *ce;
            }
        }
    }
    if (model_ids.empty()) {
        if (const JsonValue* leg = session_new_result.get("models")) {
            if (const JsonValue* am = leg->get("availableModels"); am && am->as_array()) {
                for (const auto& r : *am->as_array()) {
                    if (auto id = r.get_str("modelId"); id && is_valid_catalog_id(*id)) model_ids.push_back(*id);
                }
            }
            if (current_model.empty()) current_model = leg->get_str("currentModelId").value_or("");
        }
    }
    for (const auto& mid : model_ids) {
        CatalogModelEntry e;
        e.id = mid;
        e.is_default = (!current_model.empty() && mid == current_model);
        if (mid == current_model || current_model.empty()) {
            e.efforts = effort_ids;
            if (!current_effort.empty()) e.default_effort = current_effort;
        }
        out.models.push_back(std::move(e));
    }
    return out.models.empty() ? Status::refused("ACP catalog had zero models") : Status::ok();
}

Status parse_antigravity_quota(const JsonValue& doc, std::uint64_t now_ms, std::vector<proto::Quota>& out) {
    out.clear();
    if (!doc.is_object()) return Status::refused("Antigravity quota must be a JSON object");

    const JsonValue* meta_agy = nullptr;
    if (const JsonValue* m = doc.get("_meta")) meta_agy = m->get("antigravity");
    const JsonValue* tier_obj = doc.get("tier");
    if (!tier_obj && meta_agy) tier_obj = meta_agy->get("tier");
    bool has_g1_fallback = doc.get_bool("hasFallbackCredits").value_or(false) ||
                           doc.get_bool("useG1Credits").value_or(false) ||
                           doc.get_bool("useAiCredits").value_or(false) ||
                           doc_has_spendable_available_credits(doc, meta_agy);
    if (const JsonValue* us = doc.get("userSettings"); us && us->is_object()) {
        if (us->get_bool("useAiCredits").value_or(false)) has_g1_fallback = true;
    }
    if (tier_obj && tier_obj->is_object()) {
        const std::string tid = tier_obj->get_str("id").value_or("");
        if (tid.find("g1-") != std::string::npos || tid.find("pro") != std::string::npos ||
            tid.find("ultra") != std::string::npos) {
            has_g1_fallback = true;
        }
    }

    const JsonValue* list = doc.get("buckets");
    if (!list) list = doc.get("quotaBuckets");
    if (!list) list = doc.get("models");
    if (!list && meta_agy) {
        if (const JsonValue* mq = meta_agy->get("quota")) {
            list = mq->get("buckets") ? mq->get("buckets") : (mq->as_array() ? mq : nullptr);
        }
        if (!list) list = meta_agy->get("buckets");
    }
    if (!list || !list->as_array()) {
        return Status::refused("Antigravity quota JSON missing buckets/models array");
    }

    for (const auto& b : *list->as_array()) {
        if (!b.is_object()) continue;
        std::string model = b.get_str("modelId").value_or("");
        if (model.empty()) model = b.get_str("model").value_or("");
        if (model.empty()) model = b.get_str("name").value_or("");
        if (!model.empty() && !is_valid_catalog_id(model)) continue;

        double used_pct_f = -1.0;
        if (auto rf = b.get_double("remainingFraction")) {
            const double clamped = std::max(0.0, std::min(1.0, *rf));
            used_pct_f = (1.0 - clamped) * 100.0;
        } else if (auto rp = b.get_double("remainingPercent")) {
            const double norm = (*rp <= 1.0 && *rp >= 0.0 && b.get_bool("fraction").value_or(false)) ? (*rp * 100.0) : *rp;
            used_pct_f = 100.0 - std::max(0.0, std::min(100.0, norm));
        } else if (auto up = b.get_double("usedPercent")) {
            used_pct_f = std::max(0.0, std::min(100.0, *up));
        } else if (auto uf = b.get_double("usedFraction")) {
            used_pct_f = std::max(0.0, std::min(100.0, *uf)) * 100.0;
        }
        if (used_pct_f < 0.0) continue;

        proto::Quota q;
        q.model = model;
        q.minutes = static_cast<unsigned>(b.get_u64("windowDurationMins").value_or(
            b.get_u64("windowMinutes").value_or(300)));
        if (q.minutes == 0) q.minutes = 300;
        q.used_percent = static_cast<unsigned>(std::max(0, std::min(100, static_cast<int>(used_pct_f + 0.5))));
        q.has_fallback_credits = has_g1_fallback || b.get_bool("hasFallbackCredits").value_or(false);
        if (auto rt_s = b.get_str("resetTime")) {
            q.resets_at = parse_iso8601_utc_seconds(*rt_s);
        } else if (auto rms = b.get_u64("resetsAtMs")) {
            q.resets_at = *rms / 1000ULL;
        } else if (auto rs = b.get_u64("resetsAt")) {
            q.resets_at = *rs;
        } else if (auto sec_left = b.get_u64("resetInSeconds")) {
            q.resets_at = (now_ms / 1000ULL) + *sec_left;
        }
        out.push_back(std::move(q));
    }
    return out.empty() ? Status::refused("Antigravity quota contained zero valid buckets") : Status::ok();
}

Status parse_antigravity_quota_json(std::string_view json_text, std::uint64_t now_ms, std::vector<proto::Quota>& out) {
    JsonValue doc;
    Status ps = parse_json(json_text, doc);
    if (!ps.is_ok()) return ps;
    return parse_antigravity_quota(doc, now_ms, out);
}

std::optional<std::pair<std::string, JsonValue>> CodexGoalTracker::make_request(std::string_view prompt) const {
    if (prompt == "/goal") {
        JsonValue::Object p;
        p["threadId"] = thread_id;
        return std::make_pair(std::string("thread/goal/get"), JsonValue(std::move(p)));
    }
    if (prompt.rfind("/goal ", 0) != 0) return std::nullopt;
    const std::string_view obj = prompt.substr(6);
    if (obj == "clear") {
        JsonValue::Object p;
        p["threadId"] = thread_id;
        return std::make_pair(std::string("thread/goal/clear"), JsonValue(std::move(p)));
    }
    JsonValue::Object p;
    p["threadId"] = thread_id;
    p["objective"] = std::string(obj);
    p["origin"] = "user";
    p["status"] = "active";
    return std::make_pair(std::string("thread/goal/set"), JsonValue(std::move(p)));
}

Status CodexGoalTracker::on_notification(std::string_view method, const JsonValue& params, bool* changed) {
    if (changed) *changed = false;
    if (params.get_str("threadId").value_or("") != thread_id) return Status::ok();
    if (method == "thread/goal/cleared") {
        const bool ch = (status != "cleared" || !objective.empty());
        status = "cleared";
        objective.clear();
        ++revision;
        if (changed) *changed = ch;
        return Status::ok();
    }
    if (method == "thread/goal/updated") {
        const JsonValue* g = params.get("goal");
        if (!g || g->is_null()) {
            const bool ch = (status != "cleared" || !objective.empty());
            status = "cleared";
            objective.clear();
            ++revision;
            if (changed) *changed = ch;
            return Status::ok();
        }
        if (Status rs = read(*g, changed); !rs.is_ok()) return rs;
        ++revision;
    }
    return Status::ok();
}

Status CodexGoalTracker::on_answer(std::string_view method, const JsonValue& result, std::uint64_t at_revision,
                                   bool* changed) {
    if (changed) *changed = false;
    if (at_revision != revision) return Status::ok(); // Newer notification supersedes late answer.
    if (method == "thread/goal/clear") {
        if (!result.get_bool("cleared").has_value()) return Status::refused("Codex goal clear missing cleared flag");
        const bool ch = (status != "cleared" || !objective.empty());
        status = "cleared";
        objective.clear();
        if (changed) *changed = ch;
        return Status::ok();
    }
    const JsonValue* g = result.get("goal");
    if (!g || g->is_null()) {
        if (method == "thread/goal/set") return Status::refused("Codex goal set returned null goal");
        const bool ch = (status != "cleared" || !objective.empty());
        status = "cleared";
        objective.clear();
        if (changed) *changed = ch;
        return Status::ok();
    }
    return read(*g, changed);
}

// A goal as v1 takes one (drivers/rpc/nexus_rpc/codex_goal.py updated): of this thread, with an objective and a status
// it knows.
Status CodexGoalTracker::read(const JsonValue& goal, bool* changed) {
    const auto obj = goal.get_str("objective");
    const auto st = goal.get_str("status");
    static constexpr std::string_view kStatuses[] = {"active", "paused", "blocked", "usageLimited", "budgetLimited", "complete"};
    if (goal.get_str("threadId").value_or("") != thread_id || !obj || obj->empty() || !st ||
        std::find(std::begin(kStatuses), std::end(kStatuses), *st) == std::end(kStatuses)) {
        return Status::refused("Codex returned an invalid goal for this thread");
    }
    if (changed) *changed = *st != status || *obj != objective;
    status = *st;
    objective = *obj;
    return Status::ok();
}

std::optional<std::string> format_grok_permission_refusal(const JsonValue& params, const JsonValue& outcome) {
    const auto out_kind = outcome.get_str("outcome").value_or("");
    const auto chosen_id = outcome.get_str("optionId").value_or("");
    if (out_kind == "selected") {
        if (const JsonValue* opts = params.get("options"); opts && opts->as_array()) {
            for (const auto& o : *opts->as_array()) {
                if (o.get_str("optionId").value_or("") == chosen_id) {
                    const auto k = o.get_str("kind").value_or("");
                    if (k == "allow_once" || k == "allow_always") return std::nullopt;
                }
            }
        }
    }
    const JsonValue* call = params.get("toolCall");
    const JsonValue* raw = call ? call->get("rawInput") : nullptr;
    const JsonValue* meta = call ? call->get("_meta") : nullptr;
    std::string name = "an unnamed tool";
    if (raw && raw->get_str("tool_name") && !raw->get_str("tool_name")->empty()) name = *raw->get_str("tool_name");
    else if (call && call->get_str("name") && !call->get_str("name")->empty()) name = *call->get_str("name");
    else if (call && call->get_str("title") && !call->get_str("title")->empty()) name = *call->get_str("title");
    if (raw && raw->get_str("subagent_type")) {
        name += " (sub-agent type " + *raw->get_str("subagent_type") + ")";
    }
    const auto asker = meta ? meta->get_str("x.ai/requestingSessionId") : std::nullopt;
    const auto sid = params.get_str("sessionId");
    const bool child = asker.has_value() && sid.has_value() && *asker != *sid;
    return "nexus-rpc-driver: refused " + safe_label_trunc(name) + (child ? " for a sub-agent" : "") +
           ": not a tool nexus serves to this session; the harness may end that agent's turn over it";
}

HarnessAdapter::HarnessAdapter(Harness harness) : harness_(harness) {}

// Claude Code's status "compacting" begins it (said again every 30 s: one start), and its next status that is neither
// that nor "requesting" ends it. An end with no compact_result counts as compacted only when a compact_boundary came
// while it ran (v1 drivers/claude/src/driver.ts:1208).
void HarnessAdapter::note_claude_compaction(const JsonValue& doc, std::string_view subtype,
                                            std::vector<proto::DriverMessage>& events_out) {
    if (subtype == "compact_boundary") {
        if (compacting_) compact_boundary_ = true;
        return;
    }
    if (subtype != "status") return;
    const auto status = doc.get_str("status").value_or("");
    if (status == "compacting") {
        if (!compacting_) events_out.push_back(proto::Compaction{true, false});
        if (!compacting_) compact_boundary_ = false;
        compacting_ = true;
        return;
    }
    if (status == "requesting" || !compacting_) return;
    const JsonValue* result = doc.get("compact_result");
    const bool ok = result != nullptr ? doc.get_str("compact_result") == "success" : compact_boundary_;
    compacting_ = false;
    compact_boundary_ = false;
    events_out.push_back(proto::Compaction{false, ok});
}

void HarnessAdapter::set_agent_parent_context(AgentParentContext ctx) {
    parent_model_ = std::move(ctx.model);
    parent_effort_ = std::move(ctx.effort);
    if (!ctx.offered_models.empty()) offered_models_ = std::move(ctx.offered_models);
    if (!ctx.model_efforts.empty()) model_efforts_ = std::move(ctx.model_efforts);
    if (!ctx.default_efforts.empty()) default_efforts_ = std::move(ctx.default_efforts);
    if (!ctx.account_home.empty()) account_home_ = std::move(ctx.account_home);
    if (!ctx.brain_dir.empty()) brain_dir_ = std::move(ctx.brain_dir);
}

void HarnessAdapter::set_parent_model_effort(std::string model, std::string effort) {
    parent_model_ = std::move(model);
    parent_effort_ = std::move(effort);
    if (harness_ == Harness::Grok || harness_ == Harness::Antigravity) {
        // The session's own reported model and effort are the session's to keep: the effort is judged by what the
        // session runs (session_settings.cpp), and wiping them here accepts anything and kills the alpha-family rule.
        return;
    }
    // The other harnesses bind the session to the parent's choice: a stale session model would shadow it through
    // effective_parent_model's prefix rule and label sub-agents wrongly ("muse-x" after "muse-x-fast").
    if (!parent_model_.empty()) session_model_.clear();
    if (!parent_effort_.empty()) session_effort_.clear();
}

void HarnessAdapter::apply_catalog_for_agents(const HarnessCatalog& cat) {
    if (cat.harness == Harness::Antigravity || cat.harness == Harness::Grok) {
        if (!cat.models.empty()) offered_models_.clear();
        for (const auto& m : cat.models) {
            offered_models_.push_back(m.id);
            if (!m.efforts.empty() || model_efforts_.find(m.id) == model_efforts_.end()) {
                model_efforts_[m.id] = m.efforts;
            }
            if (!m.default_effort.empty()) {
                default_efforts_[m.id] = m.default_effort;
            }
        }
    } else if (cat.harness == Harness::Muse) {
        for (const auto& m : cat.models) {
            if (!m.default_effort.empty()) {
                default_efforts_[m.id] = m.default_effort;
            }
        }
        // The room's staged per-model/per-effort agent types (v1 worker_types): the catalog read replaces them, as
        // write_muse_room removes a definition no longer offered once the catalog is read.
        std::vector<MuseChildModel> staged;
        for (const auto& m : cat.models) staged.push_back(MuseChildModel{m.id, m.efforts, m.default_effort});
        muse_role_models_ = muse_typed_role_models(staged);
    }
}

std::string HarnessAdapter::default_effort_for_model(std::string_view model) const {
    if (model.empty()) return "";
    if (harness_ == Harness::Muse) return muse_default_effort(model);
    const std::string mkey(model);
    auto lit = model_efforts_.find(mkey);
    const bool has_levels = (lit != model_efforts_.end());
    if (has_levels && lit->second.empty()) return "";
    auto dit = default_efforts_.find(mkey);
    if (dit != default_efforts_.end() && !dit->second.empty()) {
        if (!has_levels || std::find(lit->second.begin(), lit->second.end(), dit->second) != lit->second.end()) {
            return dit->second;
        }
    }
    if (has_levels && !lit->second.empty()) {
        if (std::find(lit->second.begin(), lit->second.end(), "high") != lit->second.end()) return "high";
        return lit->second.front();
    }
    if ((model.rfind("gemini-4-", 0) == 0 || model.rfind("claude-", 0) == 0) &&
        model.find("orchestrator") == std::string_view::npos) {
        return "high";
    }
    return "";
}

std::string HarnessAdapter::muse_default_effort(std::string_view model) const {
    if (model.empty()) return "";
    auto dit = default_efforts_.find(std::string(model));
    if (dit != default_efforts_.end() && !dit->second.empty()) return dit->second;
    if (model.rfind("muse-", 0) == 0) return "high";
    return "";
}

std::string HarnessAdapter::effective_parent_model() const {
    if (!parent_model_.empty()) {
        if (!session_model_.empty() &&
            session_model_.size() > parent_model_.size() + 1 &&
            session_model_.compare(0, parent_model_.size(), parent_model_) == 0 &&
            session_model_[parent_model_.size()] == '-') {
            return session_model_;
        }
        return parent_model_;
    }
    return session_model_;
}

std::string HarnessAdapter::effective_parent_effort() const {
    if (!parent_effort_.empty()) return parent_effort_;
    if (!session_effort_.empty()) return session_effort_;
    return default_effort_for_model(effective_parent_model());
}

std::string HarnessAdapter::agy_tier_model(std::string_view spec) const {
    // v1 backends.py _tier_model (72e298024): a guess until the child's transcript names its model; on 2026-12-18
    // pro ran gemini-helium-tiered-xhigh.
    if (spec == "pro") {
        if (offered_models_.empty() ||
            std::find(offered_models_.begin(), offered_models_.end(), "gemini-helium") != offered_models_.end()) {
            return "gemini-helium";
        }
        for (const auto& c : offered_models_) {
            if (c.find("helium") != std::string::npos) return c;
        }
    }
    if (offered_models_.empty() ||
        std::find(offered_models_.begin(), offered_models_.end(), "gemini-4-hydrogen") != offered_models_.end()) {
        return "gemini-4-hydrogen";
    }
    for (const auto& c : offered_models_) {
        if (c.find("hydrogen") != std::string::npos) return c;
    }
    if (spec == "flash_lite") {
        for (const auto& c : offered_models_) {
            if (c.find("flash-lite") != std::string::npos || c.find("flash_lite") != std::string::npos) return c;
        }
    }
    if (spec == "flash_lite" || spec == "flash") {
        for (const auto& c : offered_models_) {
            if (c.find("flash") != std::string::npos) return c;
        }
    }
    if (spec == "pro") return offered_models_.front();
    return "gemini-4-hydrogen";
}

std::string HarnessAdapter::agy_tier_effort(std::string_view model, std::string_view spec) const {
    auto lit = model_efforts_.find(std::string(model));
    const bool has_levels = (lit != model_efforts_.end());
    if (has_levels && lit->second.empty()) return "";
    const auto has_level = [&](std::string_view lv) {
        return has_levels && std::find(lit->second.begin(), lit->second.end(), lv) != lit->second.end();
    };
    std::string preferred = "high";
    if (spec == "flash_lite") {
        preferred = "low";
    } else if (spec == "pro" &&
               (model.find("helium") != std::string_view::npos || model.find("hydrogen") != std::string_view::npos) &&
               (!has_levels || has_level("xhigh"))) {
        preferred = "xhigh";
    }
    if (has_levels) {
        if (has_level(preferred)) return preferred;
        auto dit = default_efforts_.find(std::string(model));
        if (dit != default_efforts_.end() && has_level(dit->second)) return dit->second;
        if (has_level("high")) return "high";
        return lit->second.back();
    }
    return preferred;
}

std::pair<std::string, std::string> HarnessAdapter::resolve_agy_spawn(
    std::string_view req_model, std::string_view type_name) const {
    std::string spec = trim_ascii_copy(req_model);
    const std::string tname = lower_ascii_copy(trim_ascii_copy(type_name));
    if (spec.empty()) {
        spec = (tname == "browser") ? "flash" : "inherit";
    }
    if (spec == "inherit") {
        return {effective_parent_model(), effective_parent_effort()};
    }
    if (spec == "flash_lite" || spec == "flash" || spec == "pro") {
        std::string m = agy_tier_model(spec);
        std::string e = agy_tier_effort(m, spec);
        return {std::move(m), std::move(e)};
    }
    auto [base, suffix_eff] = split_antigravity_model_id(spec, offered_models_);
    if (!suffix_eff.empty()) return {std::move(base), std::move(suffix_eff)};
    auto lit = model_efforts_.find(base);
    const bool has_levels = (lit != model_efforts_.end());
    if (has_levels && lit->second.empty()) return {std::move(base), ""};
    const std::string par_model = effective_parent_model();
    const std::string par_eff = !parent_effort_.empty() ? parent_effort_ : session_effort_;
    if (base == par_model && !par_eff.empty()) return {std::move(base), par_eff};
    auto dit = default_efforts_.find(base);
    if (dit != default_efforts_.end() && !dit->second.empty()) return {std::move(base), dit->second};
    if (!par_eff.empty() &&
        (!has_levels || std::find(lit->second.begin(), lit->second.end(), par_eff) != lit->second.end())) {
        return {std::move(base), par_eff};
    }
    std::string def = default_effort_for_model(base);
    return {std::move(base), std::move(def)};
}

bool HarnessAdapter::refresh_agy_transcript_run(const std::string& cid) {
    if (brain_dir_.empty() || agy_verified_.count(cid) > 0) return false;
    auto parsed = read_antigravity_transcript_run(brain_dir_, account_home_, cid, offered_models_);
    if (!parsed.has_value()) return false;
    const std::string& t_model = parsed->first;
    const std::string& t_effort = parsed->second;
    std::string prev_effort;
    if (auto mit = agy_models_.find(cid); mit != agy_models_.end()) {
        prev_effort = mit->second.second;
    }
    std::string eff;
    if (!t_effort.empty()) {
        eff = t_effort;
    } else {
        auto lit = model_efforts_.find(t_model);
        if (lit != model_efforts_.end() && lit->second.empty()) {
            eff = "";
        } else if (!prev_effort.empty()) {
            eff = prev_effort;
        } else {
            eff = default_effort_for_model(t_model);
        }
    }
    const std::pair<std::string, std::string> next_run{t_model, eff};
    const bool updated = (agy_models_[cid] != next_run);
    agy_models_[cid] = next_run;
    agy_verified_.insert(cid);
    if (active_children_.find(cid) != active_children_.end()) {
        child_runs_[cid] = {proto::sanitize_child_model(next_run.first), proto::sanitize_child_model(next_run.second)};
    }
    return updated;
}

std::optional<HarnessAdapter::AcpOption> HarnessAdapter::acp_model_option() const {
    if (acp_model_id_.empty()) return std::nullopt;
    return AcpOption{acp_model_id_, offered_models_, session_model_};
}

std::optional<HarnessAdapter::AcpOption> HarnessAdapter::acp_effort_option() const {
    if (acp_effort_id_.empty()) return std::nullopt;
    std::vector<std::string> offered;
    if (const auto it = model_efforts_.find(session_model_); it != model_efforts_.end()) offered = it->second;
    return AcpOption{acp_effort_id_, offered, session_effort_};
}

std::string HarnessAdapter::encode_acp_set_config(std::uint64_t req_id, std::string_view vendor_sid,
                                                   std::string_view config_id, std::string_view value) const {
    JsonValue::Object p;
    p["sessionId"] = std::string(vendor_sid);
    p["configId"] = std::string(config_id);
    p["value"] = std::string(value);
    return build_jsonrpc_req(req_id, "session/set_config_option", JsonValue(std::move(p)));
}

std::string HarnessAdapter::encode_acp_set_model(std::uint64_t req_id, std::string_view vendor_sid,
                                                 std::string_view model) const {
    // v1's fallback when the session lists no model option (backends.py acp_select).
    JsonValue::Object p;
    p["sessionId"] = std::string(vendor_sid);
    p["modelId"] = std::string(model);
    return build_jsonrpc_req(req_id, "session/set_model", JsonValue(std::move(p)));
}

void HarnessAdapter::apply_acp_config_options(const JsonValue& configs_arr) {
    HarnessCatalog cat;
    JsonValue::Object fake;
    fake["configOptions"] = configs_arr;
    if (parse_acp_catalog(harness_, JsonValue(std::move(fake)), 0, cat).is_ok()) {
        apply_catalog_for_agents(cat);
    }
    if (const JsonValue* mc = find_acp_config(configs_arr, "model", "model", "model")) {
        if (auto mid = mc->get_str("id"); mid && !mid->empty()) acp_model_id_ = *mid;
        if (auto cv = mc->get_str("currentValue"); cv && !cv->empty()) {
            session_model_ = *cv;
        }
    }
    if (const JsonValue* ec = find_acp_config(configs_arr, "thought_level", "reasoning_effort", "effort")) {
        if (auto eid = ec->get_str("id"); eid && !eid->empty()) acp_effort_id_ = *eid;
        if (auto cv = ec->get_str("currentValue"); cv && !cv->empty()) {
            session_effort_ = *cv;
        }
    }
}

std::pair<std::string, std::string> HarnessAdapter::resolve_muse_run(
    const JsonValue& item, const std::pair<std::string, std::string>& prev) const {
    std::string rep_model;
    if (auto m = item.get_str("modelId"); m && !m->empty()) rep_model = *m;
    else if (auto m2 = item.get_str("model"); m2 && !m2->empty()) rep_model = *m2;

    std::string rep_effort;
    if (auto e = item.get_str("reasoningEffort"); e && !e->empty()) rep_effort = *e;
    else if (auto e2 = item.get_str("effort"); e2 && !e2->empty()) rep_effort = *e2;

    std::string role;
    if (auto r = item.get_str("role"); r && !r->empty()) role = *r;
    if (role.empty() && item.get_str("kind").value_or("") == "subagent") {
        if (auto ap = item.get_str("agentPath"); ap && !ap->empty()) {
            std::vector<std::string_view> parts;
            std::string_view sv(*ap);
            std::size_t pos = 0;
            while (pos < sv.size()) {
                const std::size_t slash = sv.find('/', pos);
                const std::size_t end = (slash == std::string_view::npos) ? sv.size() : slash;
                if (end > pos) parts.push_back(sv.substr(pos, end - pos));
                if (slash == std::string_view::npos) break;
                pos = slash + 1;
            }
            if (parts.size() >= 2) {
                // A fixed role or a staged per-model/per-effort type (v1 role_models: the roles, then
                // worker_types); anything else leaves the role empty, for the parent's model and effort.
                const std::string cand(parts[parts.size() - 2]);
                if (muse_role_defaults(cand).has_value() || muse_role_models_.count(cand) != 0) role = cand;
            }
        }
    }

    std::string role_model, role_effort;
    if (auto rd = muse_role_defaults(role)) {
        role_model = std::string(rd->first);
        role_effort = std::string(rd->second);
    } else if (auto staged = muse_role_models_.find(role); staged != muse_role_models_.end()) {
        role_model = staged->second.first;
        role_effort = staged->second.second;
    } else {
        role_model = effective_parent_model();
        role_effort = effective_parent_effort();
    }

    const std::string model = !rep_model.empty() ? rep_model : (!prev.first.empty() ? prev.first : role_model);
    const std::string effort = !rep_effort.empty()
                                   ? rep_effort
                                   : (!prev.second.empty()
                                          ? prev.second
                                          : ((rep_model.empty() || rep_model == role_model) ? role_effort : ""));
    return {model, effort};
}

void HarnessAdapter::record_child_start(const std::string& id, std::string_view label,
                                        std::string_view model, std::string_view effort) {
    const std::string clean = safe_label_trunc(label);
    if (active_children_.find(id) == active_children_.end()) {
        child_order_.push_back(id);
    }
    active_children_[id] = clean;
    child_runs_[id] = {proto::sanitize_child_model(model), proto::sanitize_child_model(effort)};
}

bool HarnessAdapter::record_child_end(const std::string& id) {
    for (auto it = claude_tool_to_task_.begin(); it != claude_tool_to_task_.end();) {
        if (it->second == id) {
            claude_tool_models_.erase(it->first);
            auto order = std::find(claude_tool_model_order_.begin(), claude_tool_model_order_.end(), it->first);
            if (order != claude_tool_model_order_.end()) claude_tool_model_order_.erase(order);
            it = claude_tool_to_task_.erase(it);
        } else {
            ++it;
        }
    }
    if (active_children_.erase(id) == 0) return false;
    child_runs_.erase(id);
    child_order_.erase(std::remove(child_order_.begin(), child_order_.end(), id), child_order_.end());
    return true;
}

bool HarnessAdapter::refresh_claude_child_runs() {
    bool changed = false;
    for (const auto& kv : active_children_) {
        const auto run = claude_runs_.run(kv.first);
        std::pair<std::string, std::string> next{proto::sanitize_child_model(run.first),
                                                 proto::sanitize_child_model(run.second)};
        auto& cur = child_runs_[kv.first];
        if (cur != next) {
            cur = std::move(next);
            changed = true;
        }
    }
    return changed;
}

void HarnessAdapter::clear_antigravity_turn_children(std::vector<proto::DriverMessage>* events_out) {
    bool changed = false;
    for (const auto& inv_id : agy_spawned_ids_) {
        if (record_child_end(inv_id)) changed = true;
    }
    // AntigravityAgents::park semantics: keep agy_roles_, agy_models_, agy_verified_, and parent/catalog
    // metadata so send_message / manage_subagents on later turns retain Role, model, and effort!
    agy_invoked_.clear();
    agy_spawned_ids_.clear();
    agy_managing_.clear();
    agy_messaged_.clear();
    conv_to_invoke_.clear();
    invoke_to_conv_.clear();
    killed_conv_ids_.clear();
    if (changed && events_out != nullptr) {
        events_out->push_back(make_child_agents_msg());
    }
}

void HarnessAdapter::park_antigravity_turn(std::vector<proto::DriverMessage>* events_out) {
    clear_antigravity_turn_children(events_out);
}

HarnessAdapter::TurnContextSnapshot HarnessAdapter::snapshot_turn_context() const {
    return TurnContextSnapshot{
        turn_active_, p0_req_id_, ahead_, turn_is_wake_or_peer_, tools_used_,
        had_person_steer_, has_pending_steers_, prompt_generating_, saw_prompt_reply_, last_reply_ms_,
        claude_steers_, claude_awaiting_steer_ack_, claude_boundary_result_ms_, claude_untaken_steers_,
        in_flight_steers_, delivered_steers_, refused_steers_, person_steers_, concurrent_steer_sent_,
        claude_own_turn_lines_, claude_finished_, claude_finished_stopped_, claude_finished_commands_, claude_own_turn_quelled_,
        claude_quelled_ends_turn_, claude_own_result_held_, claude_own_results_held_, claude_own_ends_,
        claude_prompt_waits_, claude_hand_over_ms_, refused_untaken_,
        own_turn_id_, own_turn_ids_, codex_turn_id_, codex_joining_, codex_agents_, muse_results_,
        steer_texts_,
    };
}

void HarnessAdapter::restore_turn_context(const TurnContextSnapshot& snap) {
    turn_active_ = snap.turn_active;
    p0_req_id_ = snap.p0_req_id;
    ahead_ = snap.ahead;
    turn_is_wake_or_peer_ = snap.turn_is_wake_or_peer;
    tools_used_ = snap.tools_used;
    had_person_steer_ = snap.had_person_steer;
    has_pending_steers_ = snap.has_pending_steers;
    prompt_generating_ = snap.prompt_generating;
    saw_prompt_reply_ = snap.saw_prompt_reply;
    last_reply_ms_ = snap.last_reply_ms;
    claude_steers_ = snap.claude_steers;
    claude_awaiting_steer_ack_ = snap.claude_awaiting_steer_ack;
    claude_boundary_result_ms_ = snap.claude_boundary_result_ms;
    claude_untaken_steers_ = snap.claude_untaken_steers;
    in_flight_steers_ = snap.in_flight_steers;
    delivered_steers_ = snap.delivered_steers;
    refused_steers_ = snap.refused_steers;
    person_steers_ = snap.person_steers;
    concurrent_steer_sent_ = snap.concurrent_steer_sent;
    claude_own_turn_lines_ = snap.claude_own_turn_lines;
    claude_finished_ = snap.claude_finished;
    claude_finished_stopped_ = snap.claude_finished_stopped;
    claude_finished_commands_ = snap.claude_finished_commands;
    claude_own_turn_quelled_ = snap.claude_own_turn_quelled;
    claude_quelled_ends_turn_ = snap.claude_quelled_ends_turn;
    claude_own_result_held_ = snap.claude_own_result_held;
    claude_own_results_held_ = snap.claude_own_results_held;
    claude_own_ends_ = snap.claude_own_ends;
    claude_prompt_waits_ = snap.claude_prompt_waits;
    claude_crossed_lines_.clear();
    claude_hand_over_ms_ = snap.claude_hand_over_ms;
    own_turn_id_ = snap.own_turn_id;
    own_turn_ids_ = snap.own_turn_ids;
    codex_turn_id_ = snap.codex_turn_id;
    codex_joining_ = snap.codex_joining;
    codex_agents_ = snap.codex_agents;
    muse_results_ = snap.muse_results;
    own_turn_taken_ = false;
    parent_tools_.clear();
    agy_invoked_.clear();
    agy_managing_.clear();
    agy_messaged_.clear();
    killed_conv_ids_.clear();
}

void HarnessAdapter::undo_turn_end(const TurnContextSnapshot& snap) {
    turn_active_ = snap.turn_active;
    ahead_ = snap.ahead;
    prompt_generating_ = snap.prompt_generating;
    saw_prompt_reply_ = snap.saw_prompt_reply;
    in_flight_steers_ = snap.in_flight_steers;
    has_pending_steers_ = snap.has_pending_steers;
    claude_untaken_steers_ = snap.claude_untaken_steers;
    refused_untaken_ = snap.refused_untaken;
    claude_steers_ = snap.claude_steers;
    claude_awaiting_steer_ack_ = snap.claude_awaiting_steer_ack;
    claude_boundary_result_ms_ = snap.claude_boundary_result_ms;
    steer_texts_ = snap.steer_texts;
    codex_joining_ = snap.codex_joining;
    claude_own_turn_quelled_ = snap.claude_own_turn_quelled;
    claude_quelled_ends_turn_ = snap.claude_quelled_ends_turn;
    claude_own_ends_ = snap.claude_own_ends;
    claude_prompt_waits_ = snap.claude_prompt_waits;
    claude_hand_over_ms_ = snap.claude_hand_over_ms;
}

void HarnessAdapter::begin_turn_context(std::uint64_t p0_req_id, std::string_view prompt,
                                        bool is_wake, bool is_peer, std::uint64_t now_ms) {
    turn_active_ = true;
    p0_req_id_ = p0_req_id;
    grok_stop_said_ = false;
    agy_reply_.turn_opened();
    agy_end_.clear();
    grok_refusal_.reset();
    grok_completion_refusal_.reset();
    if (harness_ == Harness::Claude || harness_ == Harness::Grok) {
        // Each finished task's result goes once: the turn that opens takes it (v1 driver.ts:1677-1678).
        claude_had_turn_ = true;
        claude_finished_.clear();
        claude_finished_stopped_ = false;
        claude_finished_commands_ = 0;
        if (harness_ == Harness::Claude) claude_hand_over_ms_.reset();  // Grok's result still gets a turn of its own
        // Own turns held for a wake that a turn of nexus's crossed: each ends first, inside that turn, which is given
        // what they said (take_crossed_lines). One the manager dropped goes on being dropped, up to its result. While
        // one runs, the turn's prompt waits (prompt_waits).
        const bool held_runs = !claude_own_turn_lines_.empty() && !claude_own_result_held_;
        if (!claude_own_turn_lines_.empty()) claude_own_ends_ = claude_own_results_held_ + (held_runs ? 1u : 0u);
        claude_prompt_waits_ = claude_own_turn_quelled_ || held_runs;
        claude_quelled_ends_turn_ = false;
        claude_crossed_lines_ = std::exchange(claude_own_turn_lines_, {});
        claude_own_result_held_ = false;
        claude_own_results_held_ = 0;
    }
    if (harness_ == Harness::Codex || harness_ == Harness::Muse) begin_past_own_turns();
    held_end_.clear();
    held_end_id_.clear();
    muse_turn_id_.clear();
    muse_reply_turn_id_.clear();
    muse_early_replies_.clear();
    muse_stuck_tried_ = false;
    muse_clock_ms_ = now_ms;
    muse_retry_status_.reset();
    muse_open_items_.clear();
    ahead_ = (harness_ == Harness::Antigravity);
    turn_is_wake_or_peer_ = is_wake || is_peer || is_wake_or_peer_prompt_envelope(prompt);
    tools_used_ = false;
    had_person_steer_ = false;
    has_pending_steers_ = false;
    prompt_generating_ = (harness_ == Harness::Antigravity);
    saw_prompt_reply_ = false;
    last_reply_ms_ = now_ms;
    parent_tools_.clear();
    claude_steers_.clear();
    claude_awaiting_steer_ack_ = false;
    claude_boundary_result_ms_ = 0;
    claude_untaken_steers_.clear();
    in_flight_steers_.clear();
    delivered_steers_.clear();
    refused_steers_.clear();
    person_steers_.clear();
    concurrent_steer_sent_ = false;
    agy_invoked_.clear();
    agy_managing_.clear();
    agy_messaged_.clear();
    killed_conv_ids_.clear();
}

void HarnessAdapter::set_turn_active(bool v) {
    turn_active_ = v;
    if (!v) {
        ahead_ = false;
        prompt_generating_ = false;
        saw_prompt_reply_ = false;
        parent_tools_.clear();
        in_flight_steers_.clear();
        has_pending_steers_ = false;
        // The open turn ended before Claude's own turn did: the rest of that one is dropped, up to its result.
        if (claude_own_ends_ > 0) claude_own_turn_quelled_ = true;
        claude_own_ends_ = 0;
        claude_prompt_waits_ = false;
        claude_quelled_ends_turn_ = false;
        // Background work that finished inside the turn and no request took: Claude begins a turn of its own for it.
        if (claude_hand_over_ms_) claude_hand_over_ms_ = claude_fed_ms_;
    }
}

bool HarnessAdapter::handoff_pending() const {
    if (harness_ != Harness::Antigravity || unbounded_queue_steers_) return false;
    const std::size_t limit = ahead_ ? 0u : 1u;
    return in_flight_steers_.size() > limit;
}

void HarnessAdapter::advance_clock(std::uint64_t now_ms) {
    if (harness_ != Harness::Antigravity || unbounded_queue_steers_) return;
    if (!prompt_generating_ || handoff_pending() || !parent_tools_.empty() || !saw_prompt_reply_) return;
    if (now_ms >= last_reply_ms_ + kAntigravityIdleSettleMs) {
        prompt_generating_ = false;
    }
}

std::optional<std::uint64_t> HarnessAdapter::claude_answers_as(const std::optional<std::string>& model) {
    if (!model || model->empty()) return std::nullopt;
    claude_model_ = *model;
    const auto known = claude_windows_.find(claude_model_);
    return known == claude_windows_.end() ? std::nullopt : std::optional(known->second);
}

void HarnessAdapter::check_claude_steer_timeout(std::uint64_t active_turn, std::uint64_t now_ms,
                                                std::vector<proto::DriverMessage>& events_out) {
    if (!held_end_.empty() && active_turn != 0 && now_ms >= held_end_since_ms_ + kClaudeSteerAckTimeoutMs) {
        while (!steer_texts_.empty()) give_back_refused(steer_texts_.begin()->first);
        codex_joining_ = false;
        settle_turn_end(active_turn, events_out, now_ms);
        return;
    }
    if (harness_ != Harness::Claude || active_turn == 0 || !claude_awaiting_steer_ack_ || claude_steers_.empty()) {
        return;
    }
    if (now_ms < claude_boundary_result_ms_ ||
        (now_ms - claude_boundary_result_ms_) < kClaudeSteerAckTimeoutMs) {
        return;
    }
    for (const auto& s : claude_steers_) {
        in_flight_steers_.erase(s.steer_id);
        refused_steers_.insert(s.steer_id);
        claude_untaken_steers_.push_back(s);
    }
    claude_steers_.clear();
    claude_awaiting_steer_ack_ = false;
    claude_boundary_result_ms_ = 0;
    proto::Done done;
    done.turn = active_turn;
    done.outcome = proto::Outcome::Ok;
    events_out.push_back(std::move(done));
}

std::vector<std::string> HarnessAdapter::take_own_turn_lines() {
    // All that is held opens as one turn: only the last own turn's result ends it.
    claude_own_ends_ = claude_own_results_held_ - (claude_own_result_held_ ? 1u : 0u);
    claude_own_result_held_ = false;
    claude_own_results_held_ = 0;
    own_turn_taken_ = true;
    if (harness_ == Harness::Muse) muse_results_.clear();
    return std::exchange(claude_own_turn_lines_, {});
}

std::vector<std::string> HarnessAdapter::take_crossed_lines() { return std::exchange(claude_crossed_lines_, {}); }

void HarnessAdapter::give_back_refused(std::uint64_t steer_id) {
    const auto it = steer_texts_.find(steer_id);
    if (it == steer_texts_.end()) return;
    refused_untaken_.push_back(std::move(it->second));
    steer_texts_.erase(it);
    in_flight_steers_.erase(steer_id);
    delivered_steers_.erase(std::remove(delivered_steers_.begin(), delivered_steers_.end(), steer_id),
                            delivered_steers_.end());
    refused_steers_.insert(steer_id);
}

void HarnessAdapter::quell_own_turn() {
    if (harness_ == Harness::Muse && !claude_own_turn_lines_.empty()) muse_results_.clear();
    // The rest of the own turn the manager dropped goes nowhere, up to its result; a result already held ends it.
    claude_own_turn_quelled_ = claude_own_turn_quelled_ || (!claude_own_turn_lines_.empty() && !claude_own_result_held_);
    claude_own_turn_lines_.clear();
    claude_own_result_held_ = false;
    claude_own_results_held_ = 0;
}

void HarnessAdapter::drop_taken_own_turn(bool running) {
    claude_own_ends_ = 0;
    claude_own_turn_quelled_ = running;
    own_turn_taken_ = false;
}

void HarnessAdapter::own_turn_ends_open_turn() {
    claude_own_ends_ = 0;
    claude_prompt_waits_ = false;
    claude_quelled_ends_turn_ = claude_own_turn_quelled_;
}

std::vector<HarnessAdapter::UntakenSteer> HarnessAdapter::take_untaken_steers() {
    std::vector<UntakenSteer> out;
    out.reserve(claude_untaken_steers_.size());
    for (auto& s : claude_untaken_steers_) {
        out.push_back(UntakenSteer{std::move(s.text), person_steers_.count(s.steer_id) != 0, s.steer_id});
    }
    claude_untaken_steers_.clear();
    for (auto& r : refused_untaken_) out.push_back(std::move(r));
    refused_untaken_.clear();
    // In the order they were sent, whichever was refused first (v1's queue keeps it, supervisor.cpp:1684-1730).
    std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.steer_id < b.steer_id; });
    return out;
}

void HarnessAdapter::withdraw_untaken_steers() {
    for (const auto& s : claude_steers_) {
        if (s.taken) continue;
        in_flight_steers_.erase(s.steer_id);
        refused_steers_.insert(s.steer_id);
        claude_untaken_steers_.push_back(s);
    }
    claude_steers_.clear();
    claude_awaiting_steer_ack_ = false;
    claude_boundary_result_ms_ = 0;
    if (harness_ == Harness::Antigravity) {
        // The process ends with what it was given and has not begun: those messages go back to the queue. The first of
        // them runs once the prompt before it is answered (v1 driver.py running(), 1065-1076): the AI has that one.
        std::vector<std::uint64_t> unread(in_flight_steers_.begin(), in_flight_steers_.end());
        if (!ahead_ && !unread.empty()) unread.erase(unread.begin());
        for (const std::uint64_t id : unread) give_back_refused(id);
        steer_texts_.clear();
        if (!unread.empty()) host_spent_ = true;
        return;
    }
    // Codex, Muse, Grok: what was not answered. Its call stays known (steer_calls_), so an answer that comes late is that
    // steer's and no stranger's.
    while (!steer_texts_.empty()) give_back_refused(steer_texts_.begin()->first);
    codex_joining_ = false;
}

bool HarnessAdapter::can_dispatch_queued_steer(std::uint64_t now_ms, std::uint64_t open_turn) {
    // An adopted Codex turn names itself. If a prompt crossed it, only the
    // turn/start answer tells us which turn took that prompt.
    if (harness_ == Harness::Codex)
        return !codex_joining_ && open_turn == reply_turn_ && !codex_turn_id_.empty() &&
               (codex_turn_id_ == codex_reply_turn_id_ || own_turn_ids_.count(codex_turn_id_) != 0);
    // Muse takes one into the turn it names, so not before its answer named it (v1 muse_turn's steering, 2932).
    if (harness_ == Harness::Muse && turn_active_ && muse_reply_turn_id_.empty()) return false;
    if (harness_ != Harness::Antigravity || unbounded_queue_steers_) return true;
    advance_clock(now_ms);
    return !prompt_generating_ && !handoff_pending();
}

void HarnessAdapter::note_mcp_preempted() {
    active_mcp_calls_.clear();
    parent_tools_.clear();
    if (harness_ == Harness::Antigravity && !handoff_pending()) {
        prompt_generating_ = false;
    }
}

std::vector<std::uint64_t> HarnessAdapter::untaken_steers() const {
    std::vector<std::uint64_t> out(in_flight_steers_.begin(), in_flight_steers_.end());
    if (harness_ == Harness::Antigravity && !ahead_ && !out.empty()) {
        out.erase(out.begin());
    }
    for (const auto& cs : claude_untaken_steers_) {
        if (std::find(out.begin(), out.end(), cs.steer_id) == out.end()) out.push_back(cs.steer_id);
    }
    for (const auto& r : refused_untaken_) {
        if (std::find(out.begin(), out.end(), r.steer_id) == out.end()) out.push_back(r.steer_id);
    }
    return out;
}

void HarnessAdapter::forget_unsent_steer(std::uint64_t steer_id) {
    claude_steers_.erase(std::remove_if(claude_steers_.begin(), claude_steers_.end(),
                                        [steer_id](const ClaudeSteer& cs) { return cs.steer_id == steer_id && !cs.taken; }),
                         claude_steers_.end());
    for (auto it = steer_calls_.begin(); it != steer_calls_.end();) {
        if (it->second == steer_id) it = steer_calls_.erase(it);
        else ++it;
    }
    steer_texts_.erase(steer_id);  // the session keeps the words of one it did not send
}

void HarnessAdapter::on_steer_dispatched(std::uint64_t steer_id, bool person) {
    if (const auto it = steer_texts_.find(steer_id); it != steer_texts_.end()) it->second.person = person;
    if (person) {
        person_steers_.insert(steer_id);
        had_person_steer_ = true;
    }
    if (harness_ == Harness::Antigravity) {
        const std::size_t allowed_in_flight = ahead_ ? 0u : 1u;
        if (prompt_generating_ || in_flight_steers_.size() > allowed_in_flight) {
            concurrent_steer_sent_ = true;
        }
        in_flight_steers_.insert(steer_id);
        if (!unbounded_queue_steers_) {
            prompt_generating_ = true;
            parent_tools_.clear();
            saw_prompt_reply_ = false;
        }
    } else if (harness_ == Harness::Claude || harness_ == Harness::Codex ||
               harness_ == Harness::Muse || harness_ == Harness::Grok) {
        in_flight_steers_.insert(steer_id);
    } else {
        delivered_steers_.push_back(steer_id);
    }
}

std::vector<std::string> HarnessAdapter::active_child_labels() const {
    std::vector<std::string> out;
    for (const auto& cid : child_order_) {
        if (out.size() >= proto::kMaxChildLabels) break;
        if (muse_spawns_.is_stalled(cid)) continue;
        auto it = active_children_.find(cid);
        if (it != active_children_.end()) out.push_back(it->second);
    }
    return out;
}

std::vector<std::string> HarnessAdapter::active_child_ids() const {
    std::vector<std::string> out;
    for (const auto& cid : child_order_) {
        if (active_children_.find(cid) != active_children_.end()) out.push_back(cid);
    }
    return out;
}

std::vector<std::pair<std::string, std::string>> HarnessAdapter::active_child_runs() const {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& cid : child_order_) {
        if (out.size() >= proto::kMaxChildLabels) break;
        if (active_children_.find(cid) == active_children_.end() || muse_spawns_.is_stalled(cid)) continue;
        auto rit = child_runs_.find(cid);
        if (rit != child_runs_.end()) out.push_back(rit->second);
        else out.emplace_back("", "");
    }
    return out;
}

bool HarnessAdapter::seal_text_block(std::uint64_t active_turn, std::vector<proto::DriverMessage>& events_out) {
    if (!in_text_block_) return false;
    in_text_block_ = false;
    if (active_turn != 0) events_out.push_back(proto::TextEnd{active_turn});
    return true;
}

std::string HarnessAdapter::active_mcp_title() const {
    if (active_mcp_calls_.empty()) return {};
    return active_mcp_calls_.begin()->second;
}

std::size_t HarnessAdapter::live_children() const {
    // A child a failed Muse spawn plainly made is stalled: still known here, and no running child (muse_spawns.h).
    // A child Muse disowned (a failed non-spawn sub-agent tool call answered target_missing) runs nothing: v1 drops
    // it from both readouts, the count and the labels (drivers/rpc/nexus_rpc/backends.py MuseAgents.update,
    // spawn_slots.py SpawnSlots.update; drivers/rpc/test_driver.py
    // test_muse_counts_no_child_it_answers_target_missing_for). Its label left with record_child_end; a later end
    // frees nothing, as it already left.
    std::size_t live = active_children_.size();
    for (const auto& id : muse_spawns_.stalled()) live -= active_children_.count(id);
    return live;
}

proto::ChildAgents HarnessAdapter::make_child_agents_msg(bool wake_required) const {
    proto::ChildAgents msg;
    msg.count = static_cast<std::uint32_t>(live_children());
    msg.labels = active_child_labels();
    msg.wake_required = wake_required;
    if (!claude_commands_.empty()) {
        // As active_child_labels: the same children, in the same order.
        for (const auto& id : child_order_) {
            if (msg.programs.size() >= msg.labels.size()) break;
            if (active_children_.count(id) != 0 && !muse_spawns_.is_stalled(id)) msg.programs.push_back(claude_commands_.count(id) != 0);
        }
    }
    const auto runs = active_child_runs();
    bool any_m = false;
    bool any_e = false;
    for (const auto& [m, e] : runs) {
        if (!m.empty()) any_m = true;
        if (!e.empty()) any_e = true;
    }
    if (any_m) {
        msg.models.reserve(runs.size());
        for (const auto& [m, _] : runs) msg.models.push_back(m);
    }
    if (any_e) {
        msg.efforts.reserve(runs.size());
        for (const auto& [_, e] : runs) msg.efforts.push_back(e);
    }
    return msg;
}

std::string HarnessAdapter::encode_initialize(std::uint64_t req_id, std::string_view startup_context) const {
    switch (harness_) {
        case Harness::Claude: {
            JsonValue::Object req;
            req["subtype"] = "initialize";
            if (!startup_context.empty()) req["appendSystemPrompt"] = std::string(startup_context);
            if (guard_hooks_ != GuardHooks::None) req["hooks"] = claude_guard_hooks(guard_hooks_);
            JsonValue::Object root;
            root["type"] = "control_request";
            root["request_id"] = "init-" + std::to_string(req_id);
            root["request"] = JsonValue(std::move(req));
            return JsonValue(std::move(root)).dump();
        }
        case Harness::Antigravity:
        case Harness::Grok: {
            JsonValue::Object p;
            p["protocolVersion"] = 1;
            p["clientCapabilities"] = JsonValue::object();
            return build_jsonrpc_req(req_id, "initialize", JsonValue(std::move(p)));
        }
        case Harness::Codex:
        case Harness::Muse: {
            JsonValue::Object ci;
            ci["name"] = "nexus";
            ci["version"] = "2";
            JsonValue::Array req_caps;
            req_caps.emplace_back("sessionMcp");
            JsonValue::Object caps;
            caps["experimentalApi"] = true;
            caps["requestedCapabilities"] = JsonValue(std::move(req_caps));
            JsonValue::Object p;
            p["clientInfo"] = JsonValue(std::move(ci));
            p["capabilities"] = JsonValue(std::move(caps));
            return build_jsonrpc_req(req_id, "initialize", JsonValue(std::move(p)));
        }
        case Harness::Mock:
            return proto::encode_server_message(proto::ServerInfo{{}, "", "", "2.0", "", "", ""});
    }
    return "{}";
}

void HarnessAdapter::bind_loaded_session(const std::string& id) {
    if (harness_ == Harness::Grok) vendor_sid_ = id;
}

void HarnessAdapter::bind_codex_thread(const std::string& id) {
    vendor_sid_ = id;
    goal_.thread_id = id;
    codex_thread_bound_ = true;
}

std::string HarnessAdapter::encode_account_read(std::uint64_t req_id) const {
    JsonValue::Object p;
    p["refreshToken"] = false;
    return build_jsonrpc_req(req_id, "account/read", JsonValue(std::move(p)));
}

void HarnessAdapter::send_account_check(std::string_view method) {
    const std::uint64_t id = next_account_check_id_++;
    account_checks_[id] = std::string(method);
    agent_replies_.push_back(build_jsonrpc_req(id, method, JsonValue::object()));
}

// One answer to a request account_checks_ waits on. The answer to initialize (Muse) or the session's (Grok) sends the
// first check and is read on as before (false); a check's own answer is consumed here (true): signed in sends the next
// check (Muse's usage/refresh) or none, anything else is the turn's Error (login_words.h: NoCredential holds the
// login, the rest fail the turn and keep it).
bool HarnessAdapter::account_check_answered(const JsonValue& doc, std::uint64_t active_turn,
                                            std::vector<proto::DriverMessage>& events_out) {
    const auto id = doc.get_u64("id");
    if (!id || doc.get("method")) return false;
    const auto it = account_checks_.find(*id);
    if (it == account_checks_.end()) return false;
    const std::string step = it->second;
    account_checks_.erase(it);
    const bool answered = doc.get("result") != nullptr;
    if (step == "session/new" || step == "session/load") {
        if (answered) send_account_check("_x.ai/billing");
        return false;
    }
    login_requests_.erase(*id);
    const std::optional<std::uint64_t> turn = active_turn > 0 ? std::optional<std::uint64_t>(active_turn)
                                                              : std::nullopt;
    if (auto failed = grok_billing_answer(doc, turn)) {
        account_check_failed_ = true;
        events_out.push_back(std::move(*failed));
    } else if (harness_ == Harness::Grok && step == "_x.ai/billing") {
        // The check's answer also reads the plan's included usage for the meter (grok_billing.cpp): a later
        // refusal consults it before asking the billing again.
        if (const JsonValue* result = doc.get("result"); result && result->is_object()) {
            grok_used_up_ = read_grok_billing(*result, events_out);
        }
    }
    return true;
}

std::uint64_t HarnessAdapter::open_account_check() const {
    const auto it = account_checks_.lower_bound(kAccountCheckFirstId);
    return it == account_checks_.end() ? 0 : it->first;
}

proto::Error HarnessAdapter::account_check_unanswered(std::optional<std::uint64_t> turn) {
    const auto it = account_checks_.lower_bound(kAccountCheckFirstId);
    proto::Error out;
    out.turn = turn;
    out.code = proto::ErrorCode::Harness;
    out.cause = "The harness did not answer " + (it == account_checks_.end() ? std::string("its account check") : it->second) + ".";
    if (it != account_checks_.end()) account_checks_.erase(it);
    account_check_failed_ = true;
    return out;
}

std::string HarnessAdapter::encode_initialized() const {
    return R"({"jsonrpc":"2.0","method":"initialized","params":{}})";
}

bool HarnessAdapter::is_load_replay(Harness h, std::string_view method) {
    if (method.empty() || (h != Harness::Grok && h != Harness::Antigravity)) return false;
    return !(h == Harness::Grok && method == "_x.ai/models/update");
}

std::string HarnessAdapter::encode_session_open(std::uint64_t req_id, std::string_view cwd,
                                                std::string_view resume_id, bool include_mcp,
                                                std::string_view model, std::string_view effort,
                                                const grok_batch::McpCommand* project_tools) const {
    if (harness_ == Harness::Antigravity || harness_ == Harness::Grok) {
        open_req_id_ = req_id;
        open_loaded_id_ = std::string(resume_id);
        open_recorded_ = true;
        auto params = grok_batch::acp_session_params(cwd, include_mcp ? project_tools : nullptr);
        // Grok reads its billing once the session is answered (account_check_answered).
        if (!resume_id.empty()) {
            (*params.as_object_mut())["sessionId"] = std::string(resume_id);
            login_requests_[req_id] = "session/load";
            if (harness_ == Harness::Grok) account_checks_[req_id] = "session/load";
            return build_jsonrpc_req(req_id, "session/load", std::move(params));
        }
        login_requests_[req_id] = "session/new";
        if (harness_ == Harness::Grok) account_checks_[req_id] = "session/new";
        return build_jsonrpc_req(req_id, "session/new", std::move(params));
    }
    if (harness_ == Harness::Codex) {
        JsonValue::Object p;
        p["cwd"] = std::string(cwd);
        if (!model.empty()) p["model"] = std::string(model);
        if (!effort.empty()) p["effort"] = std::string(effort);
        if (!resume_id.empty()) {
            p["threadId"] = std::string(resume_id);
            // v1 backends.py:1766-1769: nothing of the thread's history is read, and Codex otherwise sends all of it
            // in this one answer line.
            p["excludeTurns"] = true;
            return build_jsonrpc_req(req_id, "thread/resume", JsonValue(std::move(p)));
        }
        return build_jsonrpc_req(req_id, "thread/start", JsonValue(std::move(p)));
    }
    if (harness_ == Harness::Muse) {
        open_req_id_ = req_id;
        open_loaded_id_ = std::string(resume_id);
        open_recorded_ = true;
        login_requests_[req_id] = resume_id.empty() ? "session/start" : "session/resume";
        auto make_muse_mcp_config = [&]() -> JsonValue {
            JsonValue::Array args_arr;
            for (const auto& a : project_tools->args) args_arr.emplace_back(a);
            JsonValue::Object srv;
            srv["transport"] = "stdio";
            srv["command"] = project_tools->command;
            srv["args"] = JsonValue(std::move(args_arr));
            srv["framing"] = "lineDelimitedJson";
            JsonValue::Object servers;
            servers["nexus"] = JsonValue(std::move(srv));
            JsonValue::Object cfg_obj;
            cfg_obj["mcpServers"] = JsonValue(std::move(servers));
            return JsonValue(std::move(cfg_obj));
        };
        if (!resume_id.empty()) {
            JsonValue::Object p;
            p["commandId"] = new_muse_command_id(muse_clock_ms_);
            p["sessionId"] = std::string(resume_id);
            p["excludeItems"] = true;
            p["missingInputAssets"] = "report";
            if (include_mcp && project_tools != nullptr) {
                p["config"] = make_muse_mcp_config();
            }
            login_requests_[req_id] = "session/resume";
            return build_jsonrpc_req(req_id, "session/resume", JsonValue(std::move(p)));
        }
        // v1 backends.py:2866: the same mode with and without served tools. What no rule allows comes as an approval, which
        // nexus allows only for a tool it serves (agent_requests.h).
        JsonValue::Object p;
        p["commandId"] = new_muse_command_id(muse_clock_ms_);
        p["workspaceRoot"] = std::string(cwd);
        p["approvalMode"] = std::string(kMuseApprovalMode);
        if (!model.empty()) p["modelId"] = std::string(model);
        if (include_mcp && project_tools != nullptr) {
            p["config"] = make_muse_mcp_config();
        }
        return build_jsonrpc_req(req_id, "session/start", JsonValue(std::move(p)));
    }
    return {};
}

void HarnessAdapter::set_prompt_images(std::string prompt, std::shared_ptr<const PromptImages> images) {
    image_prompt_ = std::move(prompt);
    images_ = std::move(images);
}

std::shared_ptr<const PromptImages> HarnessAdapter::images_for(std::string_view text) const {
    if (!names_incoming(text)) return nullptr;
    if (images_ && text.find(image_prompt_) != std::string_view::npos) return images_;
    // Not read yet: this line is only measured, or the manager reads them first (images_first).
    if (images_first_) return nullptr;
    return std::make_shared<const PromptImages>(
        fit_prompt_images(read_prompt_images(text, image_scope_.cwd), image_loader(image_scope_.cwd), png_scaler()));
}

std::string HarnessAdapter::text_with_images(std::string_view text, std::shared_ptr<const PromptImages>& given) const {
    given = images_for(text);
    if (!given) return std::string(text);
    if (!takes_images() && !given->images.empty()) {
        PromptImages none;
        none.refused = given->refused;
        for (const auto& im : given->images) none.refused.push_back(im.relative + ": this harness takes no images from nexus");
        given = std::make_shared<const PromptImages>(std::move(none));
    }
    return prompt_with_image_notes(text, *given,
                                   harness_ == Harness::Claude ? "Open it with the Read tool, which scales it."
                                                               : "Open the file to see it.");
}

std::vector<std::string> HarnessAdapter::images_refused(std::string_view text) const {
    std::shared_ptr<const PromptImages> given;
    if (names_incoming(text)) (void)text_with_images(text, given);
    return given ? given->refused : std::vector<std::string>{};
}

void HarnessAdapter::set_claude_content(JsonValue::Object& message, std::string_view text) const {
    std::shared_ptr<const PromptImages> given;
    std::string body = text_with_images(text, given);
    if (!given || given->images.empty()) {
        message["content"] = std::move(body);
        return;
    }
    // v1 driver.ts push(): the text, then each picture as an image block.
    JsonValue::Array content;
    JsonValue::Object words;
    words["type"] = "text";
    words["text"] = std::move(body);
    content.emplace_back(std::move(words));
    for (const auto& im : given->images) {
        JsonValue::Object source;
        source["type"] = "base64";
        source["media_type"] = im.kind;
        source["data"] = base64_encode_bytes(im.bytes.data(), im.bytes.size());
        JsonValue::Object block;
        block["type"] = "image";
        block["source"] = JsonValue(std::move(source));
        content.emplace_back(std::move(block));
    }
    message["content"] = JsonValue(std::move(content));
}

JsonValue::Array HarnessAdapter::prompt_parts(std::string_view text, bool codex_results) const {
    std::shared_ptr<const PromptImages> given;
    JsonValue::Array parts;
    JsonValue::Object words;
    words["type"] = "text";
    words["text"] = codex_results ? with_codex_results(text_with_images(text, given)) : text_with_images(text, given);
    parts.emplace_back(std::move(words));
    if (!given) return parts;
    for (const auto& im : given->images) {
        std::string data = base64_encode_bytes(im.bytes.data(), im.bytes.size());
        JsonValue::Object part;
        part["type"] = "image";
        if (harness_ == Harness::Codex) {
            part["url"] = "data:" + im.kind + ";base64," + data;
        } else if (harness_ == Harness::Muse) {
            part["mediaType"] = im.kind;
            part["base64Data"] = std::move(data);
            part["width"] = JsonValue(static_cast<std::uint64_t>(im.width));
            part["height"] = JsonValue(static_cast<std::uint64_t>(im.height));
        } else {
            part["mimeType"] = im.kind;
            part["data"] = std::move(data);
        }
        parts.emplace_back(std::move(part));
    }
    return parts;
}

std::string HarnessAdapter::encode_turn_start(std::uint64_t req_id, std::uint64_t turn, std::string_view vendor_sid,
                                              std::string_view prompt, std::string_view model,
                                              std::string_view effort) const {
    switch (harness_) {
        case Harness::Claude: {
            JsonValue::Object msg;
            msg["role"] = "user";
            set_claude_content(msg, prompt);
            JsonValue::Object root;
            root["type"] = "user";
            root["message"] = JsonValue(std::move(msg));
            return JsonValue(std::move(root)).dump();
        }
        case Harness::Antigravity:
        case Harness::Grok: {
            JsonValue::Array parts = prompt_parts(prompt);
            JsonValue::Object p;
            p["sessionId"] = std::string(vendor_sid);
            p["prompt"] = JsonValue(std::move(parts));
            return build_jsonrpc_req(req_id, "session/prompt", JsonValue(std::move(p)));
        }
        case Harness::Codex:
        case Harness::Muse: {
            JsonValue::Array parts = prompt_parts(prompt, /*codex_results=*/true);
            JsonValue::Object p;
            p[harness_ == Harness::Codex ? "threadId" : "sessionId"] = std::string(vendor_sid);
            p["input"] = JsonValue(std::move(parts));
            if (harness_ == Harness::Muse) {
                // v1 muse_prompt (backends.py:3002-3020). A changed model goes ahead of this, as session/setModel
                // (muse_host.cpp).
                p["commandId"] = new_muse_command_id(muse_clock_ms_);
                p["displayText"] = std::string(prompt);
                if (!effort.empty()) p["reasoningEffort"] = std::string(effort);
                return build_jsonrpc_req(req_id, "turn/start", JsonValue(std::move(p)));
            }
            if (!model.empty()) p["model"] = std::string(model);
            if (!effort.empty()) p["effort"] = std::string(effort);
            return build_jsonrpc_req(req_id, "turn/start", JsonValue(std::move(p)));
        }
        case Harness::Mock:
            return proto::encode_server_message(proto::Send{turn, std::string(prompt), false, false});
    }
    return {};
}

std::string HarnessAdapter::encode_steer(std::uint64_t req_id, std::uint64_t turn, std::uint64_t steer_id,
                                         std::string_view vendor_sid, std::string_view text) {
    // Antigravity's steer ids are strings, and the stand-in answers none.
    if (harness_ != Harness::Antigravity && harness_ != Harness::Mock) steer_calls_[req_id] = steer_id;
    // Claude's own list (claude_steers_) keeps what it has not taken.
    if (harness_ != Harness::Claude && harness_ != Harness::Mock) steer_texts_[steer_id] = UntakenSteer{std::string(text), true, steer_id};
    switch (harness_) {
        case Harness::Codex:
        case Harness::Muse: {
            JsonValue::Array parts = prompt_parts(text);
            JsonValue::Object p;
            p[harness_ == Harness::Codex ? "threadId" : "sessionId"] = std::string(vendor_sid);
            p["input"] = JsonValue(std::move(parts));
            if (harness_ == Harness::Codex && turn == reply_turn_ && !codex_turn_id_.empty())
                p["expectedTurnId"] = codex_turn_id_;
            if (harness_ == Harness::Muse) {
                // v1's turn/steer (backends.py muse_say, muse_turn): a commandId of its own, and the turn it is for, so
                // Muse refuses it when that turn has ended.
                p["commandId"] = new_muse_command_id(muse_clock_ms_);
                if (!muse_reply_turn_id_.empty()) p["expectedTurnId"] = muse_reply_turn_id_;
                muse_last_steer_req_ = req_id;
            }
            return build_jsonrpc_req(req_id, "turn/steer", JsonValue(std::move(p)));
        }
        case Harness::Grok: {
            JsonValue::Object p;
            p["sessionId"] = std::string(vendor_sid);
            p["text"] = std::string(text);      // it carries text alone, as v1 sends it (backends.py:2695)
            return build_jsonrpc_req(req_id, "_x.ai/interject", JsonValue(std::move(p)));
        }
        case Harness::Antigravity: {
            (void)req_id;
            JsonValue::Array parts = prompt_parts(text);
            JsonValue::Object p;
            p["sessionId"] = std::string(vendor_sid);
            p["prompt"] = JsonValue(std::move(parts));
            return build_jsonrpc_str_req(std::string(kSteerIdPrefix) + std::to_string(steer_id),
                                         "session/prompt", JsonValue(std::move(p)));
        }
        case Harness::Claude: {
            char ubuf[48];
            std::snprintf(ubuf, sizeof ubuf, "%08x-%04x-4%03x-8%03x-%012llx",
                          static_cast<unsigned>(turn & 0xFFFFFFFFu),
                          static_cast<unsigned>((req_id >> 16) & 0xFFFFu),
                          static_cast<unsigned>(req_id & 0x0FFFu),
                          static_cast<unsigned>((steer_id >> 12) & 0x0FFFu),
                          static_cast<unsigned long long>(steer_id & 0xFFFFFFFFFFFFULL));
            const std::string steer_uuid(ubuf);
            claude_steers_.push_back(ClaudeSteer{steer_id, steer_uuid, std::string(text), false});

            JsonValue::Object msg;
            msg["role"] = "user";
            set_claude_content(msg, text);
            JsonValue::Object root;
            root["type"] = "user";
            root["message"] = JsonValue(std::move(msg));
            root["parent_tool_use_id"] = JsonValue(nullptr);
            root["uuid"] = steer_uuid;
            if (!vendor_sid.empty()) root["session_id"] = std::string(vendor_sid);
            return JsonValue(std::move(root)).dump();
        }
        case Harness::Mock:
            return proto::encode_server_message(proto::Steer{turn, steer_id, std::string(text), false});
    }
    return {};
}

std::string HarnessAdapter::encode_stop(std::uint64_t req_id, std::uint64_t turn, std::string_view vendor_sid) const {
    switch (harness_) {
        case Harness::Claude: {
            JsonValue::Object req;
            req["subtype"] = "interrupt";
            JsonValue::Object root;
            root["type"] = "control_request";
            root["request_id"] = "stop-" + std::to_string(req_id);
            root["request"] = JsonValue(std::move(req));
            return JsonValue(std::move(root)).dump();
        }
        case Harness::Antigravity:
        case Harness::Grok: {
            if (harness_ == Harness::Grok && turn != 0) grok_stop_said_ = true;
            JsonValue::Object p;
            p["sessionId"] = std::string(vendor_sid);
            // ACP's cancel is a notification, with no id (v1 driver.py:2061-2063, backends.py:2649).
            JsonValue::Object note;
            note["jsonrpc"] = "2.0";
            note["method"] = "session/cancel";
            note["params"] = JsonValue(std::move(p));
            return JsonValue(std::move(note)).dump();
        }
        case Harness::Codex:
        case Harness::Muse: {
            JsonValue::Object p;
            p[harness_ == Harness::Codex ? "threadId" : "sessionId"] = std::string(vendor_sid);
            if (harness_ == Harness::Codex && turn != 0 && turn == reply_turn_ && !codex_turn_id_.empty())
                p["turnId"] = codex_turn_id_;
            else if (harness_ == Harness::Codex && turn == 0 && own_turn_running())
                p["turnId"] = own_turn_id_;
            if (harness_ == Harness::Muse) {
                // v1 backends.py:2996-3000 and 3022-3026: an id of its own, and the turn it stops.
                p["commandId"] = new_muse_command_id(muse_clock_ms_);
                const auto& runs = muse_interrupt_turn_id();
                if (!runs.empty()) p["turnId"] = runs;
            }
            stop_calls_.insert(req_id);
            return build_jsonrpc_req(req_id, "turn/interrupt", JsonValue(std::move(p)));
        }
        case Harness::Mock:
            return proto::encode_server_message(proto::Stop{turn});
    }
    return {};
}

namespace {
constexpr std::string_view kGoalQueryId = "goal-get-";
constexpr std::string_view kGoalSetId = "goal-set-";
constexpr std::string_view kGoalClearId = "goal-clear-";
}

std::string HarnessAdapter::encode_goal_query() const {
    JsonValue::Object params;
    params["threadId"] = goal_.thread_id;
    JsonValue::Object root;
    root["jsonrpc"] = "2.0";
    root["id"] = std::string(kGoalQueryId) + std::to_string(goal_.revision);
    root["method"] = "thread/goal/get";
    root["params"] = JsonValue(std::move(params));
    return JsonValue(std::move(root)).dump();
}

std::string HarnessAdapter::encode_goal_command(std::string_view command) {
    auto request = goal_.make_request(command);
    if (!request || request->first == "thread/goal/get") return {};
    JsonValue::Object root;
    root["jsonrpc"] = "2.0";
    // The goal's revision as it was asked, which the answer is read by, then the request's own number.
    goal_request_ = std::string(request->first == "thread/goal/set" ? kGoalSetId : kGoalClearId) + std::to_string(goal_.revision) +
                    "-" + std::to_string(++goal_requests_);
    root["id"] = goal_request_;
    root["method"] = request->first;
    root["params"] = std::move(request->second);
    return JsonValue(std::move(root)).dump();
}

// True for the answer to encode_goal_query, whatever it says: a Codex with no goals refuses the question, which is no
// error of the turn that runs.
bool HarnessAdapter::take_codex_goal_answer(const JsonValue& doc, std::vector<proto::DriverMessage>& events_out) {
    if (harness_ != Harness::Codex || doc.get("method") != nullptr) return false;
    const auto id = doc.get_str("id");
    if (!id) return false;
    static constexpr std::pair<std::string_view, std::string_view> kAsked[] = {
        {kGoalQueryId, "thread/goal/get"}, {kGoalSetId, "thread/goal/set"}, {kGoalClearId, "thread/goal/clear"}};
    for (const auto& [head, method] : kAsked) {
        if (id->compare(0, head.size(), head) != 0) continue;
        const JsonValue* result = doc.get("result");
        if (result == nullptr) {
            // A command refused leaves the goal as it was; why goes to the log (docs/goals.md).
            const JsonValue* error = doc.get("error");
            if (method != "thread/goal/get")
                events_out.push_back(proto::Goal{"refused", error ? error->get_str("message").value_or("") : "", *id});
            return true;
        }
        if (method == "thread/goal/get" && result->get("goal") == nullptr) return true;
        bool changed = false;
        const std::uint64_t asked_at = std::strtoull(id->c_str() + head.size(), nullptr, 10);
        if (goal_.on_answer(method, *result, asked_at, &changed).is_ok() && changed) report_codex_goal(events_out);
        else if (method != "thread/goal/get") events_out.push_back(proto::Goal{"answered", {}});
        if (method != "thread/goal/get") std::get<proto::Goal>(events_out.back()).request = *id;
        return true;
    }
    return false;
}

// Only an active goal is one the AI works at (v1 codex_goal.py: any other status reports "cleared").
void HarnessAdapter::report_codex_goal(std::vector<proto::DriverMessage>& events_out) const {
    events_out.push_back(goal_.active() ? proto::Goal{"set", goal_.objective} : proto::Goal{"cleared", {}});
}

std::string HarnessAdapter::encode_model_list(std::uint64_t req_id, const std::string& cursor) const {
    if (harness_ != Harness::Codex && harness_ != Harness::Muse) return {};
    JsonValue::Object params;
    if (!cursor.empty()) params["cursor"] = cursor;
    return build_jsonrpc_req(req_id, "model/list", JsonValue(std::move(params)));
}

void HarnessAdapter::set_image_scope(CodexImageScope scope) {
    image_scope_ = std::move(scope);
}

// A message may arrive as deltas, as a completed item, in the final turn snapshot,
// or in all three. Use the item identity, never the text, to distinguish repeats.
void HarnessAdapter::emit_codex_item(const JsonValue& item, std::uint64_t active_turn,
                                     std::vector<proto::DriverMessage>& events_out) {
    if (item.get_str("type") != "agentMessage") {
        emit_codex_image(item, active_turn, events_out);
        return;
    }
    const auto text = item.get_str("text");
    if (!text || text->empty()) return;
    const auto id = item.get_str("id").value_or("");
    auto& emitted = codex_text_[id];
    // Only append a verified suffix. An unrelated revision cannot be spliced
    // at a byte offset taken from a different UTF-8 string.
    if (text->size() > emitted.size() && text->compare(0, emitted.size(), emitted) == 0) {
        events_out.push_back(proto::Text{active_turn, text->substr(emitted.size())});
        emitted = *text;
        in_text_block_ = true;
    }
    (void)seal_text_block(active_turn, events_out);
}

void HarnessAdapter::emit_codex_image(const JsonValue& item, std::uint64_t active_turn,
                                      std::vector<proto::DriverMessage>& events_out) {
    auto md = codex_images_.handle_item(item, image_scope_);
    if (!md) return;
    if (in_text_block_) {
        in_text_block_ = false;
        events_out.push_back(proto::TextEnd{active_turn});
    }
    events_out.push_back(proto::Text{active_turn, std::move(*md)});
    events_out.push_back(proto::TextEnd{active_turn});
}

agent_requests::Context HarnessAdapter::agent_request_context(std::uint64_t now_ms) {
    if (served_tools_lookup_) served_tools_ = served_tools_lookup_();
    agent_requests::Context ctx;
    ctx.harness = harness_;
    ctx.session = vendor_sid_;
    ctx.served = &served_tools_;
    ctx.claude_bypass = claude_permission_bypass_;
    ctx.max_reply_bytes = max_write_line_bytes(harness_);
    ctx.now_ms = now_ms;
    ctx.muse = &muse_approvals_;
    return ctx;
}

void HarnessAdapter::keep_agent_answer(agent_requests::Answer& ans) {
    for (auto& r : ans.replies) agent_replies_.push_back(std::move(r));
    for (auto& l : ans.log) agent_request_log_.push_back(std::move(l));
}

bool HarnessAdapter::answer_agent_request(const JsonValue& doc, std::uint64_t now_ms) {
    if (served_tools_lookup_) served_tools_ = served_tools_lookup_();
    const agent_requests::Context ctx = agent_request_context(now_ms);
    agent_requests::Answer ans;
    bool taken = false;
    switch (harness_) {
        case Harness::Claude:
            taken = agent_requests::answer_claude_control_request(doc, ctx, ans);
            break;
        case Harness::Muse:
            taken = muse_approvals_.on_line(doc, ctx, ans) || agent_requests::answer_jsonrpc_request(doc, ctx, ans);
            break;
        case Harness::Codex:
        case Harness::Grok:
        case Harness::Antigravity:
            taken = agent_requests::answer_jsonrpc_request(doc, ctx, ans);
            break;
        case Harness::Mock:
            break;
    }
    keep_agent_answer(ans);
    return taken;
}

void HarnessAdapter::muse_stuck_sent() {
    muse_spawns_.stuck_sent();
    muse_stuck_req_ = muse_last_steer_req_;
    // Nexus's own line, no message of anybody's: never given back, and the turn's end does not wait for it.
    if (const auto call = steer_calls_.find(muse_last_steer_req_); call != steer_calls_.end()) {
        steer_texts_.erase(call->second);
        in_flight_steers_.erase(call->second);
        steer_calls_.erase(call);
    }
    muse_stuck_tried_ = true;
}

bool HarnessAdapter::muse_stuck_answer(const JsonValue& doc) {
    if (harness_ != Harness::Muse || !muse_stuck_req_ || doc.get("method") || doc.get_u64("id") != muse_stuck_req_) {
        return false;
    }
    muse_stuck_req_.reset();
    if (const JsonValue* error = doc.get("error"); error && !error->is_null()) {
        muse_spawns_.stuck_refused();
        agent_request_log_.push_back("muse: the turn did not take the driver's line (code " +
                                     std::to_string(error->get_i64("code").value_or(0)) + "); it is owed to the next");
    } else {
        muse_spawns_.stuck_said();
    }
    return true;
}

std::optional<std::uint64_t> utc_seconds(std::string_view s) { return parse_iso8601_utc_seconds(s); }

// An ACP prompt that ended with another stopReason than its end (v1 backends.py:2738-2739).
static proto::Error ended_early(std::uint64_t turn, std::string_view stop_reason) {
    proto::Error cut;
    cut.turn = turn;
    cut.code = proto::ErrorCode::Harness;
    cut.cause = "The ACP harness ended the turn before completion (" + std::string(stop_reason.substr(0, 64)) + ").";
    return cut;
}

bool HarnessAdapter::take_agy_said(AgyReply::Said said, std::uint64_t active_turn,
                                   std::vector<proto::DriverMessage>& events_out) {
    if (active_turn == 0) return false;
    if (!said.text.empty()) {
        in_text_block_ = true;
        events_out.push_back(proto::Text{active_turn, std::move(said.text)});
    }
    if (!said.error) return false;
    (void)seal_text_block(active_turn, events_out);
    if (!said.notice.empty()) {
        events_out.push_back(proto::Text{active_turn, std::move(said.notice)});
        events_out.push_back(proto::TextEnd{active_turn});
    }
    clear_antigravity_turn_children(&events_out);
    active_mcp_calls_.clear();
    withdraw_untaken_steers();
    host_spent_ = true;
    events_out.push_back(std::move(*said.error));
    return true;
}

bool HarnessAdapter::end_agy_step(std::uint64_t active_turn, std::uint64_t now_ms,
                                  std::vector<proto::DriverMessage>& events_out) {
    if (active_turn != 0 && agy_reply_.keeps_back() &&
        take_agy_said(agy_reply_.release(active_turn, now_ms), active_turn, events_out)) {
        return true;
    }
    agy_reply_.step_ended();
    (void)seal_text_block(active_turn, events_out);
    return false;
}

void HarnessAdapter::tick_agent_requests(std::uint64_t now_ms) {
    if (harness_ != Harness::Muse) return;
    const agent_requests::Context ctx = agent_request_context(now_ms);
    agent_requests::Answer ans;
    muse_approvals_.tick(ctx, ans);
    keep_agent_answer(ans);
}

bool HarnessAdapter::acp_prompt_usage(const JsonValue& usage, proto::Usage& out) {
    if (!parse_acp_usage_fields(usage, out)) return false;
    uncache_input(out);
    return true;
}

bool HarnessAdapter::take_codex_tools_failure(const JsonValue& doc, std::uint64_t active_turn,
                                              std::vector<proto::DriverMessage>& events_out) {
    if (harness_ != Harness::Codex || doc.get("id") || doc.get_str("method") != "mcpServer/startupStatus/updated") return false;
    const JsonValue* params = doc.get("params");
    if (!params || params->get_str("name") != "nexus" || params->get_str("status") != "failed" ||
        (!vendor_sid_.empty() && params->get_str("threadId") != vendor_sid_)) {
        return false;
    }
    std::string why = params->get_str("error").value_or("");
    if (why.empty()) why = params->get_str("failureReason").value_or("");
    why = without_keys(why);
    if (why.size() > 600) {
        std::size_t end = 600;
        while (end > 0 && (static_cast<unsigned char>(why[end]) & 0xC0) == 0x80) --end;
        why.resize(end);
    }
    while (!why.empty() && why.back() == ' ') why.pop_back();
    proto::Error error;
    if (active_turn != 0) error.turn = active_turn;
    error.code = proto::ErrorCode::Harness;
    error.cause = "Codex could not load the nexus toolbox" + (why.empty() ? std::string(".") : ": " + why);
    error.fix = "Check the nexus tool server and restart the session.";
    events_out.push_back(std::move(error));
    tools_failed_ = true;
    return true;
}

Status HarnessAdapter::feed_vendor_line(std::string_view line, std::uint64_t active_turn,
                                        std::vector<proto::DriverMessage>& events_out,
                                        std::uint64_t now_ms, bool predates_prompt, bool stopped_children) {
    stray_answer_ = false;
    Status read = read_vendor_line(line, active_turn, events_out, now_ms, predates_prompt, stopped_children);
    if (read.is_ok()) {
        settle_turn_end(active_turn, events_out, now_ms);
        if (harness_ == Harness::Grok) grok_wake_after_turn(active_turn, events_out);
    }
    return read;
}

void HarnessAdapter::note_own_calls(const JsonValue& doc) {
    if (harness_ == Harness::Claude) {
        const auto type = doc.get_str("type").value_or("");
        if (type == "result") return own_calls_.clear();
        if ((type != "assistant" && type != "user") || !doc.get_str("parent_tool_use_id").value_or("").empty()) return;
        const JsonValue* msg = doc.get("message");
        const JsonValue* content = msg ? msg->get("content") : nullptr;
        if (!content || !content->as_array()) return;
        for (const auto& blk : *content->as_array()) {
            const auto kind = blk.get_str("type").value_or("");
            if (type == "assistant" && kind == "tool_use") {
                if (auto id = blk.get_str("id"); id && !id->empty()) own_calls_.insert(std::move(*id));
            } else if (type == "user" && kind == "tool_result") {
                own_calls_.erase(blk.get_str("tool_use_id").value_or(""));
            }
        }
    } else if (harness_ == Harness::Codex) {
        const auto method = doc.get_str("method").value_or("");
        const JsonValue* params = doc.get("params");
        if (!params || vendor_sid_.empty() || params->get_str("threadId") != vendor_sid_) return;
        if (method == "turn/started" || method == "turn/completed") return own_calls_.clear();
        if (method != "item/started" && method != "item/completed") return;
        const JsonValue* item = params->get("item");
        if (!item || item->get_str("type") != "mcpToolCall") return;
        const auto id = item->get_str("id").value_or("");
        if (method == "item/started") own_calls_.insert(id);
        else own_calls_.erase(id);
    }
}

Status HarnessAdapter::read_vendor_line(std::string_view line, std::uint64_t active_turn,
                                        std::vector<proto::DriverMessage>& events_out,
                                        std::uint64_t now_ms, bool predates_prompt, bool stopped_children) {
    events_out.clear();
    last_line_fault_ = VendorLineFault::None;
    if (line.empty()) return Status::ok();
    if (harness_ == Harness::Mock) {
        proto::DriverMessage dm;
        Status ds = proto::decode_driver_message(line, dm);
        if (!ds.is_ok()) return ds;
        events_out.push_back(std::move(dm));
        return Status::ok();
    }

    JsonValue doc;
    Status ps = parse_vendor_json(line, doc, proto::kMaxVendorLineBytes, proto::kMaxVendorLineValues);
    if (!ps.is_ok()) {
        last_line_fault_ = ps.message() == kJsonValueLimitRefusal ? VendorLineFault::TooManyValues
                                                                  : VendorLineFault::NotJson;
        return ps;
    }
    if (!doc.is_object()) {
        last_line_fault_ = VendorLineFault::NotObject;
        return Status::refused("vendor stream line must be a JSON object");
    }
    note_own_calls(doc);
    // A guard's hook call Claude waits on (hook_calls.h): no event of the turn; the session manager has it judged.
    if (harness_ == Harness::Claude) {
        HookCall call;
        if (take_claude_hook_callback(doc, call)) {
            hook_calls_.push_back(std::move(call));
            return Status::ok();
        }
    }
    if (muse_stuck_answer(doc)) return Status::ok();
    // Until a resume is answered the AI's own session is the one being resumed.
    if (harness_ == Harness::Muse && tool_link_.on_line(doc, vendor_sid_.empty() ? open_loaded_id_ : vendor_sid_, now_ms,
                                                        agent_replies_, agent_request_log_))
        return Status::ok();
    // A request the harness waits on is answered at once and is no event of the turn (swap row 2.4).
    if (answer_agent_request(doc, now_ms)) return Status::ok();
    if (take_codex_goal_answer(doc, events_out)) return Status::ok();
    if (take_call_answer(doc)) return Status::ok();
    {
        const auto answered = doc.get("method") == nullptr ? doc.get_u64("id") : std::nullopt;
        stray_answer_ = answered && p0_req_id_ != 0 && *answered != p0_req_id_ && steer_calls_.count(*answered) == 0;
    }

    if ((harness_ == Harness::Claude || harness_ == Harness::Codex) && active_turn != reply_turn_) {
        reply_turn_ = active_turn;
        in_text_block_ = false;
        claude_message_id_.clear();
        claude_reported_messages_.clear();
        codex_turn_id_.clear();
        codex_reply_turn_id_.clear();
        codex_text_.clear();
        codex_error_notice_.reset();
        codex_images_.reset();
    }

    if (harness_ == Harness::Claude) {
        claude_fed_ms_ = now_ms;
        const auto type = doc.get_str("type").value_or("");
        // Claude's own goal (v1 drivers/claude/src/driver.ts goalSaid): an active_goal of null says it was met.
        if (type == "active_goal") {
            if (const JsonValue* value = doc.get("value"); value != nullptr && value->is_null()) {
                events_out.push_back(proto::Goal{"cleared", {}});
            }
            return Status::ok();
        }
        // A turn Claude begins of its own, with no nexus turn open: the wake (v1 driver.ts take(), :2119-2133).
        const bool turn_line = (type == "stream_event" || type == "assistant" || type == "result") &&
                               doc.get_str("parent_tool_use_id").value_or("").empty();
        if (turn_line && claude_own_turn_quelled_) {
            // Up to its result, also past the open of a turn whose prompt waits behind it.
            if (type != "result") return Status::ok();
            claude_own_turn_quelled_ = false;
            claude_prompt_waits_ = false;
            // Of a stopped turn whose prompt was never written it is the end; of any other it says nothing.
            if (active_turn == 0 || !std::exchange(claude_quelled_ends_turn_, false)) return Status::ok();
        } else if (active_turn != 0 && claude_own_ends_ > 0 && type == "result") {
            // The own turn ended inside the turn that crossed it: after the last, Claude runs that turn's prompt.
            if (--claude_own_ends_ == 0) claude_prompt_waits_ = false;
            claude_rejected_.reset();
            claude_limit_said_.reset();
            (void)seal_text_block(active_turn, events_out);
            return Status::ok();
        }
        // The first result of this read can release a deferred prompt. Another
        // result already in the same batch cannot finish it or acknowledge its steers.
        if (predates_prompt && type == "result") {
            claude_rejected_.reset();
            claude_limit_said_.reset();
            (void)seal_text_block(active_turn, events_out);
            return Status::ok();
        }
        const bool requested = type == "result" ? std::exchange(claude_requested_, false) : claude_requested_;
        if (active_turn == 0 && claude_had_turn_ && turn_line) {
            if (claude_own_turn_lines_.empty()) {
                // With no request seen first (a harness that says none), the turn is what took the results queued (v1
                // driver.ts wake()).
                if (!requested) claude_hand_over_ms_.reset();
                const std::uint32_t commands = claude_finished_commands_;
                const std::uint32_t agents = static_cast<std::uint32_t>(claude_finished_.size()) - commands;
                std::string prompt;
                if (claude_finished_.empty()) {
                    prompt = "Sub-agents finished.";
                } else {
                    if (agents > 0) prompt += std::to_string(agents) + (agents == 1 ? " sub-agent" : " sub-agents");
                    if (agents > 0 && commands > 0) prompt += " and ";
                    if (commands > 0)
                        prompt += std::to_string(commands) + (commands == 1 ? " background command" : " background commands");
                    prompt += " finished:";
                    for (std::size_t i = 0; i < claude_finished_.size() && i < 16; ++i) prompt += "\n- " + claude_finished_[i];
                }
                claude_finished_.clear();
                claude_finished_commands_ = 0;
                events_out.push_back(proto::Wake{std::move(prompt), std::exchange(claude_finished_stopped_, false)});
            }
            claude_own_turn_lines_.emplace_back(line);
            claude_own_result_held_ = type == "result";
            if (claude_own_result_held_) {
                ++claude_own_results_held_;
                if (claude_hand_over_ms_) claude_hand_over_ms_ = now_ms;
            }
            return Status::ok();
        }
        if (type == "system") {
            const auto subtype = doc.get_str("subtype").value_or("");
            if (subtype == "local_command_output") {
                static constexpr std::string_view kSet = "Goal set: ";
                const std::string content = trim_ascii_copy(doc.get_str("content").value_or(""));
                if (content.compare(0, kSet.size(), kSet) == 0) {
                    events_out.push_back(proto::Goal{"set", content.substr(kSet.size())});
                } else if (content.compare(0, 12, "Goal cleared") == 0 || content == "No goal set") {
                    events_out.push_back(proto::Goal{"cleared", {}});
                } else {
                    // Why it did not take a goal command, when one waits for its answer (session_goal.cpp).
                    events_out.push_back(proto::Goal{"said", content});
                }
            }
            if (subtype == "status" && doc.get_str("status").value_or("") == "requesting") {
                claude_requested_ = true;  // it takes what is queued (v1 driver.ts take())
                claude_hand_over_ms_.reset();
            }
            note_claude_compaction(doc, subtype, events_out);
            if (subtype == "init") {
                claude_init_version_ = doc.get_str("claude_code_version").value_or("");
                if (auto sid = doc.get_str("session_id"); sid && !sid->empty()) {
                    vendor_sid_ = *sid;
                    events_out.push_back(proto::Session{*sid});
                }
                if (const auto window = claude_answers_as(doc.get_str("model"))) {
                    proto::MeterUpdate meter;
                    meter.context_window = window;
                    events_out.push_back(std::move(meter));
                }
                return Status::ok();
            }
            if (subtype == "task_started" && !doc.get_bool("ambient").value_or(false)) {
                const auto task_id = doc.get_str("task_id").value_or("");
                if (task_id.empty()) return Status::ok();
                const auto run_id = doc.get_str("run_id").value_or("");
                const auto task_type = doc.get_str("task_type").value_or("");
                const bool is_agent = (task_type == "local_agent") ||
                                      !doc.get_str("subagent_type").value_or("").empty() ||
                                      (doc.get_i64("spawn_depth").value_or(0) > 0);
                const auto is_bg_opt = doc.get_bool("is_backgrounded");
                const bool has_parent = !doc.get_str("parent_task_id").value_or("").empty();
                const std::size_t before = active_children_.size();
                const bool is_bg_task = is_bg_opt.value_or(false) ||
                                        (!is_bg_opt.has_value() && task_type != "local_bash");
                const bool counted = is_agent || is_bg_task;
                bool migrated = false;
                const auto tuid = doc.get_str("tool_use_id");
                if (tuid && !tuid->empty()) {
                    // Migrated from tool_use_id to canonical task_id: release pending bg tool_use marker.
                    claude_bg_tool_uses_.erase(*tuid);
                    claude_fg_tool_to_task_.erase(*tuid);
                    if (record_child_end(*tuid)) migrated = true;
                }
                claude_foreground_.erase(task_id);
                claude_background_.erase(task_id);
                claude_commands_.erase(task_id);
                // v1 driver.ts:2150-2156: an agent's description is its label; a shell's only where its call named one.
                if (tuid && !tuid->empty()) claude_runs_.task_started(task_id, *tuid);
                const std::string label = (is_agent || (tuid && claude_runs_.explicit_call(*tuid)))
                                              ? doc.get_str("description").value_or("")
                                              : std::string();
                claude_runs_.keep_label(task_id, label);
                if (counted) {
                    claude_task_run_id_[task_id] = run_id;
                    if (!is_agent) claude_commands_.insert(task_id);
                    if (is_bg_task && !has_parent) {
                        claude_background_.insert(task_id);
                    } else if (is_agent && !is_bg_task && tuid && !tuid->empty()) {
                        claude_fg_tool_to_task_[*tuid] = task_id;
                    }
                    const auto run = claude_runs_.run(task_id);
                    record_child_start(task_id, label, run.first, run.second);
                    // record_child_start stores the call's model (claude_runs_). A sub-agent message may
                    // already have named the one it runs under the tool id.
                    if (tuid && !tuid->empty()) {
                        if (auto mit = claude_tool_models_.find(*tuid);
                            mit != claude_tool_models_.end() && !mit->second.empty()) {
                            child_runs_[task_id].first = mit->second;
                        }
                        // Only counted tasks. A foreground bash task_started is never a child,
                        // and its task_notification does not reach record_child_end.
                        claude_tool_to_task_[*tuid] = task_id;
                    }
                } else {
                    (void)record_child_end(task_id);
                    claude_task_run_id_.erase(task_id);
                    claude_foreground_[task_id] = run_id;
                }
                if (active_children_.size() != before || migrated) {
                    events_out.push_back(make_child_agents_msg());
                }
                return Status::ok();
            }
            if (subtype == "task_updated") {
                const JsonValue* patch = doc.get("patch");
                if (patch && patch->get_bool("is_backgrounded").value_or(false)) {
                    const auto task_id = doc.get_str("task_id").value_or("");
                    const auto run_id = doc.get_str("run_id").value_or("");
                    const bool has_parent = !doc.get_str("parent_task_id").value_or("").empty();
                    if (!task_id.empty()) {
                        const std::size_t before = active_children_.size();
                        if (auto it = claude_foreground_.find(task_id);
                            it != claude_foreground_.end() && (run_id.empty() || it->second == run_id)) {
                            claude_task_run_id_[task_id] = it->second;
                            claude_foreground_.erase(it);
                            claude_commands_.insert(task_id);
                            const auto run = claude_runs_.run(task_id);
                            record_child_start(task_id, claude_runs_.kept_label(task_id), run.first, run.second);
                        }
                        if (active_children_.count(task_id) > 0 &&
                            (run_id.empty() || claude_task_run_id_[task_id] == run_id) && !has_parent) {
                            claude_background_.insert(task_id);
                        }
                        if (active_children_.size() != before) {
                            events_out.push_back(make_child_agents_msg());
                        }
                    }
                }
                return Status::ok();
            }
            if (subtype == "task_notification") {
                const auto task_id = doc.get_str("task_id").value_or("");
                const auto run_id = doc.get_str("run_id").value_or("");
                const auto status = doc.get_str("status").value_or("");
                if (auto it = claude_foreground_.find(task_id);
                    it != claude_foreground_.end() && (run_id.empty() || it->second == run_id)) {
                    claude_foreground_.erase(it);
                }
                const auto rit = claude_task_run_id_.find(task_id);
                if (!task_id.empty() &&
                    (run_id.empty() || (rit != claude_task_run_id_.end() && rit->second == run_id))) {
                    const bool was_bg = claude_background_.erase(task_id) > 0;
                    const bool was_command = claude_commands_.erase(task_id) > 0;
                    const auto label_it = active_children_.find(task_id);
                    const std::string label = label_it != active_children_.end() ? label_it->second : task_id;
                    claude_task_run_id_.erase(task_id);
                    for (auto fit = claude_fg_tool_to_task_.begin(); fit != claude_fg_tool_to_task_.end();) {
                        if (fit->second == task_id) fit = claude_fg_tool_to_task_.erase(fit);
                        else ++fit;
                    }
                    if (record_child_end(task_id)) {
                        claude_runs_.task_ended(task_id);
                        // No wake here: Claude begins a turn of its own to hand the result over, and that turn is the
                        // wake (adopts_own_turn). Only a stopped task wakes nothing (v1 driver.ts:2182-2201).
                        if (was_bg && status != "stopped") {
                            const auto summary = doc.get_str("summary").value_or(status);
                            // The wake can come in another read, after the count reached zero.
                            claude_finished_stopped_ = stopped_children && (claude_finished_.empty() || claude_finished_stopped_);
                            claude_finished_.push_back(summary.empty() ? label : label + ": " + summary);
                            if (was_command) ++claude_finished_commands_;
                            claude_hand_over_ms_ = now_ms;
                        }
                        events_out.push_back(make_child_agents_msg());
                    }
                }
                return Status::ok();
            }
            if (subtype == "background_tasks_changed") {
                if (const JsonValue* tasks = doc.get("tasks"); tasks && tasks->as_array()) {
                    std::set<std::string> live_ids;
                    for (const auto& t : *tasks->as_array()) {
                        if (t.get_bool("ambient").value_or(false)) continue;
                        if (auto tid = t.get_str("task_id"); tid && !tid->empty()) live_ids.insert(*tid);
                    }
                    bool changed = false;
                    bool ended_bg = false;
                    std::vector<std::string> to_remove;
                    for (const auto& kv : active_children_) {
                        if (live_ids.count(kv.first) > 0) continue;
                        if (claude_commands_.count(kv.first) > 0 || claude_background_.count(kv.first) > 0) {
                            to_remove.push_back(kv.first);
                        }
                    }
                    for (const auto& id : to_remove) {
                        if (claude_background_.erase(id) > 0) ended_bg = true;
                        claude_commands_.erase(id);
                        claude_task_run_id_.erase(id);
                        if (record_child_end(id)) changed = true;
                        claude_runs_.task_ended(id);
                    }
                    // One roster can remove every old task and add replacements
                    // without ever reporting zero. Labels and counts can be identical.
                    const bool retired_group = !to_remove.empty() && active_children_.empty();
                    for (const auto& t : *tasks->as_array()) {
                        if (t.get_bool("ambient").value_or(false)) continue;
                        const auto tid = t.get_str("task_id").value_or("");
                        if (tid.empty() || active_children_.count(tid) > 0) continue;
                        claude_foreground_.erase(tid);
                        claude_task_run_id_[tid] = t.get_str("run_id").value_or("");
                        const bool is_agent = (t.get_str("task_type").value_or("") == "local_agent") ||
                                              !t.get_str("subagent_type").value_or("").empty();
                        if (!is_agent) claude_commands_.insert(tid);
                        if (t.get_str("parent_task_id").value_or("").empty()) claude_background_.insert(tid);
                        // v1 driver.ts:2236-2244: an agent's words, or words a call named; else the start's label.
                        const auto words = t.get_str("description").value_or("");
                        const std::string label = (is_agent || claude_runs_.explicit_words(words))
                                                      ? words
                                                      : claude_runs_.kept_label(tid);
                        const auto run = claude_runs_.run(tid);
                        record_child_start(tid, label, run.first, run.second);
                        changed = true;
                    }
                    if (changed) {
                        // A background result can reach Claude without a task summary.
                        if (ended_bg && claude_finished_.empty()) claude_finished_stopped_ = stopped_children;
                        auto children = make_child_agents_msg();
                        children.replaced_group = retired_group && children.count != 0 && !predates_prompt;
                        events_out.push_back(std::move(children));
                    }
                }
                return Status::ok();
            }
            return Status::ok();
        }
        if (type == "stream_event") {
            if (!active_turn || !doc.get_str("parent_tool_use_id").value_or("").empty()) return Status::ok();
            if (const JsonValue* ev = doc.get("event")) {
                const auto et = ev->get_str("type").value_or("");
                if (et == "message_start") {
                    const auto* msg = ev->get("message");
                    claude_message_id_ = msg ? msg->get_str("id").value_or("") : "";
                } else if (et == "content_block_delta") {
                    if (const JsonValue* d = ev->get("delta"); d && d->get_str("type") == "text_delta") {
                        const auto delta = d->get_str("text").value_or("");
                        if (!delta.empty()) {
                            if (!claude_message_id_.empty()) {
                                claude_reported_messages_.insert(claude_message_id_);
                            }
                            in_text_block_ = true;
                            events_out.push_back(proto::Text{active_turn, delta});
                        }
                    }
                } else if (et == "message_stop") {
                    // Claude can split a word between two content blocks.
                    (void)seal_text_block(active_turn, events_out);
                    claude_message_id_.clear();
                }
            }
            return Status::ok();
        }
        if (type == "assistant") {
            // A sub-agent's own message (v1 driver.ts assistant case). Its tool_use is not a
            // child of the main AI. Its message.model is how that child's model is learned,
            // so this return is after the model update, not before it.
            const std::string parent_tool = doc.get_str("parent_tool_use_id").value_or("");
            if (!parent_tool.empty()) {
                // The model in ClaudeChildRuns too: a child's {model, effort} by its call (swap row 2.11).
                const JsonValue* sub = doc.get("message");
                const auto sub_model = sub ? sub->get_str("model").value_or("") : std::string();
                if (claude_runs_.subagent_model(parent_tool, sub_model) && refresh_claude_child_runs()) {
                    events_out.push_back(make_child_agents_msg());
                }
                if (const JsonValue* msg = doc.get("message")) {
                    if (auto model = msg->get_str("model"); model && !model->empty()) {
                        const std::string clean = proto::sanitize_child_model(*model);
                        if (!clean.empty()) {
                            // Kept by tool id even when task_started has not run, or has
                            // already moved the child onto the task id.
                            if (!claude_tool_models_.count(parent_tool)) {
                                while (claude_tool_models_.size() >= 256 &&
                                       !claude_tool_model_order_.empty()) {
                                    const std::string oldest = claude_tool_model_order_.front();
                                    claude_tool_model_order_.pop_front();
                                    claude_tool_models_.erase(oldest);
                                }
                                claude_tool_model_order_.push_back(parent_tool);
                            }
                            claude_tool_models_[parent_tool] = clean;
                            std::string child_id = parent_tool;
                            if (auto mapped = claude_tool_to_task_.find(parent_tool);
                                mapped != claude_tool_to_task_.end()) {
                                child_id = mapped->second;
                            }
                            if (active_children_.find(child_id) != active_children_.end()) {
                                auto& run = child_runs_[child_id];
                                if (run.first != clean) {
                                    run.first = clean;
                                    events_out.push_back(make_child_agents_msg());
                                }
                            }
                        }
                    }
                }
                return Status::ok();
            }
            // A failed login is the SDK's typed error, never the words alone (v1 driver.ts:2373-2377, 2710-2730). A
            // sub-agent's own message is never one: v1 reads only the main AI's assistant message (driver.ts:2293-2304).
            if (const auto code = doc.get_str("error"); active_turn && code && !code->empty()) {
                std::string said;
                const JsonValue* msg = doc.get("message");
                const JsonValue* content = msg ? msg->get("content") : nullptr;
                if (content && content->as_array()) {
                    for (const auto& blk : *content->as_array()) {
                        if (blk.get_str("type") != "text") continue;
                        if (!said.empty()) said += ' ';
                        said += blk.get_str("text").value_or("");
                    }
                }
                if (auto login = claude_login_error(*code, said, active_turn)) {
                    // The error ends the turn, and its driver stays when only the network failed: the rest of the turn, up to
                    // its result, is no turn of Claude's own.
                    if (login->code == proto::ErrorCode::Unreachable) claude_own_turn_quelled_ = true;
                    events_out.push_back(std::move(*login));
                    return Status::ok();
                }
                if (*code == "rate_limit") {
                    claude_limit_said_ = ClaudeRejected{active_turn, claude_limit_named(said), std::nullopt};
                    if (claude_limit_said_->code == proto::ErrorCode::UsageLimit)
                        claude_limit_said_->resets_at = reset_from_words(said, now_ms, local_zone());
                }
            }
            if (const JsonValue* msg = doc.get("message")) {
                // What the conversation holds, by the AI's own last message (v1 driver.ts meterContextUsed): Claude's
                // result does not say it.
                proto::MeterUpdate meter;
                if (active_turn && !doc.get("error")) meter.context_window = claude_answers_as(msg->get_str("model"));
                if (const JsonValue* u = msg->get("usage"); u && u->is_object() && active_turn && !doc.get("error")) {
                    std::uint64_t held = 0;
                    bool told = false;
                    for (const char* part : {"input_tokens", "output_tokens", "cache_read_input_tokens", "cache_creation_input_tokens"}) {
                        const auto n = u->get_u64(part);
                        told = told || n.has_value();
                        held += n.value_or(0);
                    }
                    if (told) meter.context_used = held;
                }
                if (meter.context_used || meter.context_window) events_out.push_back(std::move(meter));
                if (const JsonValue* content = msg->get("content"); content && content->as_array()) {
                    const auto mid = msg->get_str("id").value_or("");
                    const bool fallback = active_turn && !doc.get("error") &&
                        doc.get_str("parent_tool_use_id").value_or("").empty() &&
                        !claude_reported_messages_.count(mid);
                    const std::string_view raw_blocks = raw_member(raw_member(line, "message"), "content");
                    std::size_t block = 0;
                    for (const auto& blk : *content->as_array()) {
                        const std::size_t block_index = block++;
                        const auto block_type = blk.get_str("type").value_or("");
                        if (fallback && blk.get_str("type") == "text") {
                            const auto text = blk.get_str("text").value_or("");
                            if (text.empty()) continue;
                            if (!mid.empty()) claude_reported_messages_.insert(mid);
                            (void)seal_text_block(active_turn, events_out);
                            events_out.push_back(proto::Text{active_turn, text});
                            events_out.push_back(proto::TextEnd{active_turn});
                        } else if (block_type == "tool_use" || block_type == "server_tool_use" ||
                                   block_type == "mcp_tool_use") {
                            if (active_turn) (void)seal_text_block(active_turn, events_out);
                            const auto name = blk.get_str("name").value_or("tool");
                            const auto id = blk.get_str("id").value_or("");
                            std::string summary;
                            bool run_in_bg = false;
                            if (const JsonValue* inp = blk.get("input")) {
                                summary = inp->get_str("description")
                                              .value_or(inp->get_str("command").value_or(inp->get_str("path").value_or("")));
                                run_in_bg = inp->get_bool("run_in_background").value_or(false);
                            }
                            // A bus send is no tool line (v1 drivers/claude/src/driver.ts:2404): the other AI's
                            // transcript shows it.
                            if (name != "mcp__nexus__nexus_bus_send" && name != "nexus_bus_send") {
                                std::string shown = one_line(name);
                                if (shown.empty()) shown = "tool";
                                events_out.push_back(proto::Tool{
                                    active_turn, std::move(shown),
                                    claude_tool_summary(name, blk.get("input"),
                                                        raw_member(raw_element(raw_blocks, block_index), "input"))});
                            }
                            if (doc.get_str("parent_tool_use_id").value_or("").empty()) {
                                claude_runs_.tool_call(id, name, blk.get("input"));
                            }
                            if (auto edit = claude_file_edit(name, blk.get("input")); edit && !id.empty()) claude_edits_[id] = std::move(*edit);
                            if (!id.empty() &&
                                ((name == "Task" || name == "Agent") || (name == "Bash" && run_in_bg) || name == "Monitor")) {
                                if (run_in_bg || name == "Monitor") claude_bg_tool_uses_.insert(id);
                                // Its own description only: never a shell's command (it can hold a secret).
                                const JsonValue* inp = blk.get("input");
                                const auto run = claude_runs_.run(id);
                                record_child_start(id, inp ? inp->get_str("description").value_or("") : std::string(),
                                                   run.first, run.second);
                                events_out.push_back(make_child_agents_msg());
                            }
                        }
                    }
                }
            }
            return Status::ok();
        }
        if (type == "user") {
            if (const JsonValue* msg = doc.get("message")) {
                if (const JsonValue* content = msg->get("content"); content && content->as_array()) {
                    bool changed = false;
                    for (const auto& blk : *content->as_array()) {
                        if (blk.get_str("type").value_or("") == "tool_result") {
                            if (auto tid = blk.get_str("tool_use_id"); tid && !tid->empty()) {
                                const bool is_err = blk.get_bool("is_error").value_or(false);
                                if (auto edit = claude_edits_.extract(*tid); !edit.empty() && !is_err) file_edits_.push_back(std::move(edit.mapped()));
                                const bool was_bg_launch = claude_bg_tool_uses_.erase(*tid) > 0;
                                if (!was_bg_launch || is_err) {
                                    if (record_child_end(*tid)) changed = true;
                                }
                                if (auto fit = claude_fg_tool_to_task_.find(*tid);
                                    fit != claude_fg_tool_to_task_.end()) {
                                    const std::string fg_task_id = fit->second;
                                    claude_fg_tool_to_task_.erase(fit);
                                    claude_task_run_id_.erase(fg_task_id);
                                    claude_commands_.erase(fg_task_id);
                                    claude_background_.erase(fg_task_id);
                                    if (record_child_end(fg_task_id)) changed = true;
                                }
                            }
                        }
                    }
                    if (changed) events_out.push_back(make_child_agents_msg());
                }
            }
            return Status::ok();
        }
        if (type == "rate_limit_event") {
            // Only a turn's failure takes this observation (v1 driver.ts:2271-2283): the window says which limit it
            // is (Fable's own week a model limit, the five-hour or the week a usage limit, any other a rate limit)
            // and when it resets. A turn that ends well after it had no limit at all.
            const JsonValue* info = doc.get("rate_limit_info");
            if (info && active_turn && info->get_str("status").value_or("") == "rejected") {
                const std::string window = info->get_str("rateLimitType").value_or("");
                if (!window.empty()) {
                    ClaudeRejected r;
                    r.turn = active_turn;
                    r.code = window == "seven_day_fable" ? proto::ErrorCode::ModelLimit
                             : (window == "five_hour" || window == "seven_day") ? proto::ErrorCode::UsageLimit
                                                                                : proto::ErrorCode::RateLimit;
                    if (const auto at = info->get_u64("resetsAt"); at && *at > 0 && *at <= proto::kMaxInteger)
                        r.resets_at = at;
                    claude_rejected_ = r;
                }
            }
            return Status::ok();
        }
        if (type == "command_lifecycle") {
            const std::string state = doc.get_str("state").value_or("");
            const std::string cmd_uuid = doc.get_str("command_uuid").value_or("");
            if (!cmd_uuid.empty()) {
                for (auto it = claude_steers_.begin(); it != claude_steers_.end(); ++it) {
                    if (it->uuid != cmd_uuid) continue;
                    if (state == "started" || state == "completed") {
                        if (!it->taken) {
                            it->taken = true;
                            in_flight_steers_.erase(it->steer_id);
                            delivered_steers_.push_back(it->steer_id);
                        }
                        if (state == "completed") {
                            claude_steers_.erase(it);
                        }
                        // Claude runs on in this turn, with this steer: one written after it is taken in by this run or
                        // has its own after it, so its wait begins at this run's result (the next boundary), not before.
                        claude_awaiting_steer_ack_ = false;
                        claude_boundary_result_ms_ = 0;
                    }
                    break;
                }
            }
            return Status::ok();
        }
        if (type == "result") {
            if (!active_turn) return Status::ok();
            if (in_text_block_) {
                in_text_block_ = false;
                events_out.push_back(proto::TextEnd{active_turn});
            }
            // Mark any steer named in user_message_uuid / user_message_uuids as taken & delivered.
            std::set<std::string> done_uuids;
            if (auto u1 = doc.get_str("user_message_uuid"); u1 && !u1->empty()) done_uuids.insert(*u1);
            if (const JsonValue* arr = doc.get("user_message_uuids"); arr && arr->as_array()) {
                for (const auto& el : *arr->as_array()) {
                    if (const auto* sv = el.as_string(); sv && !sv->empty()) done_uuids.insert(*sv);
                }
            }
            for (auto& cs : claude_steers_) {
                if (done_uuids.count(cs.uuid) > 0 && !cs.taken) {
                    cs.taken = true;
                    in_flight_steers_.erase(cs.steer_id);
                    delivered_steers_.push_back(cs.steer_id);
                    claude_awaiting_steer_ack_ = false;     // the awaited run was this steer's: this is its boundary
                    claude_boundary_result_ms_ = 0;
                }
            }
            // Erase steers already taken/started (completed by this result); keep any pushed-but-not-yet-taken
            // steers! If any steer is still waiting to run, this is the pre-steer boundary result (L25 of
            // claude-2.1.322-steer-boundary.jsonl): suppress proto::Done so the nexus turn stays open!
            claude_steers_.erase(
                std::remove_if(claude_steers_.begin(), claude_steers_.end(),
                               [](const ClaudeSteer& cs) { return cs.taken; }),
                claude_steers_.end());
            if (!claude_steers_.empty()) {
                // Only a good result of a turn nobody is stopping has a run of the steer after it (v1 driver.ts:2476-2483);
                // any other ends the turn, and what Claude had not taken goes back.
                const bool good = !doc.get_bool("is_error").value_or(false) &&
                                  doc.get_str("subtype").value_or("success") == "success" &&
                                  claude_stopping_turn_ != active_turn;
                if (good && !claude_awaiting_steer_ack_) {
                    // First pre-steer boundary result: suppress Done while waiting boundedly for steer ack.
                    claude_awaiting_steer_ack_ = true;
                    claude_boundary_result_ms_ = now_ms;
                    return Status::ok();
                }
                // Case B: a failed or stopped turn, or a second result without acking the untaken steer(s) — never suppress
                // Done a second time; mark untaken steers for requeue and close the turn cleanly.
                for (const auto& s : claude_steers_) {
                    in_flight_steers_.erase(s.steer_id);
                    refused_steers_.insert(s.steer_id);
                    claude_untaken_steers_.push_back(s);
                }
                claude_steers_.clear();
                claude_awaiting_steer_ack_ = false;
                claude_boundary_result_ms_ = 0;
            } else {
                claude_awaiting_steer_ack_ = false;
                claude_boundary_result_ms_ = 0;
            }
            proto::Done done;
            done.turn = active_turn;
            const bool is_err = doc.get_bool("is_error").value_or(false);
            done.outcome = is_err ? proto::Outcome::Error : proto::Outcome::Ok;
            // The turn failed after Claude rejected a window of it: that is the turn's limit (v1 driver.ts:2508-2529),
            // with the window's reset time for a usage or a rate limit.
            // With no window rejected, or beside one, Claude's error message may name the limit in words alone.
            auto rejected = std::exchange(claude_rejected_, std::nullopt);
            if (rejected && rejected->turn != active_turn) rejected.reset();
            const bool window = rejected.has_value();
            const auto named = std::exchange(claude_limit_said_, std::nullopt);
            if (named && named->turn == active_turn && (!rejected || named->code == proto::ErrorCode::ModelLimit)) rejected = named;
            // A window that gave no time of its own: the words' one, for the account's limit alone.
            if (rejected && named && named->turn == active_turn && rejected->code == proto::ErrorCode::UsageLimit && !rejected->resets_at)
                rejected->resets_at = named->resets_at;
            if (rejected && is_err) {
                proto::Error err;
                err.turn = active_turn;
                err.code = rejected->code;
                err.ambiguous = !window;
                // The cause is Claude's own words for the failed turn, as v1 takes them (driver.ts:2484: the result
                // when the subtype is success, else its errors joined); nexus adds none of its own.
                std::string said;
                if (doc.get_str("subtype").value_or("") == "success") {
                    said = doc.get_str("result").value_or("");
                } else if (const JsonValue* errs = doc.get("errors"); errs && errs->as_array()) {
                    for (const auto& e : *errs->as_array()) {
                        const auto text = e.as_string();
                        if (!text) continue;
                        if (!said.empty()) said += "; ";
                        said += *text;
                    }
                }
                // Whichever window was rejected, the words can say that another model goes on.
                if (names_a_models_limit(said)) err.code = proto::ErrorCode::ModelLimit;
                err.cause = std::move(said);
                if (err.code != proto::ErrorCode::ModelLimit) err.resets_at = rejected->resets_at;
                events_out.push_back(std::move(err));
            }
            done.session_cost_usd = doc.get_double("total_cost_usd");
            // The context's size, by the model that answered, or by the only one there is (v1 driver.ts recordResultMeter).
            if (const JsonValue* per = doc.get("modelUsage"); per && per->is_object()) {
                constexpr std::size_t kMostModels = 64;  // far more than one harness offers
                for (const auto& [model, use] : *per->as_object()) {
                    const auto size = use.get_u64("contextWindow").value_or(0);
                    if (size && !model.empty() && (claude_windows_.size() < kMostModels || claude_windows_.count(model)))
                        claude_windows_[model] = size;
                }
                auto window = claude_answers_as(claude_model_);
                if (!window && per->as_object()->size() == 1) {
                    const auto only = claude_windows_.find(per->as_object()->begin()->first);
                    if (only != claude_windows_.end()) window = only->second;
                }
                if (window) {
                    proto::MeterUpdate meter;
                    meter.context_window = window;
                    events_out.push_back(std::move(meter));
                }
            }
            if (const JsonValue* u = doc.get("usage")) {
                proto::Usage pu;
                pu.input = u->get_u64("input_tokens");
                pu.output = u->get_u64("output_tokens");
                pu.cache_read = u->get_u64("cache_read_input_tokens");
                pu.cache_write = u->get_u64("cache_creation_input_tokens");
                pu.context_used = doc.get_u64("context_used");
                pu.context_window = doc.get_u64("context_window");
                done.usage = pu;
            }
            events_out.push_back(std::move(done));
            return Status::ok();
        }
        return Status::ok();
    }

    // JSON-RPC 2.0 notifications & responses for Antigravity (ACP), Grok (ACP), Codex, Muse:
    const auto method = doc.get_str("method").value_or("");
    const JsonValue* params = doc.get("params");
    const JsonValue* result = doc.get("result");
    const JsonValue* error_obj = doc.get("error");

    claude_fed_ms_ = now_ms;
    if ((harness_ == Harness::Grok || harness_ == Harness::Antigravity) && result && result->is_object()) {
        // initialize's answer says whether prompts may carry pictures (v1 _acp_prompt: caps.promptCapabilities.image).
        if (const JsonValue* caps = result->get("agentCapabilities"); caps && caps->is_object()) {
            const JsonValue* prompt = caps->get("promptCapabilities");
            acp_takes_images_ = prompt && prompt->is_object() && prompt->get_bool("image") == true;
        }
    }
    // Row 2.3: the session-open's answer binds the session id; until it comes, an ACP load's notifications are its
    // replay of the conversation and are dropped, all but Grok's model list (v1 backends.py capture_replay, 2197-2202).
    bool open_answered = false;
    if (open_req_id_ != 0 && method.empty() && doc.get_u64("id") == open_req_id_) {
        open_req_id_ = 0;
        const std::string loaded = std::move(open_loaded_id_);
        open_loaded_id_.clear();
        if (result && result->is_object() && !codex_thread_bound_) {
            std::string id = result->get_str("sessionId").value_or("");
            if (id.empty() && harness_ == Harness::Muse) {
                // Muse names it session.sessionId (v1 backends.py:2888; fixtures/muse-1.4.25-steer-wait.json).
                if (const JsonValue* ses = result->get("session"); ses && ses->is_object()) {
                    id = ses->get_str("sessionId").value_or(ses->get_str("id").value_or(""));
                }
            }
            if (id.empty()) id = loaded;  // an ACP load answers with no id: the one loaded (v1 backends.py:2256)
            if (!id.empty()) {
                vendor_sid_ = id;
                events_out.push_back(proto::Session{id});
                open_answered = true;
            }
        }
    } else if (open_req_id_ != 0 && !open_loaded_id_.empty() && !doc.get("id") && is_load_replay(harness_, method)) {
        // Only notifications are replay. A request (id and method) is the agent waiting on an answer, during a load
        // as at any time (v1 driver.py Rpc.read 393-414); answer_agent_request above answers it.
        return Status::ok();
    }
    // After the replay drop: a replayed title is not this session's. Codex is never dropped there.
    if (harness_ == Harness::Codex) take_codex_name_line(method, params, events_out);
    if (harness_ == Harness::Muse) take_muse_name_line(method, params, events_out);
    if (harness_ == Harness::Grok || harness_ == Harness::Antigravity)
        take_acp_title_line(method, params, events_out);

    if (harness_ == Harness::Grok && params && params->is_object() && !method.empty() &&
        grok_own_line(line, method, *params, active_turn, events_out)) {
        return Status::ok();
    }

    if (!error_obj && doc.get("result")) {
        // A steer's call the harness took: its words are no longer nexus's to give back, and it is delivered now.
        const auto id = doc.get_u64("id");
        if (const auto call = id ? steer_calls_.find(*id) : steer_calls_.end(); call != steer_calls_.end()) {
            const std::uint64_t steer_id = call->second;
            steer_texts_.erase(steer_id);
            if (in_flight_steers_.erase(steer_id) != 0) {
                delivered_steers_.push_back(steer_id);
            }
            const JsonValue* res = doc.get("result");
            if (!res || !res->is_object() || !res->get_str("stopReason")) {
                steer_calls_.erase(call);
            }
        }
    }

    // The account checks (v1 backends.py:2252-2253, muse_account.py:444-457).
    if (account_check_answered(doc, active_turn, events_out)) return Status::ok();

    take_turn_start_answer(doc, active_turn);
    // The request ID owns the answer, even when a steer failure sounds like a prompt failure.
    const auto agy_steer = harness_ == Harness::Antigravity ? extract_steer_id_from_doc(doc) : std::nullopt;
    if (agy_steer && in_flight_steers_.count(*agy_steer) == 0) return Status::ok();
    if (harness_ == Harness::Grok && method.empty() && grok_billing_answered(doc, events_out)) return Status::ok();
    if (harness_ == Harness::Grok && active_turn != 0 && method == "_x.ai/session/prompt_complete" && params &&
        params->is_object() && params->get_str("sessionId") == vendor_sid_) {
        grok_completion_refusal_ = grok_completion_refusal(*params, active_turn);
    }
    if (error_obj && error_obj->is_object()) {
        const auto cause = error_obj->get_str("message").value_or("harness JSON-RPC error");
        if (!agy_steer && cause.rfind("The driver failed the turn: ", 0) == 0) {
            // An exception's message may mention quota or rate limits. It is still a driver failure.
            if (active_turn != 0 && doc.get_u64("id") == p0_req_id_) {
                proto::Error error;
                error.cause = cause;
                error.turn = active_turn;
                error.code = proto::ErrorCode::Harness;
                events_out.push_back(std::move(error));
            }
            return Status::ok();
        }
        // The answer to a request that checks the login (v1 driver.py:540-582).
        if (const auto id = doc.get_u64("id")) {
            if (auto it = login_requests_.find(*id); it != login_requests_.end()) {
                const std::string asked = it->second;
                login_requests_.erase(it);
                if (auto login = rpc_login_refusal(asked, *error_obj,
                                                   active_turn > 0 ? std::optional<std::uint64_t>(active_turn)
                                                                   : std::nullopt)) {
                    events_out.push_back(std::move(*login));
                    return Status::ok();
                }
            }
        }
        if (harness_ == Harness::Antigravity) {
            if (const auto steer_id = agy_steer) {
                in_flight_steers_.erase(*steer_id);
                const bool silent_ok = is_silent_turn_error_obj(*error_obj) &&
                                       (tools_used_ || person_steers_.count(*steer_id) == 0);
                if (silent_ok) {
                    // v1 driver.py:472-493: a steer's answer only marks it answered; its usage is never counted
                    // (only the prompt's own result is, backends.py:2730).
                    delivered_steers_.push_back(*steer_id);
                    steer_texts_.erase(*steer_id);
                } else {
                    give_back_refused(*steer_id);
                    person_steers_.erase(*steer_id);
                    refused_steers_.insert(*steer_id);
                }
                prompt_generating_ = !in_flight_steers_.empty();
                // The primary end may already have arrived. A refusal finishes
                // the wait too, with its words given back at Done.
                if (!ahead_ && in_flight_steers_.empty() && !has_pending_steers_) {
                    (void)seal_text_block(active_turn, events_out);
                    clear_antigravity_turn_children(&events_out);
                    turn_active_ = false;
                    active_mcp_calls_.clear();
                    const std::string end = std::exchange(agy_end_, {});
                    const bool stopping = claude_stopping_turn_ == active_turn;
                    if (!stopping && !end.empty() && end != "end_turn" && end != "cancelled") {
                        events_out.push_back(ended_early(active_turn, end));
                        return Status::ok();
                    }
                    proto::Done dn;
                    dn.turn = active_turn;
                    dn.outcome = !stopping && end == "cancelled" ? proto::Outcome::Stopped : proto::Outcome::Ok;
                    events_out.push_back(std::move(dn));
                }
                return Status::ok();
            }

            if (is_silent_turn_error_obj(*error_obj) &&
                (tools_used_ || (turn_is_wake_or_peer_ && !had_person_steer_))) {
                // What a step kept back is told first: words, or the notice that explains it (v1 update.release()).
                if (end_agy_step(active_turn, now_ms, events_out)) return Status::ok();
                ahead_ = false;
                agy_end_ = "end_turn";
                proto::Usage u;
                const bool got_u = extract_error_usage(*error_obj, u);
                if (!in_flight_steers_.empty()) {
                    prompt_generating_ = true;
                    if (got_u) events_out.push_back(std::move(u));
                } else if (has_pending_steers_) {
                    prompt_generating_ = false;
                    if (got_u) events_out.push_back(std::move(u));
                } else {
                    (void)seal_text_block(active_turn, events_out);
                    clear_antigravity_turn_children(&events_out);
                    prompt_generating_ = false;
                    turn_active_ = false;
                    active_mcp_calls_.clear();
                    proto::Done dn;
                    dn.turn = active_turn;
                    dn.outcome = proto::Outcome::Ok;
                    if (got_u) dn.usage = u;
                    events_out.push_back(std::move(dn));
                }
                return Status::ok();
            }
        }

        if (harness_ == Harness::Antigravity && active_turn != 0) {
            if (auto wants = agy_verification_error(*error_obj, active_turn)) {
                (void)take_agy_said(std::move(*wants), active_turn, events_out);
                return Status::ok();
            }
        }
        // By v1's rules for each harness (provider_refusal.h). One of Codex's or Muse's with no field of its own for a limit
        // is still read by its words.
        const JsonValue* limits = error_obj->get("data");
        if (limits == nullptr || !limits->is_object()) limits = error_obj;
        const bool typed = limits->get("codexErrorInfo") != nullptr || limits->get("quota") != nullptr;
        proto::Error err = provider_refusal(harness_, *error_obj, 0, now_ms);
        if (err.code == proto::ErrorCode::Harness && !typed && harness_ != Harness::Grok && harness_ != Harness::Antigravity) {
            if (cause.find("quota") != std::string::npos || cause.find("credits") != std::string::npos) err.code = proto::ErrorCode::UsageLimit;
            else if (cause.find("rate limit") != std::string::npos) err.code = proto::ErrorCode::RateLimit;
        }
        // Row 2.10, as v1's rpc driver matches every answer to its call (drivers/rpc/nexus_rpc/backends.py:2706): an
        // error that answers a call other than the turn's own prompt is that call's, not the turn's; it names no turn.
        // An error with an id no call used is a stray, and fails the turn as v1 does (driver.py:539-540).
        const auto answered = doc.get_u64("id");
        const auto steer_call = answered ? steer_calls_.find(*answered) : steer_calls_.end();
        const bool other_call = p0_req_id_ != 0 && steer_call != steer_calls_.end() && *answered != p0_req_id_;
        if (other_call) {
            give_back_refused(steer_call->second);
            steer_calls_.erase(steer_call);
        }
        if (active_turn > 0 && !other_call) err.turn = active_turn;
        if (harness_ == Harness::Mock && error_obj->get_i64("code") == -32029) err.code = proto::ErrorCode::UsageLimit;
        if (const JsonValue* data = error_obj->get("data"); data && !err.resets_at) {
            err.resets_at = data->get_u64("resetsAt");
        }
        if (harness_ == Harness::Antigravity && active_turn != 0 && doc.get_u64("id") == p0_req_id_) {
            // The prompt's own answer ends the prompt: what a step kept back goes first (its words, or the notice
            // that explains them), then the answer's own refusal. What the harness was given and has not begun goes
            // back to the queue, and the process ends with what it ran (take_agy_said, as v1 ends its host after a
            // failed turn and steered_end gives its steers back). The answer's own refusal counts before a vaguer
            // word of the executor's.
            auto said = agy_reply_.release(active_turn, now_ms);
            if (!said.error) {
                said.error = std::move(err);
            } else if (said.error->code == proto::ErrorCode::Harness && err.code != proto::ErrorCode::Harness) {
                said.error = std::move(err);
            }
            (void)take_agy_said(std::move(said), active_turn, events_out);
            return Status::ok();
        }
        if (harness_ == Harness::Grok && err.turn && answered == p0_req_id_) {
            // A limit its completion told already is the reason, whatever this answer says (v1 raises it there).
            if (grok_completion_refusal_) err = *std::exchange(grok_completion_refusal_, std::nullopt);
            if (hold_grok_refusal(err, error_obj, now_ms)) return Status::ok();
        }
        events_out.push_back(std::move(err));
        return Status::ok();
    }

    if (result && result->is_object()) {
        if (const auto id = doc.get_u64("id")) {
            if (auto it = login_requests_.find(*id); it != login_requests_.end()) {
                login_requests_.erase(it);
                // Antigravity names its plan's tier in the session's answer (v1 backends.py:2241-2248).
                if (harness_ == Harness::Antigravity) {
                    if (auto login = antigravity_tier_refusal(
                            *result, active_turn > 0 ? std::optional<std::uint64_t>(active_turn) : std::nullopt)) {
                        events_out.push_back(std::move(*login));
                    }
                }
            }
        }
        if (harness_ == Harness::Codex && active_turn && p0_req_id_ && doc.get_u64("id") == p0_req_id_) {
            if (const auto* turn = result->get("turn")) codex_reply_turn_id_ = turn->get_str("id").value_or("");
        }
        if (harness_ == Harness::Muse && active_turn && p0_req_id_ &&
            doc.get_u64("id") == p0_req_id_) {
            if (const auto id = result->get_str("turnId"); id && *id != muse_closed_turn_id_) {
                muse_turn_id_ = *id;
                muse_reply_turn_id_ = *id;
                // Replies of this turn that came before its answer (v1's Rpc.call queues what it reads meanwhile).
                for (const auto& [turn_id, text] : std::exchange(muse_early_replies_, {})) {
                    if (turn_id != muse_reply_turn_id_) continue;
                    events_out.push_back(proto::Text{active_turn, text});
                    in_text_block_ = true;
                    (void)seal_text_block(active_turn, events_out);
                }
            }
        }
        if (auto sid = result->get_str("sessionId");
            !open_answered && !open_recorded_ && !codex_thread_bound_ && sid && !sid->empty()) {
            vendor_sid_ = *sid;
            events_out.push_back(proto::Session{*sid});
        } else if (const JsonValue* thr = result->get("thread")) {
            if (auto tid = thr->get_str("id"); !codex_thread_bound_ && tid && !tid->empty()) {
                vendor_sid_ = *tid;
                goal_.thread_id = *tid;
                events_out.push_back(proto::Session{*tid});
            }
            // The thread just bound, or the one already bound. A different thread is not this session.
            if (auto tid = thr->get_str("id"); tid && !tid->empty() && *tid == vendor_sid_)
                take_codex_thread_name(*thr, events_out);
        } else if (harness_ == Harness::Muse) {
            if (const JsonValue* ses = result->get("session"); ses && ses->is_object()) {
                auto msid = ses->get_str("sessionId");
                if (!msid || msid->empty()) msid = ses->get_str("id");
                if (!open_answered && !open_recorded_ && msid && !msid->empty()) {
                    vendor_sid_ = *msid;
                    events_out.push_back(proto::Session{*msid});
                }
                if (auto smid = ses->get_str("modelId"); smid && !smid->empty()) {
                    session_model_ = *smid;
                    if (session_effort_.empty()) session_effort_ = muse_default_effort(*smid);
                }
            }
        }
        if (harness_ == Harness::Antigravity || harness_ == Harness::Grok) {
            if (const JsonValue* cfgs = result->get("configOptions"); cfgs && cfgs->as_array()) {
                apply_acp_config_options(*cfgs);
            } else if (result->get("models")) {
                HarnessCatalog cat;
                if (parse_acp_catalog(harness_, *result, now_ms, cat).is_ok()) {
                    apply_catalog_for_agents(cat);
                }
            }
        } else if (harness_ == Harness::Muse && result->get("models")) {
            HarnessCatalog cat;
            if (parse_muse_catalog(*result, now_ms, cat).is_ok()) {
                apply_catalog_for_agents(cat);
            }
        }
        const JsonValue* meta_agy = nullptr;
        if (const JsonValue* meta = result->get("_meta")) meta_agy = meta->get("antigravity");
        if (meta_agy) {
            if (const JsonValue* tier = meta_agy->get("tier"); tier && tier->is_object()) {
                std::string plan = tier->get_str("name").value_or(tier->get_str("id").value_or(""));
                if (!plan.empty()) events_out.push_back(proto::Credential{proto::Billing::Subscription, plan});
            }
            std::vector<proto::Quota> qrows;
            if (parse_antigravity_quota(*result, 0, qrows).is_ok()) {
                for (auto& qr : qrows) events_out.push_back(std::move(qr));
            }
        } else if (result->get("buckets") || result->get("quotaBuckets")) {
            std::vector<proto::Quota> qrows;
            if (parse_antigravity_quota(*result, 0, qrows).is_ok()) {
                for (auto& qr : qrows) events_out.push_back(std::move(qr));
            }
        }

        proto::Usage parsed_usage;
        bool has_usage = false;
        const JsonValue* meta_grok = (harness_ == Harness::Grok) ? result->get("_meta") : nullptr;
        if (meta_grok && !meta_grok->is_object()) meta_grok = nullptr;
        if (meta_grok) {
            // v1 backends.py (Grok's prompt result): the turn's summary is _meta.usage, which replaces its live
            // counts, and _meta.totalTokens is the context.
            if (const JsonValue* mu = meta_grok->get("usage"); mu && mu->is_object()) {
                has_usage = parse_acp_usage_fields(*mu, parsed_usage);
            }
            if (auto total = meta_grok->get_u64("totalTokens"); total && *total > 0) {
                parsed_usage.context_used = total;
                has_usage = true;
            }
        } else if (const JsonValue* u = result->get("usage"); harness_ != Harness::Grok && u && u->is_object()) {
            // Grok with no _meta keeps its live counts (v1 finalize_live_tokens): its result.usage is not read.
            has_usage = parse_acp_usage_fields(*u, parsed_usage);
        } else if (meta_agy) {
            if (const JsonValue* mu = meta_agy->get("usage"); mu && mu->is_object()) {
                has_usage = parse_acp_usage_fields(*mu, parsed_usage);
            }
        }
        uncache_input(parsed_usage);
        if (auto cu = result->get_u64("contextUsed").value_or(0); cu > 0 && !parsed_usage.context_used) {
            parsed_usage.context_used = cu;
            has_usage = true;
        }
        if (auto cw = result->get_u64("contextWindow").value_or(0); cw > 0 && !parsed_usage.context_window) {
            parsed_usage.context_window = cw;
            has_usage = true;
        }
        std::optional<double> result_cost = result->get_double("costUsd");
        if (!result_cost) {
            if (const JsonValue* c = result->get("cost"); c && c->is_object() &&
                c->get_str("currency").value_or("USD") == "USD") {
                result_cost = c->get_double("amount");
            }
        }

        if (auto stop_reason = result->get_str("stopReason")) {
            // Row 2.10: a Grok turn ends on its own session/prompt answer, never on another call's (v1 backends.py:2706).
            // An answer to a steer's call is that steer's; one with an id no call used fails the turn (v1 driver.py
            // :472-503, :539-540).
            if (harness_ == Harness::Grok && p0_req_id_ != 0) {
                const auto answered = doc.get_u64("id");
                if (answered && *answered != p0_req_id_) {
                    if (has_usage) events_out.push_back(std::move(parsed_usage));
                    if (steer_calls_.erase(*answered) == 0 && active_turn > 0) {
                        proto::Error stray;
                        stray.cause = "The harness returned an unexpected response ID.";
                        stray.turn = active_turn;
                        stray.code = proto::ErrorCode::Harness;
                        events_out.push_back(std::move(stray));
                    }
                    return Status::ok();
                }
            }
            if (harness_ == Harness::Grok && active_turn != 0) {
                // A prompt refused in its completion, whatever its stopReason (v1 grok_completion_limit).
                auto refused = std::exchange(grok_completion_refusal_, std::nullopt);
                if (const JsonValue* meta = result->get("_meta"); !refused && meta) {
                    refused = grok_completion_refusal(*meta, active_turn);
                }
                if (refused) {
                    refused->turn = active_turn;
                    (void)seal_text_block(active_turn, events_out);
                    if (has_usage) {
                        proto::MeterUpdate used;
                        used.usage = parsed_usage;
                        events_out.push_back(std::move(used));
                    }
                    if (!hold_grok_refusal(*refused, nullptr, now_ms)) events_out.push_back(std::move(*refused));
                    return Status::ok();
                }
            }
            if (harness_ == Harness::Grok) grok_used_up_.reset();  // answered: the credits are back
            if (harness_ == Harness::Antigravity && end_agy_step(active_turn, now_ms, events_out)) return Status::ok();
            if (harness_ == Harness::Antigravity) {
                const auto steer_id = agy_steer;
                const auto num_id = doc.get_u64("id");
                // Numeric prompt IDs increase across turns. A repeated end cannot retire a
                // later prompt or its unanswered steers, even during the handoff.
                if (num_id && agy_last_prompt_end_ != 0 && *num_id <= agy_last_prompt_end_) return Status::ok();
                if (steer_id.has_value()) {
                    // v1 driver.py:472-493: a steer's answer is never counted; only the prompt's result is.
                    has_usage = false;
                    parsed_usage = proto::Usage{};
                    result_cost.reset();
                    steer_texts_.erase(*steer_id);
                    in_flight_steers_.erase(*steer_id);
                    delivered_steers_.push_back(*steer_id);
                    if (!in_flight_steers_.empty()) {
                        prompt_generating_ = true;
                        saw_prompt_reply_ = false;
                        parent_tools_.clear();
                    } else {
                        prompt_generating_ = false;
                        saw_prompt_reply_ = false;
                    }
                    if (ahead_ || !in_flight_steers_.empty() || has_pending_steers_) {
                        (void)seal_text_block(active_turn, events_out);
                        if (has_usage) events_out.push_back(std::move(parsed_usage));
                        return Status::ok();
                    }
                    clear_antigravity_turn_children(&events_out);
                } else if (p0_req_id_ != 0 && num_id.has_value() && *num_id == p0_req_id_) {
                    agy_last_prompt_end_ = *num_id;
                    ahead_ = false;
                    // v1 waits for the messages it was given meanwhile, and then ends the turn as this says, whatever
                    // their own answers say (backends.py:2718, 2738: steered_end before the prompt's own stopReason).
                    agy_end_ = *stop_reason;
                    if (!in_flight_steers_.empty()) {
                        (void)seal_text_block(active_turn, events_out);
                        prompt_generating_ = true;
                        saw_prompt_reply_ = false;
                        parent_tools_.clear();
                        if (has_usage) events_out.push_back(std::move(parsed_usage));
                        return Status::ok();
                    }
                    prompt_generating_ = false;
                    saw_prompt_reply_ = false;
                    if (has_pending_steers_) {
                        (void)seal_text_block(active_turn, events_out);
                        if (has_usage) events_out.push_back(std::move(parsed_usage));
                        return Status::ok();
                    }
                    clear_antigravity_turn_children(&events_out);
                } else {
                    // Explicit non-p0 synthetic Done (e.g. walk / legacy test id): close turn cleanly.
                    ahead_ = false;
                    in_flight_steers_.clear();
                    has_pending_steers_ = false;
                    prompt_generating_ = false;
                    saw_prompt_reply_ = false;
                }
            }
            (void)seal_text_block(active_turn, events_out);
            turn_active_ = false;
            active_mcp_calls_.clear();
            if (const std::string end = std::exchange(agy_end_, {}); !end.empty() && claude_stopping_turn_ != active_turn) stop_reason = end;
            if (*stop_reason != "end_turn" && *stop_reason != "cancelled") {
                // Cut by a token or request limit, or refused: what was said stands, and the turn is no success (v1
                // backends.py:2738-2739).
                if (has_usage || result_cost) {
                    proto::MeterUpdate mu;
                    if (has_usage) mu.usage = parsed_usage;
                    mu.context_used = parsed_usage.context_used;
                    mu.context_window = parsed_usage.context_window;
                    mu.cost_usd = result_cost;
                    events_out.push_back(std::move(mu));
                }
                events_out.push_back(ended_early(active_turn, *stop_reason));
                return Status::ok();
            }
            proto::Done dn;
            dn.turn = active_turn;
            dn.outcome = (*stop_reason == "cancelled") ? proto::Outcome::Stopped : proto::Outcome::Ok;
            dn.session_cost_usd = result_cost;
            if (has_usage) dn.usage = parsed_usage;
            events_out.push_back(std::move(dn));
        } else if (has_usage) {
            events_out.push_back(std::move(parsed_usage));
        }
        return Status::ok();
    }

    if (take_codex_tools_failure(doc, active_turn, events_out)) return Status::ok();
    if (params && take_own_turn_line(method, *params, line, active_turn, events_out)) return Status::ok();
    if (harness_ == Harness::Codex && params && !vendor_sid_.empty() && params->get_str("threadId") == vendor_sid_ &&
        (method == "item/started" || method == "item/completed")) {
        // Codex compacting its own context (v1 drivers/rpc/nexus_rpc/backends.py codex_compaction): a completed one
        // with no start seen is still one compaction.
        if (const auto* item = params->get("item"); item && item->get_str("type") == "contextCompaction") {
            const bool start = method == "item/started";
            if (!start || !compacting_) events_out.push_back(proto::Compaction{start, !start});
            compacting_ = start;
            return Status::ok();
        }
    }
    if (params && take_codex_agent_line(method, *params, active_turn, events_out)) return Status::ok();

    if (harness_ == Harness::Codex && params &&
        (method == "turn/started" || method == "turn/completed" ||
         method == "item/agentMessage/delta" || method == "item/started" || method == "item/completed" ||
         method == "error")) {
        if (!active_turn) return Status::ok();
        const auto thread = params->get_str("threadId").value_or("");
        if (!thread.empty() && !vendor_sid_.empty() && thread != vendor_sid_) return Status::ok();
        const auto* turn = params->get("turn");
        const auto id = turn ? turn->get_str("id").value_or("") : params->get_str("turnId").value_or("");
        if (!id.empty()) {
            if (id == codex_last_closed_id_ || (!codex_turn_id_.empty() && id != codex_turn_id_))
                return Status::ok();
            if (method == "turn/started") codex_turn_id_ = id;
        }
        if (method == "item/started" || method == "item/completed") {
            const auto* item = params->get("item");
            const auto kind = item ? item->get_str("type").value_or("") : "";
            if (!vendor_sid_.empty() && thread == vendor_sid_ && !codex_reply_turn_id_.empty() && id == codex_reply_turn_id_ &&
                (kind == "commandExecution" || kind == "fileChange" || kind == "mcpToolCall" ||
                 kind == "dynamicToolCall" || kind == "webSearch")) {
                events_out.push_back(proto::Tool{active_turn, {}, {}, true});
            }
        }
        if (method == "error" && params->get_bool("willRetry") == false) {
            const auto* notice = params->get("error");
            if (notice && notice->is_object()) codex_error_notice_ = codex_turn_failure(notice, active_turn);
        }
    }

    if (harness_ == Harness::Muse && params) {
        const auto session = params->get_str("sessionId");
        const auto id = params->get_str("turnId");
        const bool same_session = !session || vendor_sid_.empty() || *session == vendor_sid_;
        const bool current_id = id && !id->empty() && *id != muse_closed_turn_id_ &&
                                (muse_turn_id_.empty() || *id == muse_turn_id_);
        if (method == "turn/started" || method == "turn/retryScheduled" || method == "turn/completed") {
            if (!active_turn || !same_session || (id && !current_id)) return Status::ok();
            if (id && (method == "turn/started" || method == "turn/retryScheduled"))
                muse_turn_id_ = *id;
            if (method == "turn/retryScheduled") {
                if (current_id) muse_retry_status_ = params->get_u64("httpStatus");
                return Status::ok();
            }
        }
        // Progress on the same turn ends the retry sequence. A later failure may have a different cause.
        if (active_turn && same_session && !muse_turn_id_.empty()) {
            if (method == "session/tokenUsage" && id == muse_turn_id_) {
                muse_retry_status_.reset();
                emit_muse_usage(*params, events_out);
            } else if (method == "item/started" || method == "item/completed") {
                const auto* item = params->get("item");
                if (item && item->get_str("turnId") == muse_turn_id_) {
                    muse_retry_status_.reset();
                    if (const auto item_id = item->get_str("itemId")) {
                        if (method == "item/started") muse_open_items_.insert(*item_id);
                        else muse_open_items_.erase(*item_id);
                    }
                }
            } else if (method == "item/delta" &&
                       (id == muse_turn_id_ || (!id && muse_open_items_.count(
                           params->get_str("itemId").value_or(""))))) {
                muse_retry_status_.reset();
            }
        }
    }

    if (method == "session/update" && params) {
        // A Grok sub-agent's session speaks on the same pipe: its words are never the AI's (v1 acp_update, 2587-2593).
        if ((harness_ == Harness::Antigravity || harness_ == Harness::Grok) && !vendor_sid_.empty()) {
            if (const auto msg_sid = params->get_str("sessionId");
                msg_sid && !msg_sid->empty() && *msg_sid != vendor_sid_) {
                return Status::ok();
            }
        }
        const JsonValue* upd = params->get("update");
        if (!upd || !upd->is_object()) return Status::ok();
        const auto kind = upd->get_str("sessionUpdate").value_or("");

        // R251: Antigravity subagent tracking (invoke_subagent Role + manage_subagents kill & kill_all).
        bool handled_agy_subagent = false;
        if (harness_ == Harness::Antigravity && (kind == "tool_call" || kind == "tool_call_update")) {
            if (const auto tid_opt = upd->get_str("toolCallId"); tid_opt && !tid_opt->empty()) {
                const std::string& tid = *tid_opt;
                const auto colon = tid.find(':');
                if (colon != std::string::npos && colon > 0) {
                    const std::string sub_conv = tid.substr(0, colon);
                    if (!sub_conv.empty() && conv_to_invoke_.find(sub_conv) == conv_to_invoke_.end() &&
                        killed_conv_ids_.find(sub_conv) == killed_conv_ids_.end()) {
                        for (const auto& cand : child_order_) {
                            if (agy_spawned_ids_.count(cand) > 0 && invoke_to_conv_.find(cand) == invoke_to_conv_.end()) {
                                conv_to_invoke_[sub_conv] = cand;
                                invoke_to_conv_[cand] = sub_conv;
                                break;
                            }
                        }
                    }
                    if (!sub_conv.empty() && agy_spawned_ids_.count(sub_conv) > 0 &&
                        refresh_agy_transcript_run(sub_conv)) {
                        events_out.push_back(make_child_agents_msg());
                    }
                } else {
                    const auto name = upd->get_str("name").value_or("");
                    const JsonValue* raw = upd->get("rawInput");
                    const JsonValue* args = upd->get("args");
                    if (name == "invoke_subagent") {
                        handled_agy_subagent = true;
                        auto pick_str = [&](const char* k1, const char* k2) -> std::string {
                            if (raw && raw->is_object()) {
                                if (auto s = raw->get_str(k1); s && !s->empty()) return *s;
                                if (auto s = raw->get_str(k2); s && !s->empty()) return *s;
                            }
                            if (args && args->is_object()) {
                                if (auto s = args->get_str(k1); s && !s->empty()) return *s;
                                if (auto s = args->get_str(k2); s && !s->empty()) return *s;
                            }
                            return {};
                        };
                        const std::string role = pick_str("Role", "role");
                        const std::string req_model = pick_str("Model", "model");
                        const std::string type_name = pick_str("TypeName", "typeName");
                        AgyInvokeMeta& meta = agy_invoked_[tid];
                        if (!role.empty()) meta.role = role;
                        if (!req_model.empty()) meta.model = req_model;
                        if (!type_name.empty()) meta.type_name = type_name;
                    } else if (name == "manage_subagents") {
                        handled_agy_subagent = true;
                        AgyManageOp& op = agy_managing_[tid];
                        extract_manage_subagents_fields(raw, op.action, op.conversation_ids);
                        extract_manage_subagents_fields(args, op.action, op.conversation_ids);
                    } else if (name == "send_message") {
                        handled_agy_subagent = true;
                        const JsonValue* inp = (raw && raw->is_object()) ? raw : ((args && args->is_object()) ? args : nullptr);
                        if (inp) {
                            auto rec = inp->get_str("Recipient");
                            if (!rec) rec = inp->get_str("recipient");
                            if (rec) {
                                const std::string trimmed = trim_ascii_copy(*rec);
                                if (!trimmed.empty()) agy_messaged_[tid] = trimmed;
                            }
                        }
                    }

                    const auto st = upd->get_str("status").value_or("");
                    if (auto inv_it = agy_invoked_.find(tid); inv_it != agy_invoked_.end()) {
                        handled_agy_subagent = true;
                        if (st == "completed") {
                            AgyInvokeMeta imeta = std::move(inv_it->second);
                            agy_invoked_.erase(inv_it);
                            const std::string parsed_cid = extract_conv_id_from_update(*upd);
                            const std::string cid = !parsed_cid.empty() ? parsed_cid : tid;
                            if (imeta.role.empty()) {
                                if (auto rit = agy_roles_.find(cid); rit != agy_roles_.end()) imeta.role = rit->second;
                            }
                            agy_roles_[cid] = imeta.role;
                            agy_spawned_ids_.insert(cid);
                            if (!imeta.model.empty() || !imeta.type_name.empty() ||
                                agy_models_.find(cid) == agy_models_.end()) {
                                agy_models_[cid] = resolve_agy_spawn(imeta.model, imeta.type_name);
                                agy_verified_.erase(cid);
                            }
                            (void)refresh_agy_transcript_run(cid);
                            const auto& run_pair = agy_models_[cid];
                            record_child_start(cid, imeta.role, run_pair.first, run_pair.second);
                            if (!parsed_cid.empty()) {
                                conv_to_invoke_[parsed_cid] = cid;
                                invoke_to_conv_[cid] = parsed_cid;
                            }
                            events_out.push_back(make_child_agents_msg());
                        } else if (st == "failed" || st == "cancelled" || st == "canceled" || st == "rejected") {
                            agy_invoked_.erase(inv_it);
                        }
                    } else if (auto mg_it = agy_managing_.find(tid); mg_it != agy_managing_.end()) {
                        handled_agy_subagent = true;
                        extract_manage_subagents_fields(raw, mg_it->second.action, mg_it->second.conversation_ids);
                        extract_manage_subagents_fields(args, mg_it->second.action, mg_it->second.conversation_ids);
                        if (st == "completed" || st == "failed" || st == "cancelled" || st == "canceled" || st == "rejected") {
                            const AgyManageOp op = std::move(mg_it->second);
                            agy_managing_.erase(mg_it);
                            if (st == "completed") {
                                if (op.action == "kill_all") {
                                    bool changed = false;
                                    for (const auto& sid : agy_spawned_ids_) {
                                        if (record_child_end(sid)) changed = true;
                                    }
                                    agy_roles_.clear();
                                    agy_models_.clear();
                                    agy_verified_.clear();
                                    agy_spawned_ids_.clear();
                                    conv_to_invoke_.clear();
                                    invoke_to_conv_.clear();
                                    killed_conv_ids_.clear();
                                    if (changed) events_out.push_back(make_child_agents_msg());
                                } else if (op.action == "kill" && !ignore_manage_subagents_kill_) {
                                    bool changed = false;
                                    for (const auto& cid : op.conversation_ids) {
                                        if (cid.empty() || killed_conv_ids_.count(cid) > 0) continue;
                                        killed_conv_ids_.insert(cid);
                                        agy_roles_.erase(cid);
                                        agy_models_.erase(cid);
                                        agy_verified_.erase(cid);
                                        if (agy_spawned_ids_.erase(cid) > 0) {
                                            conv_to_invoke_.erase(cid);
                                            invoke_to_conv_.erase(cid);
                                            if (record_child_end(cid)) changed = true;
                                        } else if (auto mit = conv_to_invoke_.find(cid); mit != conv_to_invoke_.end()) {
                                            const std::string inv_id = mit->second;
                                            conv_to_invoke_.erase(mit);
                                            invoke_to_conv_.erase(inv_id);
                                            agy_spawned_ids_.erase(inv_id);
                                            agy_roles_.erase(inv_id);
                                            agy_models_.erase(inv_id);
                                            agy_verified_.erase(inv_id);
                                            if (record_child_end(inv_id)) changed = true;
                                        } else {
                                            std::string target_inv;
                                            for (const auto& cand : child_order_) {
                                                if (agy_spawned_ids_.count(cand) > 0 &&
                                                    invoke_to_conv_.find(cand) == invoke_to_conv_.end()) {
                                                    target_inv = cand;
                                                    break;
                                                }
                                            }
                                            if (!target_inv.empty()) {
                                                agy_spawned_ids_.erase(target_inv);
                                                agy_roles_.erase(target_inv);
                                                agy_models_.erase(target_inv);
                                                agy_verified_.erase(target_inv);
                                                if (record_child_end(target_inv)) changed = true;
                                            }
                                        }
                                    }
                                    if (changed) events_out.push_back(make_child_agents_msg());
                                } else if (op.action == "list") {
                                    std::vector<JsonValue> rows;
                                    if (parse_managed_subagent_list(*upd, rows)) {
                                        for (const auto& sid : agy_spawned_ids_) {
                                            (void)record_child_end(sid);
                                        }
                                        agy_spawned_ids_.clear();
                                        conv_to_invoke_.clear();
                                        invoke_to_conv_.clear();
                                        std::set<std::string> live_ids;
                                        for (const auto& row : rows) {
                                            auto cid_opt = row.get_str("conversationId");
                                            if (!cid_opt) cid_opt = row.get_str("id");
                                            if (!cid_opt) continue;
                                            const std::string cid = trim_ascii_copy(*cid_opt);
                                            if (cid.empty()) continue;
                                            live_ids.insert(cid);
                                            killed_conv_ids_.erase(cid);
                                            auto role_opt = row.get_str("role");
                                            if (!role_opt) role_opt = row.get_str("Role");
                                            if (role_opt && !role_opt->empty()) {
                                                agy_roles_[cid] = *role_opt;
                                            } else if (agy_roles_.find(cid) == agy_roles_.end()) {
                                                agy_roles_[cid] = "";
                                            }
                                            std::string rep_model;
                                            if (auto rm = row.get_str("model"); rm && !rm->empty()) rep_model = *rm;
                                            else if (auto rmi = row.get_str("modelId"); rmi && !rmi->empty()) rep_model = *rmi;
                                            std::string rep_effort;
                                            if (auto re = row.get_str("effort"); re && !re->empty()) rep_effort = *re;
                                            else if (auto ret = row.get_str("thinkingLevel"); ret && !ret->empty()) rep_effort = *ret;
                                            else if (auto rer = row.get_str("reasoningEffort"); rer && !rer->empty()) rep_effort = *rer;
                                            if (!trim_ascii_copy(rep_model).empty() || !trim_ascii_copy(rep_effort).empty()) {
                                                auto [base, suffix_eff] = split_antigravity_model_id(rep_model, offered_models_);
                                                auto prev_it = agy_models_.find(cid);
                                                const std::string prev_m = (prev_it != agy_models_.end())
                                                                               ? prev_it->second.first
                                                                               : effective_parent_model();
                                                const std::string prev_e = (prev_it != agy_models_.end())
                                                                               ? prev_it->second.second
                                                                               : effective_parent_effort();
                                                const std::string new_m = !base.empty() ? base : prev_m;
                                                const std::string trimmed_e = trim_ascii_copy(rep_effort);
                                                const std::string new_e =
                                                    !trimmed_e.empty()
                                                        ? trimmed_e
                                                        : (!suffix_eff.empty()
                                                               ? suffix_eff
                                                               : (new_m == prev_m ? prev_e : default_effort_for_model(new_m)));
                                                agy_models_[cid] = {new_m, new_e};
                                                agy_verified_.insert(cid);
                                            } else if (agy_models_.find(cid) == agy_models_.end()) {
                                                if (!refresh_agy_transcript_run(cid)) {
                                                    agy_models_[cid] = {effective_parent_model(), effective_parent_effort()};
                                                }
                                            }
                                            auto state_opt = row.get_str("state");
                                            if (!state_opt) state_opt = row.get_str("status");
                                            if (state_opt && is_inactive_subagent_state(*state_opt)) {
                                                continue;
                                            }
                                            (void)refresh_agy_transcript_run(cid);
                                            agy_spawned_ids_.insert(cid);
                                            conv_to_invoke_[cid] = cid;
                                            invoke_to_conv_[cid] = cid;
                                            const auto& run_pair = agy_models_[cid];
                                            record_child_start(cid, agy_roles_[cid], run_pair.first, run_pair.second);
                                        }
                                        for (auto it = agy_roles_.begin(); it != agy_roles_.end();) {
                                            if (live_ids.count(it->first) == 0) it = agy_roles_.erase(it);
                                            else ++it;
                                        }
                                        for (auto it = agy_models_.begin(); it != agy_models_.end();) {
                                            if (live_ids.count(it->first) == 0) it = agy_models_.erase(it);
                                            else ++it;
                                        }
                                        for (auto it = agy_verified_.begin(); it != agy_verified_.end();) {
                                            if (live_ids.count(*it) == 0) it = agy_verified_.erase(it);
                                            else ++it;
                                        }
                                        events_out.push_back(make_child_agents_msg());
                                    }
                                }
                            }
                        }
                    } else if (auto ms_it = agy_messaged_.find(tid); ms_it != agy_messaged_.end()) {
                        handled_agy_subagent = true;
                        if (st == "completed" || st == "failed" || st == "cancelled" || st == "canceled" || st == "rejected") {
                            const std::string recipient = std::move(ms_it->second);
                            agy_messaged_.erase(ms_it);
                            if (st == "completed" && !recipient.empty()) {
                                killed_conv_ids_.erase(recipient);
                                const std::string role = agy_roles_[recipient];
                                if (agy_models_.find(recipient) == agy_models_.end()) {
                                    if (!refresh_agy_transcript_run(recipient)) {
                                        agy_models_[recipient] = {effective_parent_model(), effective_parent_effort()};
                                    }
                                }
                                agy_spawned_ids_.insert(recipient);
                                conv_to_invoke_[recipient] = recipient;
                                invoke_to_conv_[recipient] = recipient;
                                const auto& run_pair = agy_models_[recipient];
                                record_child_start(recipient, role, run_pair.first, run_pair.second);
                                events_out.push_back(make_child_agents_msg());
                            }
                        }
                    }
                }
            }
        }

        if (active_turn != 0 && harness_ == Harness::Antigravity && !handoff_pending()) {
            if (kind == "tool_call" || kind == "tool_call_update") {
                tools_used_ = true;
                const auto tid = upd->get_str("toolCallId").value_or("");
                const auto st = upd->get_str("status").value_or("");
                if (!tid.empty() && tid.find(':') == std::string::npos) {
                    prompt_generating_ = true;
                    saw_prompt_reply_ = false;
                    if (st == "completed" || st == "failed" || st == "cancelled" || st == "canceled" || st == "rejected") {
                        parent_tools_.erase(tid);
                    } else {
                        parent_tools_.insert(tid);
                    }
                }
            } else if (kind == "agent_thought_chunk" || kind == "plan") {
                prompt_generating_ = true;
                saw_prompt_reply_ = false;
            } else if (kind == "usage_update") {
                prompt_generating_ = true;
                if (saw_prompt_reply_ && parent_tools_.empty()) {
                    last_reply_ms_ = now_ms;
                }
            }
        }

        if (harness_ == Harness::Antigravity && !brain_dir_.empty() &&
            (kind == "usage_update" || kind == "agent_thought_chunk" || kind == "agent_message_chunk")) {
            bool any_refreshed = false;
            for (const auto& scid : agy_spawned_ids_) {
                if (refresh_agy_transcript_run(scid)) any_refreshed = true;
            }
            if (any_refreshed) events_out.push_back(make_child_agents_msg());
        }
        if (kind == "agent_message_chunk") {
            if (active_turn == 0) return Status::ok();
            if (const JsonValue* c = upd->get("content")) {
                if (auto txt = c->get_str("text"); txt && !txt->empty()) {
                    if (harness_ == Harness::Antigravity && !handoff_pending()) {
                        prompt_generating_ = true;
                        parent_tools_.clear();
                        saw_prompt_reply_ = true;
                        last_reply_ms_ = now_ms;
                    }
                    if (harness_ == Harness::Antigravity) {
                        if (take_agy_said(agy_reply_.chunk(*txt, active_turn, now_ms), active_turn, events_out))
                            return Status::ok();
                    } else {
                        in_text_block_ = true;
                        events_out.push_back(proto::Text{active_turn, *txt});
                    }
                }
            }
        } else if (kind == "tool_call") {
            tools_used_ = true;
            const auto tid = upd->get_str("toolCallId").value_or("");
            const bool subagent_tool = (harness_ == Harness::Antigravity && !tid.empty() &&
                                        tid.find(':') != std::string::npos);
            if (!subagent_tool && harness_ == Harness::Antigravity) {
                if (end_agy_step(active_turn, now_ms, events_out)) return Status::ok();
            } else if (!subagent_tool) {
                (void)seal_text_block(active_turn, events_out);
            }
            const auto call_kind = upd->get_str("kind").value_or("");
            const auto title = upd->get_str("title").value_or(call_kind.empty() ? std::string("tool") : call_kind);
            events_out.push_back(proto::Tool{active_turn, title, ""});
            if (!handled_agy_subagent && call_kind == "subagent" && !tid.empty()) {
                record_child_start(tid, title);
                events_out.push_back(make_child_agents_msg());
            } else if (active_turn != 0 && !tid.empty() && tid.find(':') == std::string::npos &&
                       (call_kind == "mcp" || title.rfind("mcp_", 0) == 0 ||
                        title.rfind("nexus_", 0) == 0 || upd->get_bool("mcp").value_or(false))) {
                active_mcp_calls_[tid] = safe_label_trunc(title);
            }
        } else if (kind == "tool_call_update") {
            tools_used_ = true;
            const auto tid = upd->get_str("toolCallId").value_or("");
            const bool subagent_tool = (harness_ == Harness::Antigravity && !tid.empty() &&
                                        tid.find(':') != std::string::npos);
            if (!subagent_tool && harness_ == Harness::Antigravity) {
                if (end_agy_step(active_turn, now_ms, events_out)) return Status::ok();
            } else if (!subagent_tool) {
                (void)seal_text_block(active_turn, events_out);
            }
            const auto st = upd->get_str("status").value_or("");
            if ((st == "completed" || st == "failed" || st == "cancelled" || st == "canceled") && !tid.empty()) {
                active_mcp_calls_.erase(tid);
                if (!handled_agy_subagent && agy_spawned_ids_.count(tid) == 0 && record_child_end(tid)) {
                    // Antigravity never wakes its AI: it keeps the prompt open while its sub-agents run (v1 backends.py:3134,
                    // driver.py:164), so its children ending at rest say only their count.
                    events_out.push_back(make_child_agents_msg(harness_ != Harness::Antigravity && active_children_.empty() &&
                                                               active_turn == 0));
                }
            }
        } else if (kind == "agent_thought_chunk" || kind == "plan" || kind == "user_message_chunk") {
            if (harness_ == Harness::Antigravity) {
                if (end_agy_step(active_turn, now_ms, events_out)) return Status::ok();
            } else {
                (void)seal_text_block(active_turn, events_out);
            }
        } else if (kind == "usage_update") {
            proto::MeterUpdate mu;
            mu.context_used = upd->get_u64("used");
            if (!mu.context_used) mu.context_used = upd->get_u64("usedTokens");
            if (!mu.context_used) mu.context_used = upd->get_u64("contextUsed");
            if (!mu.context_used) mu.context_used = upd->get_u64("context_used");
            mu.context_window = upd->get_u64("size");
            if (!mu.context_window) mu.context_window = upd->get_u64("sizeTokens");
            if (!mu.context_window) mu.context_window = upd->get_u64("contextWindow");
            if (!mu.context_window) mu.context_window = upd->get_u64("context_window");
            if (const JsonValue* cost = upd->get("cost"); cost && cost->is_object() &&
                cost->get_str("currency").value_or("USD") == "USD") {
                mu.cost_usd = cost->get_double("amount");
            } else if (auto cu = upd->get_double("costUsd")) {
                mu.cost_usd = cu;
            }
            proto::Usage u;
            bool got_tok = false;
            if (const JsonValue* uobj = upd->get("usage"); uobj && uobj->is_object()) {
                got_tok = parse_acp_usage_fields(*uobj, u);
            } else {
                got_tok = parse_acp_usage_fields(*upd, u);
            }
            if (got_tok) {
                if (!mu.context_used && u.context_used) mu.context_used = u.context_used;
                if (!mu.context_window && u.context_window) mu.context_window = u.context_window;
                mu.usage = std::move(u);
            }
            std::vector<proto::Quota> qrows;
            if (parse_antigravity_quota(*upd, 0, qrows).is_ok()) {
                mu.quota = std::move(qrows);
            }
            events_out.push_back(std::move(mu));
        }
    } else if (method == "_x.ai/session_notification" && params) {
        const JsonValue* u = params->get("update");
        const std::string su = (u && u->is_object()) ? u->get_str("sessionUpdate").value_or("")
                                                     : params->get_str("sessionUpdate").value_or("");
        const auto said_by = params->get_str("sessionId");
        const bool of_child = said_by && !said_by->empty() && !vendor_sid_.empty() && *said_by != vendor_sid_;
        if (!of_child && (su == "response_completed" || su == "turn_completed" || su == "tool_call_delta_chunk")) {
            (void)seal_text_block(active_turn, events_out);
            if (su == "response_completed") {
                const JsonValue* usage_obj = (u && u->is_object()) ? u->get("usage") : params->get("usage");
                if (usage_obj && usage_obj->is_object()) {
                    proto::Usage gu;
                    if (parse_acp_usage_fields(*usage_obj, gu)) events_out.push_back(std::move(gu));
                }
            }
        }
        // Grok's own goal (v1 backends.py grok_goal): a running or a paused one is held; one that is met or cleared is
        // gone; any other status, budget_limited among them, changes nothing.
        if (harness_ == Harness::Grok && u && u->is_object() && su == "goal_updated" && !vendor_sid_.empty() &&
            params->get_str("sessionId").value_or("") == vendor_sid_) {
            const auto status = u->get_str("status").value_or("");
            const auto objective = u->get_str("objective").value_or("");
            if ((status == "active" || status == "user_paused") && !objective.empty()) {
                events_out.push_back(proto::Goal{"set", objective});
            } else if (status == "cleared" || status == "complete") {
                events_out.push_back(proto::Goal{"cleared", {}});
            }
        }
        // Native Grok reports children under update, including after the parent
        // reply ends. Grok queues its own follow-up, so never submit a second prompt.
        if (harness_ == Harness::Grok && u && u->is_object() &&
            (su == "subagent_spawned" || su == "subagent_finished")) {
            const auto parent = params->get_str("sessionId").value_or("");
            const auto id = u->get_str("subagent_id").value_or("");
            if (parent.empty() || id.empty() || id == vendor_sid_ || id == parent) return Status::ok();
            if (su == "subagent_spawned") {
                if (parent != vendor_sid_ && !active_children_.count(parent)) return Status::ok();
                if (!grok_child_parents_.emplace(id, parent).second) return Status::ok();
                record_child_start(id, u->get_str("description").value_or(""),
                                   u->get_str("model").value_or(""),
                                   grok_worker_effort(u->get_str("subagent_type").value_or("")));
            } else {
                if (parent == vendor_sid_) note_grok_finished(*u, id, active_turn == 0);
                // A parent can finish before its child. Keep only the active child's binding.
                const auto binding = grok_child_parents_.find(id);
                if (binding == grok_child_parents_.end() || binding->second != parent) return Status::ok();
                grok_child_parents_.erase(binding);
                if (!record_child_end(id)) return Status::ok();
            }
            events_out.push_back(make_child_agents_msg());
            if (!active_children_.empty() || !active_turn)
                events_out.push_back(proto::Busy{!active_children_.empty()});
            return Status::ok();
        }
        const auto ev_type = params->get_str("type").value_or("");
        const auto sub_sid = params->get_str("subagentSessionId").value_or("");
        if (ev_type == "subagent_started" && !sub_sid.empty()) {
            record_child_start(sub_sid, params->get_str("description").value_or(""),
                               params->get_str("model").value_or(""), "");
            events_out.push_back(make_child_agents_msg());
            events_out.push_back(proto::Busy{true});
        } else if (ev_type == "subagent_finished" && !sub_sid.empty()) {
            if (record_child_end(sub_sid)) {
                events_out.push_back(make_child_agents_msg());
                if (active_children_.empty() && active_turn == 0) {
                    events_out.push_back(proto::Busy{false});
                    events_out.push_back(proto::Wake{params->get_str("summary").value_or("Background sub-agent finished."),
                                                     stopped_children});
                }
            }
        }
    } else if (method == "item/agentMessage/delta" && params && active_turn != 0) {
        if (auto delta = params->get_str("delta"); delta && !delta->empty()) {
            if (harness_ == Harness::Codex)
                codex_text_[params->get_str("itemId").value_or("")] += *delta;
            in_text_block_ = true;
            events_out.push_back(proto::Text{active_turn, *delta});
        }
    } else if ((method == "item/started" || method == "item/updated" || method == "item/completed") && params &&
               harness_ == Harness::Muse) {
        if (const JsonValue* item = params->get("item"); item && item->is_object()) {
            const auto ikind = item->get_str("kind").value_or("");
            const auto session = params->get_str("sessionId");
            if (ikind == "toolCall" && active_turn != 0 && session &&
                !vendor_sid_.empty() && *session == vendor_sid_ && !muse_reply_turn_id_.empty() &&
                item->get_str("turnId") == muse_reply_turn_id_) {
                events_out.push_back(proto::Tool{active_turn, {}, {}, true});
                if (!predates_prompt && method == "item/completed" && item->get_str("status") == "completed" &&
                    item->get_str("tool") == "subagent_send_message") {
                    retask_muse_child(*item);
                }
            }
            if (method == "item/completed" && ikind == "agentMessage") {
                // v1 backends.py muse_turn 2962-2965: a completed agentMessage of this turn (the id its turn/start
                // answer gave) in this session (2935) is one reply block, Turn.block (driver.py:1569-1571). An
                // older turn's or a replayed one's never is; one seen before the answer is kept until the answer says
                // whose it is. item/delta is not reply text in v1, so it is not here. The turn Muse begins by itself
                // to give a sub-agent's results is named by its own turn/started (take_own_turn_line).
                const auto text = item->get_str("text");
                const bool ours = active_turn != 0 && session && (vendor_sid_.empty() || *session == vendor_sid_) &&
                                  text && !text->empty();
                if (ours && muse_reply_turn_id_.empty()) {
                    if (const auto id = item->get_str("turnId"); id && !id->empty())
                        muse_early_replies_.emplace_back(*id, *text);
                } else if (ours && item->get_str("turnId") == muse_reply_turn_id_) {
                    events_out.push_back(proto::Text{active_turn, *text});
                    in_text_block_ = true;
                    (void)seal_text_block(active_turn, events_out);
                }
            } else if (ikind == "subagent" || ikind == "reminderChild") {
                if (const auto key_opt = item->get_str("itemId"); key_opt && !key_opt->empty()) {
                    const std::string& key = *key_opt;
                    if (session && *session == vendor_sid_) {
                        if (ikind == "subagent") {
                            if (const auto child = item->get_str("subagentId"); child && !child->empty())
                                muse_child_items_[*child] = key;
                        }
                        const auto reassigned = muse_retask_parents_.find(key);
                        const auto parent = reassigned == muse_retask_parents_.end()
                                                ? item->get_str("turnId").value_or("") : reassigned->second;
                        if (stopped_muse_parent_ids_.count(parent) != 0) stopped_result_ids_.insert(key);
                    }
                    bool live = (method != "item/completed") &&
                                (item->get_str("status").value_or("inProgress") == "inProgress");
                    if (live && ikind == "subagent" && item->get("controlStatus") != nullptr) {
                        const auto cs = item->get_str("controlStatus").value_or("");
                        live = (cs == "accepted" || cs == "starting" || cs == "running" || cs == "closing");
                    }
                    if (live) {
                        const bool first = active_children_.find(key) == active_children_.end();
                        std::string prev_lbl;
                        if (auto lit = active_children_.find(key); lit != active_children_.end()) prev_lbl = lit->second;
                        std::pair<std::string, std::string> prev_run{"", ""};
                        if (auto rit = child_runs_.find(key); rit != child_runs_.end()) prev_run = rit->second;
                        const std::string lbl = item->get_str("agentPath").value_or(prev_lbl);
                        const auto run = resolve_muse_run(*item, prev_run);
                        auto lit = active_children_.find(key);
                        auto rit = child_runs_.find(key);
                        const std::pair<std::string, std::string> clean_run{
                            proto::sanitize_child_model(run.first),
                            proto::sanitize_child_model(run.second)};
                        const bool changed = (lit == active_children_.end()) ||
                                             (lit->second != safe_label_trunc(lbl)) ||
                                             (rit == child_runs_.end()) ||
                                             (rit->second != clean_run);
                        record_child_start(key, lbl, run.first, run.second);
                        const std::string status =
                            ikind == "subagent" ? item->get_str("controlStatus").value_or("") : std::string();
                        const bool started = method == "item/started" && ikind == "subagent";
                        const bool shown = muse_spawns_.child_seen(key, item->get_str("agentPath").value_or(""),
                                                                   first, started, status);
                        if (changed || shown) events_out.push_back(make_child_agents_msg());
                    } else {
                        (void)muse_spawns_.child_gone(key);
                        note_muse_result(active_turn, *item);
                        // No wake: Muse begins a turn itself to give the AI the results (take_own_turn_line).
                        if (record_child_end(key)) events_out.push_back(make_child_agents_msg());
                    }
                }
            } else if (muse_spawns_.call_seen(method, *item)) {
                events_out.push_back(make_child_agents_msg());
            } else {
                // A failed sub-agent tool call answered target_missing on the root's own session: Muse no longer
                // knows the child (v1 spawn_slots.disowned; v1 reads only the root session's notifications:
                // backends.py muse_turn/muse_idle skip any other sessionId). A child session's failed call names
                // none of the root's children, so it disowns nothing. The child leaves the shown holders for
                // gone: hidden from the labels and from the count.
                std::string disowned;
                if (session && !vendor_sid_.empty() && *session == vendor_sid_ &&
                    muse_disowned_child(method, *item, &disowned)) {
                    const auto held = muse_child_items_.find(disowned);
                    if (held != muse_child_items_.end() && muse_spawns_.disown(held->second)) {
                        (void)record_child_end(held->second);
                        events_out.push_back(make_child_agents_msg());
                    }
                }
            }
        }
    } else if (method == "item/completed" && params && harness_ == Harness::Codex) {
        if (const JsonValue* item = params->get("item"); item && item->is_object()) {
            emit_codex_item(*item, active_turn, events_out);
        }
    } else if (method == "turn/started") {
        turn_active_ = true;
        codex_images_.reset();
    } else if (method == "turn/completed" && params) {
        const JsonValue* turn_obj = params->get("turn");
        if (harness_ == Harness::Codex) {
            const JsonValue* items = (turn_obj && turn_obj->is_object() && turn_obj->get("items"))
                                         ? turn_obj->get("items")
                                         : params->get("items");
            if (items && items->as_array()) {
                for (const auto& item : *items->as_array()) {
                    if (item.is_object()) emit_codex_item(item, active_turn, events_out);
                }
            }
        }
        (void)seal_text_block(active_turn, events_out);
        turn_active_ = false;
        if (harness_ == Harness::Codex) {
            if (!codex_turn_id_.empty()) codex_last_closed_id_ = codex_turn_id_;
            codex_turn_id_.clear();
            codex_text_.clear();
        }
        codex_images_.reset();
        proto::Done dn;
        dn.turn = active_turn;
        auto st = (turn_obj && turn_obj->is_object() && turn_obj->get_str("status"))
                            ? *turn_obj->get_str("status")
                            : params->get_str("status").value_or("completed");
        if (harness_ == Harness::Muse) {
            st = params->get_str("terminal").value_or(st);
            muse_closed_turn_id_ = params->get_str("turnId").value_or(muse_turn_id_);
            muse_turn_id_.clear();
            muse_reply_turn_id_.clear();
            const auto retry_status = muse_retry_status_;
            muse_retry_status_.reset();
            muse_open_items_.clear();
            muse_spawns_.turn_ended();
            if (st == "failed") {
                const auto* failure = params->get("error");
                const auto* quota = failure ? failure->get("quota") : nullptr;
                const bool tier_limit = quota && quota->get_str("limitKind") == "tierLimit";
                const bool throttled = failure && failure->get_str("kind") == "modelError" &&
                    (retry_status == 429 || retry_status == 503 || retry_status == 529);
                if (tier_limit || throttled) {
                    proto::Error error;
                    error.turn = active_turn;
                    if (tier_limit) {
                        error.code = proto::ErrorCode::UsageLimit;
                        error.cause = "Muse usage limit reached";
                        if (const auto reset_ms = quota->get_u64("resetsAtMs"); reset_ms && *reset_ms >= 1000)
                            error.resets_at = *reset_ms / 1000;
                    } else {
                        error.code = proto::ErrorCode::RateLimit;
                        error.cause = "The Muse provider reported a rate limit or overload.";
                    }
                    events_out.push_back(std::move(error));
                    return Status::ok();
                }
            }
            if (st == "cancelled") st = "interrupted";
        }
        if (harness_ == Harness::Codex && st == "failed") {
            if (const auto id = turn_obj ? turn_obj->get_str("id") : std::nullopt; id && !id->empty())
                codex_last_closed_id_ = *id;
            const auto* failure = turn_obj ? turn_obj->get("error") : nullptr;
            // Error closes the manager turn and lets the existing driver serve the next prompt.
            // A usage limit says when the credits come back as the snapshot read before it said, or not at all.
            const auto with_reset = [this](proto::Error e) {
                if (e.code == proto::ErrorCode::UsageLimit && !e.resets_at) e.resets_at = codex_used_resets_at_;
                return e;
            };
            if (failure && failure->is_object()) {
                events_out.push_back(with_reset(codex_turn_failure(failure, active_turn)));
                codex_error_notice_.reset();
                return Status::ok();
            }
            if (codex_error_notice_) {
                events_out.push_back(with_reset(std::move(*codex_error_notice_)));
                codex_error_notice_.reset();
                return Status::ok();
            }
        }
        dn.outcome = (st == "interrupted") ? proto::Outcome::Stopped
                     : (st == "failed")    ? proto::Outcome::Error
                                           : proto::Outcome::Ok;
        events_out.push_back(std::move(dn));
    } else if (method == "thread/tokenUsage/updated" && params) {
        proto::MeterUpdate mu;
        proto::Usage u;
        if (const auto* usage = params->get("tokenUsage"); harness_ == Harness::Codex && usage) {
            if (const auto* last = usage->get("last")) mu.context_used = last->get_u64("totalTokens");
            mu.context_window = usage->get_u64("modelContextWindow");
            if (const auto* last = usage->get("last"); last && !usage->get("total")) {
                // v1 codex_usage: with no total, the call's own counts are added.
                proto::Usage lu;
                lu.input = last->get_u64("inputTokens");
                lu.output = last->get_u64("outputTokens");
                lu.cache_read = last->get_u64("cachedInputTokens");
                lu.cache_write = last->get_u64("cacheWriteInputTokens");
                uncache_input(lu);
                if (lu.input || lu.output || lu.cache_read || lu.cache_write) events_out.push_back(lu);
            }
            if (const auto* total = usage->get("total")) {
                u.input = total->get_u64("inputTokens");
                u.output = total->get_u64("outputTokens");
                u.cache_read = total->get_u64("cachedInputTokens");
                u.cache_write = total->get_u64("cacheWriteInputTokens");
                if (u.input) {
                    *u.input -= std::min(*u.input, u.cache_read.value_or(0));
                    *u.input -= std::min(*u.input, u.cache_write.value_or(0));
                }
                mu.usage = u;
            }
        } else {
            u.input = params->get_u64("inputTokens");
            u.output = params->get_u64("outputTokens");
            u.cache_read = params->get_u64("cachedInputTokens");
            mu.usage = u;
            mu.context_used = params->get_u64("contextUsed");
            mu.context_window = params->get_u64("contextWindow");
        }
        events_out.push_back(std::move(mu));
    } else if (method == "account/rateLimits/updated" && params) {
        const JsonValue* lim = params->get("rateLimits");
        // Only Codex's own limits (v1 codex_quota: limitId absent or "codex").
        const auto limit_id = lim && lim->is_object() ? lim->get_str("limitId") : std::nullopt;
        if (lim && lim->is_object() && (!limit_id || *limit_id == "codex")) {
            const JsonValue* cr = lim->get("credits");
            const bool has_fb = cr && (cr->get_bool("hasCredits").value_or(false) ||
                                       cr->get_bool("unlimited").value_or(false));
            // The latest reset time of the windows used up: what the turn's usage limit then says (v1 codex_quota).
            std::optional<std::uint64_t> used_resets;
            for (const char* k : {"primary", "secondary"}) {
                if (const JsonValue* w = lim->get(k); w && w->is_object()) {
                    const double pct = w->get_double("usedPercent").value_or(-1.0);
                    const auto at = w->get_u64("resetsAt");
                    if (pct >= 100.0 && at && *at > 0 && *at <= proto::kMaxInteger &&
                        (!used_resets || *at > *used_resets))
                        used_resets = at;
                    proto::Quota q;
                    q.minutes = static_cast<unsigned>(w->get_u64("windowDurationMins").value_or(0));
                    q.used_percent = static_cast<unsigned>(w->get_u64("usedPercent").value_or(0));
                    q.resets_at = at;
                    q.has_fallback_credits = has_fb;
                    if (q.minutes > 0) events_out.push_back(std::move(q));
                }
            }
            codex_used_resets_at_ = used_resets;
        }
    } else if ((method == "thread/goal/updated" || method == "thread/goal/cleared") && params) {
        bool changed = false;
        Status gs = goal_.on_notification(method, *params, &changed);
        if (!gs.is_ok()) return gs;
        if (changed) report_codex_goal(events_out);
    }

    return Status::ok();
}


void HarnessAdapter::say_harness_name(std::string text, std::vector<proto::DriverMessage>& events_out) {
    if (harness_name_said_ && *harness_name_said_ == text) return;
    harness_name_said_ = text;
    events_out.push_back(proto::HarnessName{std::move(text)});
}

void HarnessAdapter::take_codex_thread_name(const JsonValue& thread, std::vector<proto::DriverMessage>& events_out) {
    if (harness_ != Harness::Codex) return;
    if (auto name = codex_thread_name(thread)) say_harness_name(std::move(*name), events_out);
}

void HarnessAdapter::take_codex_name_line(std::string_view method, const JsonValue* params,
                                          std::vector<proto::DriverMessage>& events_out) {
    if (harness_ != Harness::Codex) return;
    if (auto name = codex_name_of(method, params, vendor_sid_)) say_harness_name(std::move(*name), events_out);
}

void HarnessAdapter::take_muse_name_line(std::string_view method, const JsonValue* params,
                                         std::vector<proto::DriverMessage>& events_out) {
    if (harness_ != Harness::Muse) return;
    if (auto name = muse_name_of(method, params, vendor_sid_)) say_harness_name(std::move(*name), events_out);
}

void HarnessAdapter::take_acp_title_line(std::string_view method, const JsonValue* params,
                                         std::vector<proto::DriverMessage>& events_out) {
    if (harness_ != Harness::Grok && harness_ != Harness::Antigravity) return;
    if (auto name = acp_title_of(method, params, vendor_sid_)) say_harness_name(std::move(*name), events_out);
}

} // namespace nexus::app::drivers
