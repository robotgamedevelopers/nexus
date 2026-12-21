#include <cstdio>
#include <ctime>
#include "sessions.h"
#if !defined(_WIN32)
#include <unistd.h>
#endif
#include "common/agents_table.h"
#include "common/stop_rule.h"
#include "common/structural_scan.h"

#include "json.h"

#include <algorithm>
#include <cctype>
#include <exception>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace nexus::app::drivers {

namespace {

constexpr std::uint64_t kCodexBootStepTimeoutMs = 30'000;

std::string toolbox_notice(std::string name, const std::string& cause) {
    if (name.empty()) name = "AI";
    if (name[0] >= 'a' && name[0] <= 'z') name[0] = static_cast<char>(name[0] - 'a' + 'A');
    return name + "'s tools are unavailable. " + cause;
}

std::string driver_exception(std::string_view type, std::string_view what, int line) {
    std::string message;
    bool space = false;
    std::size_t count = 0, cut = 0;
    for (const auto ch : what) {
        if (std::isspace(static_cast<unsigned char>(ch))) {
            space = !message.empty();
            continue;
        }
        if (space) {
            if (++count == 300) cut = message.size();
            message += ' ';
            space = false;
        }
        if ((static_cast<unsigned char>(ch) & 0xc0) != 0x80 && ++count == 300) cut = message.size();
        if (count > 300) {
            message.resize(cut);
            message += "\xe2\x80\xa6";
            break;
        }
        message += ch;
    }
    return "The driver failed the turn: " + std::string(type) + (message.empty() ? "" : ": " + message) +
           " (at sessions.cpp:" + std::to_string(line) + " in open_turn_internal)";
}

bool native_goal(Harness harness) {
    return harness == Harness::Claude || harness == Harness::Grok || harness == Harness::Codex;
}

void drop_waiting_goals(SessionSnapshot& s) {
    s.queue.erase(std::remove_if(s.queue.begin(), s.queue.end(), [](const auto& q) { return q.is_goal; }),
                  s.queue.end());
}

std::uint64_t next_goal_time(std::uint64_t now_ms) {
    constexpr std::uint64_t interval = 300'000;
    return std::min(now_ms, proto::kMaxInteger - interval) + interval;
}

// v1 sync::summaryLines. Indent every continuation line, including Unicode separators,
// so transcript text cannot introduce another speaker at the left margin.
std::string summary_lines(std::string_view text) {
    std::string out;
    out.reserve(text.size() + text.size() / 16);
    const auto at = [&text](std::size_t i) { return i < text.size() ? static_cast<unsigned char>(text[i]) : 0u; };
    while (!text.empty()) {
        std::size_t n = 0;
        if (at(0) == '\r') n = at(1) == '\n' ? 2 : 1;
        else if (at(0) == '\n' || at(0) == '\v' || at(0) == '\f') n = 1;
        else if (at(0) == 0xc2 && at(1) == 0x85) n = 2;
        else if (at(0) == 0xe2 && at(1) == 0x80 && (at(2) == 0xa8 || at(2) == 0xa9)) n = 3;
        if (n != 0) {
            out += "\n  ";
            text.remove_prefix(n);
        } else {
            out.push_back(text.front());
            text.remove_prefix(1);
        }
    }
    return out;
}

// Match v1 Drivers::summaryOf. This runs before appending the new prompt, so even
// a prompt equal to the previous one cannot hide part of the conversation.
std::string compact_history(const SessionSnapshot& s, bool peer) {
    if (!s.compacted_at_ms) return {};
    const auto secs = static_cast<std::time_t>(*s.compacted_at_ms / 1000);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &secs);
#else
    gmtime_r(&secs, &tm);
#endif
    char stamp[64]{};
    std::strftime(stamp, sizeof stamp, "%Y-%m-%dT%H:%M:%SZ", &tm);
    std::string text = std::string("[nexus: The person compacted this conversation at ") + stamp + ".]\n\n";
    text += "[nexus: this conversation with " + s.config.ai_name +
            " continues in a fresh harness session. Its newest entries so far, oldest first:]\n";
    std::size_t left = 16 * 1024;
    std::vector<std::string> parts;
    using Kind = SessionSnapshot::TranscriptItem::Kind;
    for (auto it = s.transcript.rbegin(); it != s.transcript.rend() && left; ++it) {
        std::string part;
        switch (it->kind) {
            case Kind::UserPrompt: part = it->peer ? "Message bus: " : "The person: "; break;
            case Kind::AiText: part = "You: "; break;
            case Kind::Tool: part = "Tool activity: "; break;
            case Kind::Notice: part = "nexus: "; break;
        }
        if (left <= part.size() + 1) break;
        const auto room = left - part.size() - 1;
        const auto body = summary_lines(it->text);
        std::size_t start = body.size() > room ? body.size() - room : 0;
        while (start < body.size() && (static_cast<unsigned char>(body[start]) & 0xc0) == 0x80) ++start;
        part.append(body, start, std::string::npos);
        part += '\n';
        left -= part.size();
        parts.push_back(std::move(part));
    }
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) text += *it;
    text += peer ? "[nexus: the bus message follows.]\n\n" : "[nexus: the person's prompt follows.]\n\n";
    return text;
}

JsonValue serialize_string_list(const std::vector<std::string>& values) {
    JsonValue::Array array;
    array.reserve(values.size());
    for (const auto& value : values) array.emplace_back(value);
    return JsonValue(std::move(array));
}

Status deserialize_string_list(const JsonValue* value, std::string_view field, std::vector<std::string>& out) {
    if (!value) return Status::ok();
    const auto* array = value->as_array();
    if (!array) return Status::failed("invalid " + std::string(field));
    out.reserve(array->size());
    for (const auto& entry : *array) {
        const auto* str = entry.as_string();
        if (!str) return Status::failed("invalid entry in " + std::string(field));
        out.push_back(*str);
    }
    return Status::ok();
}

std::int64_t handover_pid(const HandoverProcessState& state) {
    if (state.held_process && *state.held_process) return (*state.held_process)->pid();
    return state.pid;
}

Bytes serialize_session(const SessionSnapshot& s) {
    JsonValue::Object o;
    o["global_id"] = s.global_id;
    o["session_id"] = s.config.session_id;
    o["ai_name"] = s.config.ai_name;
    o["harness"] = std::string(harness_name(s.config.harness));
    o["account"] = s.config.account;
    o["account_has_fallback"] = s.config.account_has_fallback;
    o["binary"] = s.config.binary;
    o["account_home"] = s.config.account_home;
    o["project_dir"] = s.config.project_dir;
    o["memory_dir"] = s.config.memory_dir;
    o["model"] = s.config.model;
    o["effort"] = s.config.effort;
    o["limited"] = s.config.limited;
    o["include_project_tools"] = s.config.include_project_tools;
    o["read_dirs"] = serialize_string_list(s.config.read_dirs);
    o["keep_out"] = serialize_string_list(s.config.keep_out);
    o["deny_write"] = serialize_string_list(s.config.deny_write);
    if (s.config.net_tcp) o["net_tcp"] = serialize_string_list(*s.config.net_tcp);
    o["native_bus_sender"] = s.config.native_bus_sender;
    o["max_subagents"] = JsonValue(static_cast<std::uint64_t>(clamp_max_subagents(s.config.max_subagents)));
    o["next_turn"] = JsonValue(s.next_turn);
    o["open_turn"] = JsonValue(s.open_turn);
    o["vendor_session_id"] = s.vendor_session_id;
    o["durable_live"] = s.durable_live;
    o["driver_down"] = s.driver_down;
    if (s.last_turn_errored) {
        o["last_turn_errored"] = true;
        if (s.credits.awaits_person()) o["throttle_awaits_person"] = true;
        o["last_error_code"] = s.last_error_code;
        o["last_error_message"] = s.last_error_message;
    }
    if (s.last_exit_status) o["last_exit_status"] = JsonValue(*s.last_exit_status);
    o["sign_in_held"] = s.sign_in_held;
    o["stopped_by_person"] = s.stopped_by_person;
    o["wake_pending"] = s.wake_pending;
    if (!s.goal.empty()) o["goal"] = s.goal;
    if (s.goal_next_ms) o["goal_next_ms"] = JsonValue(s.goal_next_ms);
    if (s.pending_goal_clear) o["pending_goal_clear"] = true;
    if (s.compacted_at_ms) o["compacted_at_ms"] = JsonValue(*s.compacted_at_ms);
    o["return_owed"] = JsonValue(static_cast<std::uint64_t>(s.return_owed));
    o["return_carried"] = s.return_carried;
    o["return_sent_count"] = JsonValue(static_cast<std::uint64_t>(s.return_sent_count));
    o["last_return_notice"] = s.last_return_notice;
    o["instructions_commit_sha"] = s.instructions_commit_sha;
    o["instructions_sha256"] = s.instructions_sha256;
    o["credits_out"] = s.credits.out();
    o["credits_reset_at"] = JsonValue(s.credits.reset_at());
    o["credits_account"] = s.credits.out_account();
    o["credits_last_woke"] = JsonValue(s.credits.last_woke_reset_at());
    o["open_turn_is_peer"] = s.open_turn_is_peer;
    o["turn_answered"] = s.turn_answered;
    o["mcp_wait_active"] = s.mcp_wait_active;
    o["mcp_wait_nonce"] = s.mcp_wait_nonce;
    o["mcp_wait_tool"] = s.mcp_wait_tool;
    o["mcp_preempt_count"] = JsonValue(static_cast<std::uint64_t>(s.mcp_preempt_count));
    o["last_mcp_yield_notice"] = s.last_mcp_yield_notice;
    o["growing_text"] = s.growing_text;
    JsonValue::Array ta;
    for (const auto& ti : s.transcript) {
        JsonValue::Object to;
        const char* ks = "notice";
        switch (ti.kind) {
            case SessionSnapshot::TranscriptItem::Kind::UserPrompt: ks = "user"; break;
            case SessionSnapshot::TranscriptItem::Kind::AiText: ks = "ai"; break;
            case SessionSnapshot::TranscriptItem::Kind::Notice: ks = "notice"; break;
            case SessionSnapshot::TranscriptItem::Kind::Tool: ks = "tool"; break;
        }
        to["kind"] = ks;
        to["turn"] = JsonValue(ti.turn);
        to["text"] = ti.text;
        if (ti.peer) to["peer"] = true;
        ta.emplace_back(std::move(to));
    }
    o["transcript"] = JsonValue(std::move(ta));
    JsonValue::Array qa;
    for (const auto& q : s.queue) {
        JsonValue::Object qo;
        qo["text"] = q.text;
        qo["is_peer"] = q.is_peer;
        qo["is_wake"] = q.is_wake;
        if (q.is_goal) qo["is_goal"] = true;
        qa.emplace_back(std::move(qo));
    }
    o["queue"] = JsonValue(std::move(qa));
    const std::string dump = JsonValue(std::move(o)).dump();
    return Bytes(reinterpret_cast<const std::uint8_t*>(dump.data()),
                 reinterpret_cast<const std::uint8_t*>(dump.data()) + dump.size());
}

Status deserialize_session(ByteSpan raw, SessionSnapshot& out) {
    const std::string txt(reinterpret_cast<const char*>(raw.data()), raw.size());
    JsonValue doc;
    Status ps = parse_json(txt, doc);
    if (!ps.is_ok()) return ps;
    if (!doc.is_object()) {
        return Status::failed("session record is not a JSON object");
    }
    const auto sid = doc.get_str("session_id");
    if (!sid || sid->empty()) {
        return Status::failed("missing or empty session_id");
    }
    const auto ai = doc.get_str("ai_name");
    if (!ai || ai->empty()) {
        return Status::failed("missing or empty ai_name");
    }
    const auto hs = doc.get_str("harness");
    if (!hs) {
        return Status::failed("missing harness");
    }
    const auto parsed_h = parse_harness(*hs);
    if (!parsed_h) {
        return Status::failed("unknown harness");
    }
    std::uint64_t next_turn_val = 1;
    if (doc.get("next_turn") != nullptr) {
        const auto nt = doc.get_u64("next_turn");
        if (!nt || *nt < 1) {
            return Status::failed("invalid next_turn");
        }
        next_turn_val = *nt;
    }

    out = SessionSnapshot{};
    const auto global_id = doc.get_str("global_id");
    if (!global_id && doc.get("global_id")) return Status::failed("invalid global_id");
    out.global_id = global_id.value_or("");
    out.config.session_id = *sid;
    out.config.ai_name = *ai;
    out.config.harness = *parsed_h;
    out.config.account = doc.get_str("account").value_or("");
    out.config.account_has_fallback = doc.get_bool("account_has_fallback").value_or(false);
    out.config.binary = doc.get_str("binary").value_or("");
    out.config.account_home = doc.get_str("account_home").value_or("");
    out.config.project_dir = doc.get_str("project_dir").value_or("");
    out.config.memory_dir = doc.get_str("memory_dir").value_or("");
    out.config.model = doc.get_str("model").value_or("");
    out.config.effort = doc.get_str("effort").value_or("");
    // A stored "admin" (records written before this field was dropped) is ignored: admin is the authority's answer.
    out.config.limited = doc.get_bool("limited").value_or(true);
    out.config.include_project_tools = doc.get_bool("include_project_tools").value_or(true);
    Status wall = deserialize_string_list(doc.get("read_dirs"), "read_dirs", out.config.read_dirs);
    if (!wall.is_ok()) return wall;
    wall = deserialize_string_list(doc.get("keep_out"), "keep_out", out.config.keep_out);
    if (!wall.is_ok()) return wall;
    wall = deserialize_string_list(doc.get("deny_write"), "deny_write", out.config.deny_write);
    if (!wall.is_ok()) return wall;
    if (const auto* net_tcp = doc.get("net_tcp")) {
        wall = deserialize_string_list(net_tcp, "net_tcp", out.config.net_tcp.emplace());
        if (!wall.is_ok()) return wall;
    }
    out.config.native_bus_sender = doc.get_bool("native_bus_sender").value_or(false);
    out.config.max_subagents = clamp_max_subagents(
        static_cast<unsigned>(doc.get_u64("max_subagents").value_or(kDefaultMaxSubagents)));
    out.next_turn = next_turn_val;
    out.open_turn = doc.get_u64("open_turn").value_or(0);
    out.vendor_session_id = doc.get_str("vendor_session_id").value_or("");
    out.durable_live = doc.get_bool("durable_live").value_or(false);
    out.driver_down = doc.get_bool("driver_down").value_or(false);
    out.last_turn_errored = doc.get_bool("last_turn_errored").value_or(false);
    if (out.last_turn_errored) {
        out.last_error_code = doc.get_str("last_error_code").value_or("");
        out.last_error_message = doc.get_str("last_error_message").value_or("");
    }
    const auto exit_status = doc.get_i64("last_exit_status");
    if (exit_status && *exit_status >= std::numeric_limits<int>::min() &&
        *exit_status <= std::numeric_limits<int>::max()) {
        out.last_exit_status = static_cast<int>(*exit_status);
    }
    out.sign_in_held = doc.get_bool("sign_in_held").value_or(false);
    out.stopped_by_person = doc.get_bool("stopped_by_person").value_or(false);
    out.wake_pending = doc.get_bool("wake_pending").value_or(false);
    out.goal = doc.get_str("goal").value_or("");
    out.goal_next_ms = doc.get_u64("goal_next_ms").value_or(0);
    out.pending_goal_clear = doc.get_bool("pending_goal_clear").value_or(false);
    out.compacted_at_ms = doc.get_u64("compacted_at_ms");
    out.return_owed = static_cast<std::uint32_t>(doc.get_u64("return_owed").value_or(0));
    out.return_carried = doc.get_bool("return_carried").value_or(false);
    out.return_sent_count = static_cast<std::uint32_t>(doc.get_u64("return_sent_count").value_or(0));
    out.last_return_notice = doc.get_str("last_return_notice").value_or("");
    out.instructions_commit_sha = doc.get_str("instructions_commit_sha").value_or("");
    out.instructions_sha256 = doc.get_str("instructions_sha256").value_or("");
    out.credits.restore(doc.get_bool("credits_out").value_or(false),
                        doc.get_u64("credits_reset_at").value_or(0),
                        doc.get_str("credits_account").value_or(""),
                        doc.get_u64("credits_last_woke").value_or(0));
    if (doc.get_bool("throttle_awaits_person").value_or(false)) out.credits.throttled(std::nullopt);
    out.open_turn_is_peer = doc.get_bool("open_turn_is_peer").value_or(false);
    out.turn_answered = doc.get_bool("turn_answered").value_or(false);
    out.mcp_wait_active = doc.get_bool("mcp_wait_active").value_or(false);
    out.mcp_wait_nonce = doc.get_str("mcp_wait_nonce").value_or("");
    out.mcp_wait_tool = doc.get_str("mcp_wait_tool").value_or("");
    out.mcp_preempt_count = static_cast<std::uint32_t>(doc.get_u64("mcp_preempt_count").value_or(0));
    out.last_mcp_yield_notice = doc.get_str("last_mcp_yield_notice").value_or("");
    out.growing_text = doc.get_str("growing_text").value_or("");
    if (const JsonValue* ta = doc.get("transcript"); ta && ta->as_array()) {
        for (const auto& item : *ta->as_array()) {
            const auto ks = item.get_str("kind").value_or("notice");
            SessionSnapshot::TranscriptItem ti;
            if (ks == "user") ti.kind = SessionSnapshot::TranscriptItem::Kind::UserPrompt;
            else if (ks == "ai") ti.kind = SessionSnapshot::TranscriptItem::Kind::AiText;
            else if (ks == "tool") ti.kind = SessionSnapshot::TranscriptItem::Kind::Tool;
            else ti.kind = SessionSnapshot::TranscriptItem::Kind::Notice;
            ti.turn = item.get_u64("turn").value_or(0);
            ti.text = item.get_str("text").value_or("");
            ti.peer = item.get_bool("peer").value_or(false);
            out.transcript.push_back(std::move(ti));
        }
    }
    if (const JsonValue* qa = doc.get("queue"); qa && qa->as_array()) {
        for (const auto& item : *qa->as_array()) {
            if (const auto* qs = item.as_string()) {
                out.queue.push_back(SessionSnapshot::QueuedPrompt{*qs, /*is_peer=*/true, /*is_wake=*/false});
            } else if (item.is_object()) {
                SessionSnapshot::QueuedPrompt qp;
                qp.text = item.get_str("text").value_or("");
                qp.is_peer = item.get_bool("is_peer").value_or(true);
                qp.is_wake = item.get_bool("is_wake").value_or(false);
                qp.is_goal = item.get_bool("is_goal").value_or(false);
                out.queue.push_back(std::move(qp));
            }
        }
    }
    return Status::ok();
}

// Standalone structural-only fallback redactor delegating to shared app/common/structural_scan.h
// (one canonical rule set across vault, edges, and drivers; zero app/vault dependency in app/drivers).
class StructuralTurnRedactor final : public TurnStreamRedactor {
public:
    std::string feed(std::string_view chunk) override {
        if (pem_.active) {
            buf_.append(chunk.data(), chunk.size());
            std::size_t drop = 0;
            const bool still = pem_.consume(buf_, drop);
            cuts_.consume(drop, {});
            if (drop > 0) buf_.erase(0, drop);
            if (still) return {};
            return drain(false);
        }
        buf_.append(chunk.data(), chunk.size());
        return drain(false);
    }

    std::string finish() override {
        if (pem_.active) {
            std::size_t drop = 0;
            const bool all_pem = pem_.finish(buf_, drop);
            cuts_.consume(drop, {});
            if (drop > 0) buf_.erase(0, drop);
            if (all_pem) return {};
        }
        return drain(true);
    }

    bool mark_cut() override { return cuts_.mark(buf_.size()); }
    std::vector<std::size_t> take_cuts() override { return cuts_.take(); }

private:
    static bool is_ws(char c) noexcept {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r';
    }

    std::string drain(bool final_flush) {
        if (buf_.empty()) return {};
        structural_scan::StructuralOptions opts;
        if (!final_flush) {
            const std::size_t bp = buf_.rfind("-----BEGIN ");
            if (bp != std::string::npos) {
                bool closed = false;
                const std::size_t span = pem_scan::scan_pem_span(buf_, bp, closed);
                if (!closed && (span == 0 || bp + span == buf_.size()) && buf_.size() < 65536) {
                    return {};
                }
            }
            std::size_t emit_len = buf_.size();
            std::size_t tail_start = emit_len;
            auto is_delim = [](char c) noexcept {
                return is_ws(c) || c == '=' || c == '"' || c == '\'' || c == '(' || c == '[' || c == ',';
            };
            while (tail_start > 0 && !is_delim(buf_[tail_start - 1])) --tail_start;
            const std::string_view tail_word(buf_.data() + tail_start, emit_len - tail_start);
            const bool hold_tail = structural_scan::could_be_secret_word(tail_word);
            std::size_t prev_end = tail_start;
            while (prev_end > 0 && is_ws(buf_[prev_end - 1])) --prev_end;
            std::size_t prev_start = prev_end;
            while (prev_start > 0 && !is_ws(buf_[prev_start - 1])) --prev_start;
            const std::string_view prev_word(buf_.data() + prev_start, prev_end - prev_start);
            const bool after_auth =
                (prev_end > prev_start) &&
                ((pem_scan::ci_starts_with(prev_word, "bearer") && prev_word.size() == 6) ||
                 (pem_scan::ci_starts_with(prev_word, "basic") && prev_word.size() == 5));
            if (after_auth) {
                emit_len = prev_start;
            } else if (hold_tail) {
                emit_len = tail_start;
            }
            if (emit_len == 0) return {};
            const std::string_view slice(buf_.data(), emit_len);
            const std::size_t pb = slice.rfind("-----BEGIN ");
            bool pem_closed = false;
            const bool opens_pem = (pb != std::string_view::npos &&
                pem_scan::scan_pem_span(slice, pb, pem_closed) == slice.size() - pb && !pem_closed);
            auto mapped = cuts_.prefix(emit_len);
            std::string out = structural_scan::scrub_structural(slice, opts, mapped.empty() ? nullptr : &mapped);
            cuts_.consume(emit_len, mapped);
            if (opens_pem) pem_.enter();
            buf_.erase(0, emit_len);
            return out;
        }
        std::string all = std::move(buf_);
        buf_.clear();
        auto mapped = cuts_.prefix(all.size());
        std::string out = structural_scan::scrub_structural(all, opts, mapped.empty() ? nullptr : &mapped);
        cuts_.consume(all.size(), mapped);
        return out;
    }

    std::string buf_;
    StreamRedactionCuts cuts_;
    pem_scan::PemStreamState pem_;
};
std::string bytes_to_hex(ByteSpan raw) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(raw.size() * 2);
    for (const std::uint8_t b : raw) {
        out.push_back(kHex[(b >> 4) & 0x0fU]);
        out.push_back(kHex[b & 0x0fU]);
    }
    return out;
}

store::Bytes serialize_quarantined_record(std::string_view orig_key, std::string_view error,
                                          std::uint64_t quarantined_at_ms, ByteSpan raw_bytes) {
    JsonValue::Object o;
    o["orig_key"] = std::string(orig_key);
    o["error"] = std::string(error);
    o["quarantined_at_ms"] = quarantined_at_ms;
    o["raw_hex"] = bytes_to_hex(raw_bytes);
    const std::string dump = JsonValue(std::move(o)).dump();
    return store::Bytes(reinterpret_cast<const std::uint8_t*>(dump.data()),
                        reinterpret_cast<const std::uint8_t*>(dump.data()) + dump.size());
}

CorruptSessionRecord decode_quarantined_record(const std::string& qkey, ByteSpan raw) {
    CorruptSessionRecord rec;
    rec.quarantined_key = qkey;
    JsonValue doc;
    const std::string text(reinterpret_cast<const char*>(raw.data()), raw.size());
    if (parse_json(text, doc).is_ok() && doc.is_object()) {
        rec.key = doc.get_str("orig_key").value_or(qkey);
        rec.error = doc.get_str("error").value_or("corrupt session record");
        rec.quarantined_at_ms = doc.get_u64("quarantined_at_ms").value_or(0);
    } else {
        rec.key = qkey;
        rec.error = "unparseable quarantined record";
    }
    return rec;
}

const char* terminal_error_code(proto::ErrorCode code) {
    switch (code) {
        case proto::ErrorCode::Protocol: return "protocol";
        case proto::ErrorCode::NoCredential: return "no_credential";
        case proto::ErrorCode::SessionNotFound: return "session_not_found";
        case proto::ErrorCode::Harness: return "driver_turn_failed";
        case proto::ErrorCode::UsageLimit: return "usage-limit";
        case proto::ErrorCode::ModelLimit: return "model_limit";
        case proto::ErrorCode::RateLimit: return "rate-limit";
        case proto::ErrorCode::Unreachable: return "unreachable";
        case proto::ErrorCode::Other: return "other";
    }
    return "other";
}

} // namespace

// Live protocol state travels with the process. Keep adapter buffers and
// unresolved redaction cuts out of the durable session record.
struct DriverContinuation {
    using Runtime = DriverSessionManager::Runtime;
    std::string global_id;
    std::uint64_t open_turn;
    std::uint64_t next_turn;
    std::int64_t pid;
    std::uint64_t next_req_id;
    std::uint64_t next_steer_id;
    std::uint64_t discard_steers_for_turn;
    CodexGoalTracker codex_goal;
    std::uint64_t goal_request;
    std::uint64_t goal_revision;
    std::string goal_method;
    std::uint64_t native_goal_turn;
    std::unique_ptr<HarnessAdapter> adapter;
    std::unique_ptr<TurnStreamRedactor> redactor;
    std::deque<Runtime::NoticeCut> cuts;
    SessionSnapshot transient;

    static void copy_live_fields(SessionSnapshot& dst, const SessionSnapshot& src) {
        dst.child_count = src.child_count;
        dst.child_labels = src.child_labels;
        dst.child_models = src.child_models;
        dst.child_efforts = src.child_efforts;
        dst.loaded_from_dirty_tree = src.loaded_from_dirty_tree;
        dst.open_turn_is_wake = src.open_turn_is_wake;
        dst.turn_errored = src.turn_errored;
        dst.last_steer_sent_cancel = src.last_steer_sent_cancel;
        dst.growing_continuing = src.growing_continuing;
        dst.pending_steers = src.pending_steers;
        dst.in_flight_steers = src.in_flight_steers;
        dst.delivered_steers = src.delivered_steers;
        dst.refused_steers = src.refused_steers;
        dst.concurrent_steer_sent = src.concurrent_steer_sent;
        dst.meter = src.meter;
        dst.features = src.features;
    }

    DriverContinuation(Runtime& rt, std::int64_t process_id)
        : global_id(rt.snap.global_id), open_turn(rt.snap.open_turn), next_turn(rt.snap.next_turn),
          pid(process_id), next_req_id(rt.next_req_id), next_steer_id(rt.next_steer_id),
          discard_steers_for_turn(rt.discard_steers_for_turn),
          codex_goal(rt.codex_goal), goal_request(rt.goal_request), goal_revision(rt.goal_revision),
          goal_method(rt.goal_method), native_goal_turn(rt.native_goal_turn),
          adapter(std::make_unique<HarnessAdapter>(*rt.adapter)),
          redactor(std::move(rt.turn_redactor)), cuts(std::move(rt.notice_cuts)) {
        // These can change while running, independently of the wall decision.
        // Resume only the thread and settings observed at detach.
        transient.vendor_session_id = rt.snap.vendor_session_id;
        transient.config.model = rt.snap.config.model;
        transient.config.effort = rt.snap.config.effort;
        transient.config.account = rt.snap.config.account;
        transient.config.account_has_fallback = rt.snap.config.account_has_fallback;
        transient.config.native_bus_sender = rt.snap.config.native_bus_sender;
        copy_live_fields(transient, rt.snap);
    }

    bool matches(const SessionSnapshot& s, std::int64_t process_id) const {
        return adapter && pid == process_id && global_id == s.global_id &&
               open_turn == s.open_turn && next_turn == s.next_turn &&
               transient.vendor_session_id == s.vendor_session_id &&
               transient.config.model == s.config.model && transient.config.effort == s.config.effort &&
               transient.config.account == s.config.account &&
               transient.config.account_has_fallback == s.config.account_has_fallback &&
               transient.config.native_bus_sender == s.config.native_bus_sender;
    }

    // Until all recovery writes succeed the predecessor may need to reclaim this state.
    void install(Runtime& rt) {
        rt.next_req_id = next_req_id;
        rt.next_steer_id = next_steer_id;
        rt.discard_steers_for_turn = discard_steers_for_turn;
        rt.codex_goal = std::move(codex_goal);
        rt.goal_request = goal_request;
        rt.goal_revision = goal_revision;
        rt.goal_method = std::move(goal_method);
        rt.native_goal_turn = native_goal_turn;
        rt.adapter = std::move(adapter);
        rt.turn_redactor = std::move(redactor);
        rt.notice_cuts = std::move(cuts);
    }
};

DriverSessionManager::~DriverSessionManager() {
    for (auto& kv : sessions_) flush_turn_redactor(kv.second);
}

void DriverSessionManager::shutdown() {
    if (closed_) return;
    closed_ = true;
    set_wall_wrapper(nullptr);
    set_admin_authority(nullptr);
    set_account_switch_authority(nullptr);
    set_turn_redactor_factory(nullptr);
    sessions_.clear();
}

void DriverSessionManager::set_turn_redactor_factory(TurnRedactorFactory factory) {
    for (auto& kv : sessions_) flush_turn_redactor(kv.second);
    redactor_factory_ = std::move(factory);
}

std::unique_ptr<TurnStreamRedactor> DriverSessionManager::make_turn_redactor() const {
    if (redactor_factory_) return redactor_factory_();
    return std::make_unique<StructuralTurnRedactor>();
}

std::string DriverSessionManager::scrub_text(std::string_view in) const {
    if (in.empty()) return {};
    auto r = make_turn_redactor();
    std::string out = r->feed(in);
    out += r->finish();
    return out;
}

void DriverSessionManager::flush_turn_redactor(Runtime& rt) {
    if (!rt.turn_redactor) return;
    std::string tail = rt.turn_redactor->finish();
    append_redacted_text(rt, tail);
    rt.turn_redactor.reset();
}

void DriverSessionManager::append_redacted_text(Runtime& rt, std::string_view text) {
    auto& transcript = rt.snap.transcript;
    auto& cuts = rt.notice_cuts;
    std::size_t offset = 0;
    for (const auto boundary : rt.turn_redactor->take_cuts()) {
        auto& cut = cuts.front();
        cut.tail.append(text.substr(offset, boundary - offset));
        // The notice is already durable. Complete the reply on its earlier side.
        if (cut.has_reply) {
            transcript[cut.notice_index - 1].text += cut.tail;
        } else if (cut.tail.find_first_not_of(" \t\r\n") != std::string::npos) {
            auto notice = transcript.begin() + cut.notice_index;
            const auto turn = notice == transcript.end() ? rt.snap.open_turn : notice->turn;
            transcript.insert(notice, SessionSnapshot::TranscriptItem{
                SessionSnapshot::TranscriptItem::Kind::AiText, turn, std::move(cut.tail), cut.peer});
            for (auto& pending : cuts) ++pending.notice_index;
            rt.snap.growing_continuing = true;
        }
        cuts.pop_front();
        offset = boundary;
    }
    if (cuts.empty()) {
        rt.snap.growing_text.append(text.substr(offset));
    } else {
        cuts.front().tail.append(text.substr(offset));
    }
}

DriverSessionManager::DriverSessionManager(store::Store& store, ProcessHost& host, std::string server_guid,
                                           std::string server_home, DriverFaultToggles faults)
    : store_(store),
      host_(host),
      server_guid_(std::move(server_guid)),
      server_home_(std::move(server_home)),
      faults_(faults) {}

Status DriverSessionManager::open(store::Store& store, ProcessHost& host, std::string server_guid,
                                  std::string server_home, std::unique_ptr<DriverSessionManager>& out,
                                  DriverFaultToggles faults, std::uint64_t now_ms) {
    if (server_guid.empty()) return Status::refused("server_guid must not be empty");
    std::unique_ptr<DriverSessionManager> mgr(
        new DriverSessionManager(store, host, std::move(server_guid), std::move(server_home), faults));
    Status rs = mgr->recover_from_store(nullptr, now_ms);
    if (!rs.is_ok()) return rs;
    out = std::move(mgr);
    return Status::ok();
}

Status DriverSessionManager::open_for_swap(store::Store& store, ProcessHost& host, std::string server_guid,
                                           std::string server_home,
                                           const std::map<std::string, HandoverProcessState>& live_handovers,
                                           std::unique_ptr<DriverSessionManager>& out,
                                           DriverFaultToggles faults, std::uint64_t now_ms,
                                           AdminAuthority admin_authority) {
    if (server_guid.empty()) return Status::refused("server_guid must not be empty");
    // Reject aliases before consuming handles or modifying the store.
    std::set<std::int64_t> pids;
    for (const auto& entry : live_handovers) {
        const auto pid = handover_pid(entry.second);
        if (pid > 0 && !pids.insert(pid).second) {
            return Status::conflict("multiple sessions claim held driver pid " + std::to_string(pid));
        }
    }
    std::unique_ptr<DriverSessionManager> mgr(
        new DriverSessionManager(store, host, std::move(server_guid), std::move(server_home), faults));
    // Adoption checks each driver's launch decision against the authority's answer now, so it is set first.
    mgr->set_admin_authority(std::move(admin_authority));
    Status rs = mgr->recover_from_store(&live_handovers, now_ms);
    if (!rs.is_ok()) return rs;
    out = std::move(mgr);
    return Status::ok();
}

Status DriverSessionManager::persist_session(const SessionSnapshot& snap) {
    return persist_record(snap.config.session_id, serialize_session(snap));
}

Status DriverSessionManager::persist_record(const std::string& session_id, Bytes record) {
    return store_.transact([&](store::Transaction& tx) {
        return tx.put(std::string(kSessionKind), session_id, std::move(record), store::SchemaVersion{1, 1, 1});
    });
}

void DriverSessionManager::configure_adapter_context(Runtime& rt) {
    if (!rt.adapter) return;
    if (rt.snap.config.harness == Harness::Codex && !rt.snap.vendor_session_id.empty())
        rt.adapter->bind_codex_thread(rt.snap.vendor_session_id);
    rt.adapter->set_image_scope(
        CodexImageScope{rt.snap.config.project_dir, rt.snap.config.account_home, rt.snap.config.keep_out});
    rt.adapter->set_ignore_manage_subagents_kill(faults_.ignore_manage_subagents_kill);
    rt.adapter->set_unbounded_queue_steers(faults_.unbounded_queue_steers);
    AgentParentContext ctx;
    ctx.model = rt.snap.config.model;
    ctx.effort = rt.snap.config.effort;
    if (rt.snap.config.harness == Harness::Antigravity && !rt.snap.config.account_home.empty()) {
        ctx.brain_dir = rt.snap.config.account_home + "/.gemini/antigravity-cli/brain";
    }
    rt.adapter->set_agent_parent_context(std::move(ctx));
}

bool DriverSessionManager::apply_credits_book_if_idle(SessionSnapshot& s, std::uint64_t now_ms) {
    if (s.config.account.empty() || s.credits.out() ||
        account_has_fallback_credits(s.config.harness, s.config.account_has_fallback)) {
        return false;
    }
    if (s.open_turn != 0 || s.child_count != 0) return false;
    const std::uint64_t book_reset = CreditsBook::until(store_, s.config.account, now_ms / 1000ULL);
    if (book_reset == 0) return false;
    s.credits.limit_reported(book_reset, s.config.account);
    s.credits.exhausted();
    return true;
}

Status DriverSessionManager::recover_from_store(
    const std::map<std::string, HandoverProcessState>* live_handovers, std::uint64_t now_ms) {
    if (now_ms > 0) last_now_ms_ = now_ms;
    (void)updater_.load_from_store(store_);
    corrupt_sessions_.clear();
    for (const auto& qr : store_.list(std::string(kQuarantinedSessionKind))) {
        corrupt_sessions_.push_back(decode_quarantined_record(qr.key, ByteSpan(qr.value)));
    }
    // Keep rejected processes alive until all recovery writes succeed. On failure return the
    // claimed POSIX handles unchanged so the predecessor can resume them.
    std::map<std::string, std::unique_ptr<ProcessHandle>> rejected;
    const auto restore_handover = [&](const std::string& id, std::unique_ptr<ProcessHandle>& proc) {
        if (!proc || live_handovers == nullptr) return;
        const auto held = live_handovers->find(id);
        if (held != live_handovers->end() && held->second.held_process && !*held->second.held_process)
            *held->second.held_process = std::move(proc);
    };
    const auto recover_failure = [&](Status status) {
        for (auto& [id, rt] : sessions_) restore_handover(id, rt.proc);
        for (auto& [id, proc] : rejected) restore_handover(id, proc);
        return status;
    };
    std::uint64_t qseq = 1;
    for (const auto& r : store_.list(std::string(kSessionKind))) {
        SessionSnapshot s;
        Status ds = deserialize_session(ByteSpan(r.value), s);
        if (ds.is_ok() && s.config.session_id != r.key) {
            ds = Status::failed("session_id does not match its store key");
        }
        const std::string expected_id = server_guid_ + "." + r.key;
        if (ds.is_ok() && !s.global_id.empty() && s.global_id != expected_id) {
            ds = Status::failed("global_id does not match the server and store key");
        }
        if (!ds.is_ok()) {
            std::string qkey;
            const store::Bytes qpayload = serialize_quarantined_record(r.key, ds.message(), now_ms, ByteSpan(r.value));
            Status qst = store_.transact([&](store::Transaction& tx) {
                Status es = tx.erase(std::string(kSessionKind), r.key);
                if (!es.is_ok()) return es;
                std::uint64_t suffix = qseq;
                do {
                    qkey = r.key + "@" + std::to_string(now_ms) + "#" + std::to_string(suffix++);
                } while (tx.get(std::string(kQuarantinedSessionKind), qkey).has_value());
                qseq = suffix;
                return tx.put(std::string(kQuarantinedSessionKind), qkey, qpayload, store::SchemaVersion{1, 0, 1});
            });
            if (!qst.is_ok()) return recover_failure(qst);
            corrupt_sessions_.push_back(CorruptSessionRecord{r.key, ds.message(), qkey, now_ms});
            continue;
        }

        // Legacy writers omitted this field or wrote an empty string.
        bool mutated = s.global_id.empty();
        if (mutated) s.global_id = expected_id;
        std::unique_ptr<ProcessHandle> adopted_proc;
        if (live_handovers != nullptr) {
            auto hit = live_handovers->find(s.config.session_id);
            if (hit != live_handovers->end()) {
                if (host_.adopt(hit->second, adopted_proc).is_ok() && adopted_proc != nullptr) {
                    const auto& live = hit->second.continuation;
                    if (hit->second.launch_key.empty() || hit->second.launch_key != launch_key(s.config) ||
                        (live ? !live->matches(s, adopted_proc->pid()) : s.open_turn != 0)) {
                        // A stale launch decision or mismatched turn cannot safely continue.
                        rejected.emplace(s.config.session_id, std::move(adopted_proc));
                    } else {
                        if (live) DriverContinuation::copy_live_fields(s, live->transient);
                        s.driver_alive = true;
                        s.durable_live = true;
                        s.driver_down = false;
                        s.last_exit_status.reset();
                    }
                } else {
                    adopted_proc.reset();
                }
            }
        }

        // Older servers could durably queue an empty user submission. Drop it on recovery so it
        // cannot become an invisible turn ahead of valid queued work.
        const auto empty_prompts = std::remove_if(s.queue.begin(), s.queue.end(), [](const auto& prompt) {
            return !prompt.is_peer && !prompt.is_wake && prompt.text.empty();
        });
        mutated = mutated || empty_prompts != s.queue.end();
        s.queue.erase(empty_prompts, s.queue.end());
        // EndedWork / cut-turn recovery: an un-adopted driver started before crash with no observed exit MUST emit
        // an explicit RETURNED notice and never silently drop unconfirmed notices!
        if (!adopted_proc && (s.durable_live || s.open_turn != 0)) {
            s.durable_live = false;
            const bool was_open = (s.open_turn != 0);
            s.open_turn = 0;
            s.open_turn_is_peer = false;
            s.mcp_wait_active = false;
            s.mcp_wait_nonce.clear();
            s.mcp_wait_tool.clear();
            s.driver_alive = false;
            s.driver_down = true;
            if (!faults_.drop_turn_return_on_crash) {
                if (was_open || s.return_carried || s.return_owed == 0) {
                    ++s.return_owed;
                }
                s.last_return_notice =
                    "RETURNED: nexus-server restarted before your previous driver/turn ended; verify background work.";
            } else {
                s.return_owed = 0;
            }
            s.return_carried = false;
            mutated = true;
        }
        if (apply_credits_book_if_idle(s, now_ms)) {
            mutated = true;
        }
        if (adopted_proc || mutated) {
            Status ps = persist_session(s);
            if (!ps.is_ok()) {
                restore_handover(s.config.session_id, adopted_proc);
                return recover_failure(ps);
            }
        }
        if (!s.config.binary.empty()) {
            updater_.use(std::string(harness_name(s.config.harness)), s.config.binary);
        }
        Runtime rt;
        if (adopted_proc) rt.started_key = live_handovers->at(s.config.session_id).launch_key;
        rt.snap = std::move(s);
        rt.proc = std::move(adopted_proc);
        rt.adapter = std::make_unique<HarnessAdapter>(rt.snap.config.harness);
        configure_adapter_context(rt);
        sessions_.emplace(rt.snap.config.session_id, std::move(rt));
    }
    if (live_handovers) {
        for (auto& [id, rt] : sessions_) {
            if (!rt.proc) continue;
            if (const auto& live = live_handovers->at(id).continuation) {
                live->install(rt);
                configure_adapter_context(rt);
            }
        }
    }
    for (auto& [id, proc] : rejected) {
        (void)id;
        (void)proc->terminate(true);
    }
    // A successful swap owns the whole handover. Stop any drivers left in the
    // map because their session was missing, quarantined, or could not adopt.
    if (live_handovers != nullptr) {
        for (const auto& [id, state] : *live_handovers) {
            (void)id;
            if (state.held_process && *state.held_process) {
                (void)(*state.held_process)->terminate(true);
                state.held_process->reset();
            }
        }
    }
    return Status::ok();
}

Status DriverSessionManager::detach_session_for_handover(const std::string& session_id, HandoverProcessState& out) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (!rt.proc || !rt.snap.driver_alive) return Status::refused("session driver is not running");
    if (rt.codex_boot != Runtime::CodexBoot::Ready)
        return Status::refused("Codex driver is starting; retry handover after its thread is ready");
    if (rt.restart_pending || rt.closing_since_ms.has_value())
        return Status::refused("cannot detach while the driver is closing or restarting");
    // Custom streams can depend on the predecessor's lifetime. Never flush a
    // partial word merely to make a swap possible.
    if (rt.turn_redactor && redactor_factory_)
        return Status::refused("cannot detach a custom redaction stream before its text block ends");
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) return ps;
    Status ds = rt.proc->detach_for_handover(out);
    if (!ds.is_ok()) return ds;
    out.launch_key = rt.started_key;
    out.continuation = std::make_shared<DriverContinuation>(rt, handover_pid(out));
    rt.proc.reset();
    rt.started_key.clear();
    rt.snap.driver_alive = false; // The durable live mark follows the held process.
    return Status::ok();
}

Status DriverSessionManager::reattach_held_driver(const std::string& session_id, const HandoverProcessState& state,
                                                    std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (rt.proc) return Status::conflict("session already owns a driver: " + session_id);
    const auto pid = handover_pid(state);
    if (pid > 0) {
        for (const auto& [owner, live] : sessions_) {
            if (live.proc && live.proc->pid() == pid) {
                return Status::conflict("held driver is already owned by session " + owner);
            }
        }
    }
    if (state.continuation ? !state.continuation->matches(rt.snap, pid) : rt.snap.open_turn != 0)
        return Status::refused("held driver does not match this session's turn");
    std::unique_ptr<ProcessHandle> adopted;
    Status as = host_.adopt(state, adopted);
    if (!as.is_ok()) return as;
    if (!adopted) return Status::failed("process host returned no driver on adoption");
    if (state.launch_key.empty() || state.launch_key != launch_key(rt.snap.config)) {
        // The previous launch decision is stale. Stop the driver and close out any detached turn.
        (void)adopted->terminate(true);
        adopted.reset();
        if (rt.snap.durable_live || rt.snap.open_turn != 0) {
            Status stopped = handle_driver_crash(session_id, "held driver stopped after its wall decision changed");
            if (!stopped.is_ok()) return stopped;
        }
        return Status::refused("held driver for session " + session_id +
                               " was started under a different wall decision; stopped, not adopted");
    }
    SessionSnapshot next = rt.snap;
    if (state.continuation) DriverContinuation::copy_live_fields(next, state.continuation->transient);
    next.driver_alive = true;
    next.last_exit_status.reset();
    next.durable_live = true;
    next.driver_down = false;
    (void)apply_credits_book_if_idle(next, now_ms);
    Status ps = persist_session(next);
    if (!ps.is_ok()) {
        if (state.held_process && !*state.held_process) *state.held_process = std::move(adopted);
        return ps;
    }
    rt.snap = std::move(next);
    rt.started_key = state.launch_key;
    rt.proc = std::move(adopted);
    if (state.continuation) {
        state.continuation->install(rt);
        configure_adapter_context(rt);
    }
    rt.closing_since_ms.reset();
    rt.closing_polls = 0;
    return Status::ok();
}

std::int64_t DriverSessionManager::driver_pid(const std::string& session_id) const {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end() || !it->second.proc) return -1;
    return it->second.proc->pid();
}

Status DriverSessionManager::create_or_update_session(const SessionConfig& cfg) {
    if (cfg.session_id.empty() || cfg.ai_name.empty()) {
        return Status::refused("session_id and ai_name must not be empty");
    }
    auto it = sessions_.find(cfg.session_id);
    if (it == sessions_.end()) {
        Runtime rt;
        rt.snap.global_id = server_guid_ + "." + cfg.session_id;
        rt.snap.config = cfg;
        rt.adapter = std::make_unique<HarnessAdapter>(cfg.harness);
        configure_adapter_context(rt);
        Status ps = persist_session(rt.snap);
        if (!ps.is_ok()) return ps;
        if (!cfg.binary.empty()) {
            updater_.use(std::string(harness_name(cfg.harness)), cfg.binary);
        }
        sessions_.emplace(cfg.session_id, std::move(rt));
        return Status::ok();
    }
    Runtime& live = it->second;
    const bool restart = live.snap.driver_alive && live.proc != nullptr && launch_key(cfg) != live.started_key;
    if (restart && live.snap.open_turn != 0) {
        // A wall input changed under a running turn: restarting would cut it, so the update waits for the turn.
        return Status::conflict("session " + cfg.session_id +
                                " has an open turn: a change to what its wall depends on is refused until it ends");
    }
    // Stop the old driver first, under its old config (reset_dead_driver rebuilds the adapter from it).
    if (restart) stop_for_wall_change(live);
    if (it->second.snap.config.account != cfg.account ||
        it->second.snap.config.account_home != cfg.account_home) {
        if (it->second.snap.config.account != cfg.account) {
            it->second.snap.credits.account_changed();
            if (live.snap.meter) live.snap.meter->quota.clear();
        }
        if (it->second.snap.sign_in_held) {
            it->second.snap.sign_in_held = false;
            if (!it->second.snap.credits.out()) {
                it->second.snap.driver_down = false;
            }
        }
    }
    if (live.snap.config.harness != cfg.harness) {
        // A queued native command must never become a model prompt on another harness.
        drop_waiting_goals(live.snap);
        live.snap.pending_goal_clear = false;
        if (native_goal(cfg.harness) && live.snap.goal_next_ms) {
            live.snap.goal.clear();
            live.snap.goal_next_ms = 0;
        }
    }
    if (it->second.snap.config.harness != cfg.harness || !it->second.adapter) {
        it->second.adapter = std::make_unique<HarnessAdapter>(cfg.harness);
    }
    it->second.snap.config = cfg;
    configure_adapter_context(it->second);
    if (!cfg.binary.empty()) {
        updater_.use(std::string(harness_name(cfg.harness)), cfg.binary);
    }
    Status ps = persist_session(it->second.snap);
    if (!ps.is_ok()) return ps;
    // The driver that ran under the old decision is gone; its replacement starts through the gates, or not at all.
    if (restart) return start_driver(cfg.session_id);
    return Status::ok();
}

Status DriverSessionManager::switch_account_by_person(const std::string& session_id, const std::string& account,
                                                      std::uint64_t now_ms) {
    if (closed_) return Status::refused("driver manager is closed");
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    const auto& s = rt.snap;
    if (account.empty() || !account_switch_authority_) return Status::refused("account switch unavailable");
    const auto binding = account_switch_authority_(s.config, account);
    if (!binding) return Status::refused("account unavailable for this session");
    if (s.config.account == account) return Status::ok();
    if (rt.closing_since_ms || rt.restart_pending) return Status::refused("driver is stopping");

    // v1 Drivers::accountSwitched skips a session that has never had a supervisor. An existing
    // turn, queue or continuation already gives the AI work, even if a new driver needs to start.
    const bool resume = binding->present && (s.driver_alive || s.next_turn > 1) && !s.stopped_by_person &&
                        s.open_turn == 0 && s.queue.empty() && !s.wake_pending && !s.growing_continuing;
    SessionConfig cfg = s.config;
    cfg.account = account;
    cfg.account_home = binding->account_home;
    cfg.account_has_fallback = binding->account_has_fallback;
    Status updated = create_or_update_session(cfg);
    if (!updated.is_ok() || !resume || s.driver_down || s.sign_in_held) return updated;
    if (apply_credits_book_if_idle(rt.snap, now_ms)) return persist_session(s);
    return send_automated_wake(session_id, "Switched to another account. Please continue", now_ms);
}

const SessionSnapshot* DriverSessionManager::session(const std::string& session_id) const {
    auto it = sessions_.find(session_id);
    return it == sessions_.end() ? nullptr : &it->second.snap;
}

const HarnessAdapter* DriverSessionManager::adapter(const std::string& session_id) const {
    auto it = sessions_.find(session_id);
    return it == sessions_.end() ? nullptr : it->second.adapter.get();
}

std::vector<std::string> DriverSessionManager::session_ids() const {
    std::vector<std::string> out;
    out.reserve(sessions_.size());
    for (const auto& [id, _] : sessions_) out.push_back(id);
    return out;
}

std::string DriverSessionManager::next_session_id(const std::string& after) const {
    if (sessions_.empty()) return {};
    const auto next = sessions_.upper_bound(after);
    return next == sessions_.end() ? sessions_.begin()->first : next->first;
}

Status DriverSessionManager::load_instructions_and_room(const std::string& session_id,
                                                        const CommittedInstructionsRequest& req,
                                                        const GitRunner& git, const RealpathFn& realpath_fn) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;

    CommittedInstructionsResult res;
    Status rs = read_committed_instructions(req, res, git, realpath_fn);
    if (!rs.is_ok()) return rs;

    std::string memory_md;
    if (!rt.snap.config.memory_dir.empty() && !server_home_.empty()) {
        Status ms = read_memory_markdown(rt.snap.config.memory_dir, server_home_, rt.snap.config.keep_out, memory_md);
        if (!ms.is_ok()) return ms;
    }

    rt.startup_context = compose_startup_context(rt.snap.config.harness, res.prompt_text, memory_md,
                                                 rt.snap.config.project_dir,
                                                 rt.snap.config.include_project_tools,
                                                 rt.snap.config.native_bus_sender);
    rt.snap.instructions_commit_sha = res.commit_sha;
    rt.snap.instructions_sha256 = res.sha256_hex;
    rt.snap.loaded_from_dirty_tree = false;

    if (rt.snap.config.harness == Harness::Antigravity && !rt.snap.config.account_home.empty()) {
        AntigravityRoomConfig room;
        room.home_dir = rt.snap.config.account_home;
        room.project_dir = rt.snap.config.project_dir;
        room.instructions = rt.startup_context;
        room.include_project_tools = rt.snap.config.include_project_tools;
        Status ws = write_antigravity_room(room);
        if (!ws.is_ok()) return ws;
    } else if (rt.snap.config.harness == Harness::Muse && !rt.snap.config.account_home.empty()) {
        Status ws = write_muse_room(rt.snap.config.account_home, rt.snap.config.include_project_tools);
        if (!ws.is_ok()) return ws;
    }
    return persist_session(rt.snap);
}

#if !defined(NEXUS_DRIVERS_MOCK_HARNESS)
#define NEXUS_DRIVERS_MOCK_HARNESS 0
#endif

bool DriverSessionManager::mock_harness_allowed_in_build() noexcept { return NEXUS_DRIVERS_MOCK_HARNESS != 0; }

Status DriverSessionManager::start_driver(const std::string& session_id, std::vector<int> preserve_fds,
                                          std::optional<int> dial_fd) {
    if (closed_) return Status::refused("driver manager is closed and no wall is set");
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (!reap_failed_codex_boot(rt)) return Status::refused("Codex driver is still stopping. Retry after it exits.");
    const bool admin = seat_is_admin(rt.snap.config.ai_name);
    const auto decision = launch_key(rt.snap.config, admin);
    if (rt.snap.driver_alive && rt.proc != nullptr) {
        if (decision == rt.started_key) return Status::ok();
        // Running under a decision that no longer holds (the authority demoted its AI, say): stop it, start again.
        stop_for_wall_change(rt);
    }

    // A Mock driver is never walled (it speaks the driver protocol itself, with no vendor CLI to wrap), and the host
    // may be the real OS host, so a non-admin Mock session would exec config.binary with the seat's full reach.
    // The admin seat is unwalled anyway; anyone else gets Mock only in a test build of this library, decided by a
    // compile flag the test targets choose, never by anything the session's config or store record carries.
    if (rt.snap.config.harness == Harness::Mock && !admin && !mock_harness_allowed_in_build()) {
        return Status::refused("mock harness refused for non-admin session " + session_id +
                               ": a Mock driver runs unwalled, so outside a test build only the admin seat may start one");
    }
    // Fail closed: a non-admin driver runs walled or not at all. With no wall wrapper set (the engine sets it at open
    // and clears it first thing in close()), refuse before anything is written or spawned. The admin seat runs as
    // the human by design and needs none.
    if (!admin && rt.snap.config.harness != Harness::Mock && !wall_wrapper_) {
        return Status::refused("driver refused for non-admin session " + session_id +
                               ": no wall is set (the engine is not open, or is closing), and a non-admin driver "
                               "never runs unwalled");
    }

    HarnessLaunchOptions lopts;
    lopts.harness = rt.snap.config.harness;
    lopts.binary = rt.snap.config.binary;
    lopts.account_home = rt.snap.config.account_home;
    lopts.resume_session = rt.snap.vendor_session_id;
    lopts.model = rt.snap.config.model;
    lopts.effort = rt.snap.config.effort;
    lopts.include_project_tools = rt.snap.config.include_project_tools;
    lopts.max_subagents = rt.snap.config.max_subagents;
    lopts.wall.admin = admin;
    lopts.wall.limited = rt.snap.config.limited;
    lopts.wall.cwd = rt.snap.config.project_dir;
    lopts.wall.memory_dir = rt.snap.config.memory_dir;
    lopts.wall.read_dirs = rt.snap.config.read_dirs;
    lopts.wall.keep_out = rt.snap.config.keep_out;
    lopts.wall.deny_write = rt.snap.config.deny_write;
    if (rt.snap.config.net_tcp.has_value()) lopts.wall.net_tcp = *rt.snap.config.net_tcp;
    if (dial_fd.has_value()) {
        // The caller owns the dial fd: it joins the kept fds before the wall's own (which WallFdCloser closes).
        lopts.wall.dial_fd = dial_fd;
        if (std::find(preserve_fds.begin(), preserve_fds.end(), *dial_fd) == preserve_fds.end()) {
            preserve_fds.push_back(*dial_fd);
        }
    }

    if (rt.snap.config.harness == Harness::Muse && !rt.snap.config.account_home.empty()) {
        Status mws = write_muse_room(rt.snap.config.account_home, rt.snap.config.include_project_tools);
        if (!mws.is_ok()) return mws;
        if (!rt.snap.vendor_session_id.empty()) {
            (void)settle_muse_session_subagents(rt.snap.config.account_home, rt.snap.vendor_session_id);
        }
    }
    HarnessLaunchSpec spec;
    Status ls = build_launch_spec(lopts, spec);
    if (!ls.is_ok()) return ls;
    const std::size_t wall_fd_start = preserve_fds.size();
    struct WallFdCloser {
        const std::vector<int>& fds;
        std::size_t start;
        ~WallFdCloser() {
#if !defined(_WIN32)
            for (std::size_t i = start; i < fds.size(); ++i) {
                if (fds[i] >= 3) ::close(fds[i]);
            }
#endif
        }
    } wall_fd_closer{preserve_fds, wall_fd_start};

    // A non-admin Mock session reaches here only in a test build (refused above otherwise); any other non-admin
    // session has a wall wrapper (refused above otherwise).
    if (!admin && rt.snap.config.harness != Harness::Mock) {
        Status ws = wall_wrapper_(rt.snap.config, lopts, spec.argv, preserve_fds);
        if (!ws.is_ok()) return ws;
    }

    // EndedWork.tla StartDriver: commit durable_live BEFORE spawning the child process!
    rt.snap.durable_live = true;
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) return ps;

    std::unique_ptr<ProcessHandle> proc;
    rt.catalog_generation = ModelCatalogStore::generation(store_, rt.snap.config.harness);
    rt.catalog_reply_id = 0;
    rt.catalog_listing = false;
    Status sp = host_.spawn(spec, preserve_fds, proc);
    if (!sp.is_ok()) {
        rt.snap.durable_live = false;
        (void)persist_session(rt.snap);
        return sp;
    }

    rt.proc = std::move(proc);
    rt.started_key = decision;
    rt.closing_since_ms.reset();
    rt.closing_polls = 0;
    rt.snap.driver_alive = true;
    rt.snap.driver_down = false;

    rt.codex_boot = Runtime::CodexBoot::Ready;
    if (rt.snap.config.harness == Harness::Codex) {
        rt.codex_boot = Runtime::CodexBoot::Initialize;
        rt.codex_boot_started_ms.reset();
        rt.codex_boot_req_id = rt.next_req_id++;
        Status ws = rt.proc->write_line(rt.adapter->encode_initialize(rt.codex_boot_req_id, rt.startup_context));
        if (!ws.is_ok()) return fail_codex_boot(rt, "Could not send Codex initialize. Restart the driver to retry.");
        return Status::ok();
    }
    if (rt.snap.config.harness != Harness::Mock) {
        const std::string init_msg = rt.adapter->encode_initialize(rt.next_req_id++, rt.startup_context);
        if (rt.snap.config.harness == Harness::Claude) rt.catalog_reply_id = rt.next_req_id - 1;
        if (!init_msg.empty()) {
            Status ws = rt.proc->write_line(init_msg);
            if (!ws.is_ok()) return ws;
            if (rt.snap.config.harness == Harness::Muse) {
                rt.adapter->muse_written(HarnessAdapter::MuseCall::Initialize, rt.next_req_id - 1, init_msg);
                return Status::ok(); // wait for initialize before opening a session
            }
        }
        const std::string open_msg = rt.adapter->encode_session_open(
            rt.next_req_id++, rt.snap.config.project_dir, rt.snap.vendor_session_id,
            rt.snap.config.include_project_tools, rt.snap.config.model, rt.snap.config.effort);
        if (!open_msg.empty()) {
            if (rt.snap.config.harness == Harness::Antigravity || rt.snap.config.harness == Harness::Grok)
                rt.catalog_reply_id = rt.next_req_id - 1;
            Status ws = rt.proc->write_line(open_msg);
            if (!ws.is_ok()) return ws;
        }
    }
    return Status::ok();
}

bool DriverSessionManager::reap_failed_codex_boot(Runtime& rt) {
    if (!rt.codex_boot_reaping) return true;
    if (rt.proc && !rt.proc->poll_exit().exited) return false;
    rt.proc.reset();
    rt.codex_boot_reaping = false;
    return true;
}

Status DriverSessionManager::fail_codex_boot(Runtime& rt, std::string reason) {
    if (rt.proc) (void)rt.proc->terminate(true);
    reset_dead_driver(rt);
    // The POSIX handle destructor waits if a child has not been reaped. Keep that wait off the poll path.
    rt.codex_boot_reaping = rt.proc != nullptr;
    (void)reap_failed_codex_boot(rt);
    rt.snap.driver_down = true;
    rt.snap.last_turn_errored = true;
    rt.snap.last_error_code = "codex_startup";
    rt.snap.last_error_message = reason;
    Status ps = persist_session(rt.snap);
    return ps.is_ok() ? Status::failed(std::move(reason)) : ps;
}

void DriverSessionManager::request_catalog(Runtime& rt, std::uint64_t now_ms) {
    const auto& cfg = rt.snap.config;
    // Only named accounts have a stable owner for a separate model/list request.
    if (cfg.account.empty() || !rt.proc || rt.closing_since_ms) return;
    std::optional<HarnessCatalog> cached;
    if (!ModelCatalogStore::load(store_, cfg.harness, cfg.account, cached).is_ok()) return;
    if (cached) rt.adapter->apply_catalog_for_agents(*cached);
    if (ModelCatalogStore::generation(store_, cfg.harness) != rt.catalog_generation ||
        (!ModelCatalogStore::needs_refresh(cached, now_ms) && cached->generation == rt.catalog_generation)) return;
    const auto id = rt.next_req_id++;
    try {
        if (rt.proc->write_line(rt.adapter->encode_catalog_query(id)).is_ok()) {
            rt.catalog_reply_id = id;
            rt.catalog_listing = true;
        }
    } catch (...) {
        // Optional discovery must never prevent a queued prompt from opening.
    }
}

bool DriverSessionManager::read_catalog_reply(Runtime& rt, std::string_view line, std::uint64_t now_ms) {
    if (!rt.catalog_reply_id) return false;
    const auto& cfg = rt.snap.config;
    JsonValue doc;
    if (!parse_json(line, doc, 64u << 20).is_ok() || doc.get("method")) return false;
    const auto* result = doc.get("result");
    if (cfg.harness == Harness::Claude) {
        const auto* response = doc.get("response");
        if (doc.get_str("type") != "control_response" || !response ||
            response->get_str("request_id") != "init-" + std::to_string(rt.catalog_reply_id)) return false;
        result = response->get("response");
    } else if (doc.get_u64("id") != rt.catalog_reply_id) {
        return false;
    }
    rt.catalog_reply_id = 0;
    const bool listing = std::exchange(rt.catalog_listing, false);
    if (!result || doc.get("error")) return listing;
    if (cfg.harness == Harness::Muse && !listing && !result->get("models")) {
        request_catalog(rt, now_ms);
        return false;
    }
    const auto discover = [&](HarnessCatalog& cat) {
        if (cfg.harness == Harness::Claude) return parse_claude_catalog(*result, now_ms, cat);
        if (cfg.harness == Harness::Codex) return parse_codex_catalog(*result, now_ms, cat);
        if (cfg.harness == Harness::Muse) return parse_muse_catalog(*result, now_ms, cat);
        return parse_acp_catalog(cfg.harness, *result, now_ms, cat);
    };
    std::optional<HarnessCatalog> catalog;
    (void)ModelCatalogStore::refresh(store_, cfg.harness, cfg.account, rt.catalog_generation,
                                     now_ms, discover, catalog);
    if (catalog) rt.adapter->apply_catalog_for_agents(*catalog);
    return listing; // regular session replies still belong to the adapter
}

Status DriverSessionManager::advance_codex_boot(Runtime& rt, std::string_view line, std::uint64_t now_ms) {
    if (rt.closing_since_ms) return Status::ok();
    JsonValue doc;
    if (!parse_json(line, doc, 64u << 20).is_ok()) return Status::ok();
    if (doc.get_str("method") == "mcpServer/startupStatus/updated") {
        std::vector<proto::DriverMessage> events;
        (void)rt.adapter->feed_vendor_line(line, 0, events, now_ms);
        for (const auto& event : events) {
            if (const auto* error = std::get_if<proto::Error>(&event)) {
                auto notice = scrub_text(toolbox_notice(rt.snap.config.ai_name, error->cause));
                rt.snap.transcript.push_back({SessionSnapshot::TranscriptItem::Kind::Notice, 0, notice});
                return fail_codex_boot(rt, std::move(notice));
            }
        }
    }
    if (doc.get("method") || doc.get_u64("id") != rt.codex_boot_req_id) return Status::ok();
    const auto* result = doc.get("result");
    const bool initializing = rt.codex_boot == Runtime::CodexBoot::Initialize;
    if (doc.get("error") || !result || !result->is_object()) {
        return fail_codex_boot(rt, initializing
            ? "Codex initialize failed. Restart the driver to retry."
            : "Codex thread open failed. Restart the driver to retry.");
    }
    if (initializing) {
        Status ws = rt.proc->write_line(rt.adapter->encode_initialized());
        if (!ws.is_ok()) return fail_codex_boot(rt, "Could not send Codex initialized. Restart the driver to retry.");
        rt.codex_boot = Runtime::CodexBoot::OpenThread;
        rt.codex_boot_started_ms = now_ms;
        rt.codex_boot_req_id = rt.next_req_id++;
        ws = rt.proc->write_line(rt.adapter->encode_session_open(
            rt.codex_boot_req_id, rt.snap.config.project_dir, rt.snap.vendor_session_id,
            rt.snap.config.include_project_tools, rt.snap.config.model, rt.snap.config.effort));
        if (!ws.is_ok()) return fail_codex_boot(rt, "Could not open a Codex thread. Restart the driver to retry.");
        return Status::ok();
    }
    const auto* thread = result->get("thread");
    const auto id = thread ? thread->get_str("id").value_or("") : "";
    if (id.empty() || (!rt.snap.vendor_session_id.empty() && id != rt.snap.vendor_session_id)) {
        return fail_codex_boot(rt, "Codex returned an invalid thread ID. Restart the driver to retry.");
    }
    auto previous_id = std::exchange(rt.snap.vendor_session_id, id);
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) {
        rt.snap.vendor_session_id = std::move(previous_id);
        (void)fail_codex_boot(rt, "Could not save the Codex thread. Restart the driver to retry.");
        return ps;
    }
    rt.adapter->bind_codex_thread(rt.snap.vendor_session_id);
    rt.codex_boot = Runtime::CodexBoot::Ready;
    request_catalog(rt, now_ms);
    return Status::ok();
}

std::string DriverSessionManager::turn_prompt(const Runtime& rt, std::string_view prompt) const {
    std::string full_prompt;
    if (rt.snap.return_owed > 0) {
        const std::string repeat = rt.snap.return_sent_count > 0 ? " (possibly repeated)" : "";
        full_prompt += "[" + rt.snap.last_return_notice + repeat + "]\n\n";
    }
    full_prompt += prompt;
    return full_prompt;
}

std::string DriverSessionManager::turn_line(const Runtime& rt, const std::string& full_prompt, std::uint64_t turn,
                                            std::uint64_t p0_req_id, bool is_wake, bool is_peer) const {
    const std::string history = compact_history(rt.snap, is_peer);
    if (rt.snap.config.harness == Harness::Mock) {
        return proto::encode_server_message(proto::Send{turn, history + full_prompt, is_wake, false, is_peer});
    }
    return rt.adapter->encode_turn_start(p0_req_id, turn, rt.snap.vendor_session_id, full_prompt,
                                         rt.snap.config.model, rt.snap.config.effort, history);
}

bool DriverSessionManager::queued_prompt_fits(const Runtime& rt, std::string_view prompt, bool is_peer) const {
    // The line its queued open would write, with the widest turn and request ids and the RETURNED notice owed
    // now (with its "possibly repeated"): only a notice owed after this, or a pasted image that changes, can
    // make the open's own line larger.
    std::string full_prompt;
    if (rt.snap.return_owed > 0) full_prompt += "[" + rt.snap.last_return_notice + " (possibly repeated)]\n\n";
    full_prompt += prompt;
    const std::string line = turn_line(rt, full_prompt, proto::kMaxTurn, proto::kMaxInteger, false, is_peer);
    return line.size() <= max_write_line_bytes(rt.snap.config.harness);
}

Status DriverSessionManager::open_turn_internal(Runtime& rt, std::string prompt, bool is_wake,
                                                std::uint64_t now_ms, std::uint64_t* turn_out,
                                                bool is_peer, bool is_goal) {
    (void)now_ms;
    if (rt.snap.open_turn != 0 && !faults_.allow_overlapping_turns) {
        return Status::conflict("OneTurn invariant: session already has open turn " +
                                std::to_string(rt.snap.open_turn));
    }
    if (rt.closing_since_ms) return Status::refused("driver is closing; retry after it exits");
    if (rt.snap.driver_down || rt.snap.sign_in_held) {
        return Status::refused("cannot open turn while driver is down or held for sign-in");
    }
    // start_driver also re-decides a live driver: one started under a decision that no longer holds is restarted.
    if (!rt.snap.driver_alive || rt.proc == nullptr || launch_key(rt.snap.config) != rt.started_key) {
        Status ss = start_driver(rt.snap.config.session_id);
        if (!ss.is_ok()) return ss;
    }

    if (rt.codex_boot != Runtime::CodexBoot::Ready || rt.adapter->muse_opening()) {
        std::string scrubbed = scrub_text(prompt);
        if (!queued_prompt_fits(rt, scrubbed, is_peer)) return Status::refused(std::string(kPromptLineTooLarge));
        rt.snap.queue.push_back(SessionSnapshot::QueuedPrompt{std::move(scrubbed), is_peer, is_wake, is_goal});
        if (turn_out) *turn_out = 0;
        Status ps = persist_session(rt.snap);
        if (!ps.is_ok()) rt.snap.queue.pop_back();
        return ps;
    }

    const bool command = is_goal && native_goal(rt.snap.config.harness);
    const std::string full_prompt = command ? prompt : turn_prompt(rt, prompt);
    const std::uint64_t turn = rt.snap.next_turn;
    const std::uint64_t p0_req_id = (rt.snap.config.harness == Harness::Mock) ? 0ULL : rt.next_req_id;
    const std::string line = command
        ? rt.adapter->encode_turn_start(p0_req_id, turn, rt.snap.vendor_session_id, full_prompt,
                                        rt.snap.config.model, rt.snap.config.effort, {})
        : turn_line(rt, full_prompt, turn, p0_req_id, is_wake, is_peer);
    if (line.size() > max_write_line_bytes(rt.snap.config.harness)) {
        return Status::refused(std::string(kPromptLineTooLarge));
    }

    // Narrow O(1) rollback snapshot (never copies transcript vector) + adapter turn-context snapshot.
    const auto compacted_at = rt.snap.compacted_at_ms;
    const bool prev_return_carried = rt.snap.return_carried;
    const auto prev_return_sent_count = rt.snap.return_sent_count;
    const std::uint64_t prev_next_turn = rt.snap.next_turn;
    const std::uint64_t prev_open_turn = rt.snap.open_turn;
    const bool prev_open_turn_is_peer = rt.snap.open_turn_is_peer;
    const bool prev_open_turn_is_wake = rt.snap.open_turn_is_wake;
    const bool prev_turn_errored = rt.snap.turn_errored;
    const bool prev_last_turn_errored = rt.snap.last_turn_errored;
    const auto prev_last_exit_status = rt.snap.last_exit_status;
    const bool prev_turn_answered = rt.snap.turn_answered;
    const bool prev_growing_continuing = rt.snap.growing_continuing;
    const bool prev_concurrent_steer_sent = rt.snap.concurrent_steer_sent;
    const bool prev_mcp_wait_active = rt.snap.mcp_wait_active;
    const std::string prev_mcp_wait_nonce = rt.snap.mcp_wait_nonce;
    const std::string prev_mcp_wait_tool = rt.snap.mcp_wait_tool;
    const bool prev_wake_pending = rt.snap.wake_pending;
    const std::size_t prev_transcript_size = rt.snap.transcript.size();
    const std::uint64_t prev_req_id = rt.next_req_id;
    const HarnessAdapter::TurnContextSnapshot prev_adapter_ctx = rt.adapter->snapshot_turn_context();
    // The previous turn's steer lists (Done keeps delivered and refused between turns) are moved aside, not
    // copied, and moved back on rollback.
    std::deque<SessionSnapshot::PendingSteer> prev_pending_steers = std::move(rt.snap.pending_steers);
    std::vector<std::uint64_t> prev_in_flight_steers = std::move(rt.snap.in_flight_steers);
    std::vector<std::uint64_t> prev_delivered_steers = std::move(rt.snap.delivered_steers);
    std::vector<std::uint64_t> prev_refused_steers = std::move(rt.snap.refused_steers);
    std::string prev_last_error_code = std::move(rt.snap.last_error_code);
    std::string prev_last_error_message = std::move(rt.snap.last_error_message);

    auto restore_in_memory = [&]() {
        rt.snap.compacted_at_ms = compacted_at;
        rt.snap.return_carried = prev_return_carried;
        rt.snap.return_sent_count = prev_return_sent_count;
        rt.snap.next_turn = prev_next_turn;
        rt.snap.open_turn = prev_open_turn;
        rt.snap.open_turn_is_peer = prev_open_turn_is_peer;
        rt.snap.open_turn_is_wake = prev_open_turn_is_wake;
        rt.snap.turn_errored = prev_turn_errored;
        rt.snap.last_turn_errored = prev_last_turn_errored;
        rt.snap.last_error_code = std::move(prev_last_error_code);
        rt.snap.last_error_message = std::move(prev_last_error_message);
        rt.snap.last_exit_status = prev_last_exit_status;
        rt.snap.turn_answered = prev_turn_answered;
        rt.snap.growing_continuing = prev_growing_continuing;
        rt.snap.concurrent_steer_sent = prev_concurrent_steer_sent;
        rt.snap.mcp_wait_active = prev_mcp_wait_active;
        rt.snap.mcp_wait_nonce = prev_mcp_wait_nonce;
        rt.snap.mcp_wait_tool = prev_mcp_wait_tool;
        rt.snap.wake_pending = prev_wake_pending;
        rt.snap.transcript.resize(prev_transcript_size);
        rt.next_req_id = prev_req_id;
        rt.adapter->restore_turn_context(prev_adapter_ctx);
        rt.snap.pending_steers = std::move(prev_pending_steers);
        rt.snap.in_flight_steers = std::move(prev_in_flight_steers);
        rt.snap.delivered_steers = std::move(prev_delivered_steers);
        rt.snap.refused_steers = std::move(prev_refused_steers);
    };

    if (!command && rt.snap.return_owed > 0) {
        rt.snap.return_carried = true;
        ++rt.snap.return_sent_count;
    }
    if (!command) rt.snap.compacted_at_ms.reset();
    ++rt.snap.next_turn;
    if (rt.snap.config.harness != Harness::Mock) ++rt.next_req_id;
    rt.snap.open_turn = turn;
    rt.snap.open_turn_is_peer = is_peer;
    rt.snap.open_turn_is_wake = is_wake;
    rt.snap.turn_errored = false;
    rt.snap.last_turn_errored = false;
    rt.snap.last_error_code.clear();
    rt.snap.last_error_message.clear();
    rt.snap.last_exit_status.reset();
    rt.snap.turn_answered = false;
    flush_turn_redactor(rt);
    rt.turn_redactor = make_turn_redactor();
    rt.snap.growing_continuing = false;
    rt.snap.pending_steers.clear();
    rt.snap.in_flight_steers.clear();
    rt.snap.delivered_steers.clear();
    rt.snap.refused_steers.clear();
    rt.snap.concurrent_steer_sent = false;
    rt.snap.mcp_wait_active = false;
    rt.snap.mcp_wait_nonce.clear();
    rt.snap.mcp_wait_tool.clear();
    rt.adapter->set_ignore_manage_subagents_kill(faults_.ignore_manage_subagents_kill);
    rt.adapter->set_unbounded_queue_steers(faults_.unbounded_queue_steers);
    rt.adapter->begin_turn_context(p0_req_id, full_prompt, is_wake, is_peer, now_ms);
    if (!is_wake && !prompt.empty() && !(command && prompt == "/goal clear")) {
        rt.snap.transcript.push_back(
            SessionSnapshot::TranscriptItem{SessionSnapshot::TranscriptItem::Kind::UserPrompt, turn, scrub_text(prompt), is_peer});
    }
    if (is_wake) rt.snap.wake_pending = false;

    // The session record this open will store, built before the write: a record over the store's limit could
    // never be stored, so the open is refused before a byte reaches the driver (never sent, then rolled back).
    Bytes record = serialize_session(rt.snap);
    if (record.size() > store::kMaxValueBytes) {
        restore_in_memory();
        return Status::refused(std::string(kSessionRecordTooLarge));
    }

    // Write the turn to the driver BEFORE persisting open_turn to A2 Store:
    // - If write_line fails, restore_in_memory() leaves the store untouched (zero phantom open turn on restart).
    // - If write_line succeeds and persist_session fails, retry once then terminate & quarantine the driver
    //   (start_driver() already durably committed durable_live=true for EndedWork recovery on restart).
    Status ws = Status::ok();
    std::string uncertain_write;
    int write_site = __LINE__;
    try {
        if (rt.snap.config.harness == Harness::Grok) {
            const auto query = rt.adapter->encode_grok_billing();
            write_site = __LINE__ + 1;
            if (!query.empty()) (void)rt.proc->write_line(query);
        }
        write_site = __LINE__ + 1;
        ws = rt.proc->write_line(line);
    } catch (const std::runtime_error& error) {
        uncertain_write = driver_exception("std::runtime_error", scrub_text(error.what()), write_site);
    } catch (const std::exception& error) {
        uncertain_write = driver_exception("std::exception", scrub_text(error.what()), write_site);
    } catch (...) {
        uncertain_write = driver_exception("unknown", {}, write_site);
    }
    if (!uncertain_write.empty()) {
        // The frame may have reached the process. Consume the turn and stop that process so
        // it cannot answer this prompt after a new one has opened.
        rt.snap.driver_down = true;
        rt.snap.driver_alive = false;
        (void)rt.proc->terminate(true);
        rt.proc.reset();
        rt.snap.durable_live = false;
        proto::Error error;
        error.code = proto::ErrorCode::Harness;
        error.turn = turn;
        error.cause = uncertain_write;
        error.fix = "Delivery could not be confirmed. Check the transcript before retrying.";
        if (turn_out) *turn_out = turn;
        Status failed = apply_driver_message(rt, error, now_ms);
        if (!failed.is_ok()) failed = persist_session(rt.snap);
        return failed;
    }
    if (!ws.is_ok()) {
        restore_in_memory();
        return ws;
    }

    Status ps = persist_record(rt.snap.config.session_id, record);
    if (!ps.is_ok()) {
        ps = persist_record(rt.snap.config.session_id, std::move(record));  // retry once before quarantining
    }
    if (!ps.is_ok()) {
        restore_in_memory();
        rt.snap.driver_down = true;
        rt.snap.driver_alive = false;
        if (rt.proc) {
            (void)rt.proc->terminate(true);
            rt.proc.reset();
        }
        (void)persist_session(rt.snap);
        return Status::failed("turn sent to driver but persist failed twice, driver quarantined: " + ps.message());
    }

    rt.native_goal_turn = command ? turn : 0;
    if (!is_wake && !is_peer) rt.snap.credits.person_prompted();
    rt.adapter->muse_written(HarnessAdapter::MuseCall::Start, p0_req_id, line);
    if (turn_out) *turn_out = turn;
    return Status::ok();
}

// Codex operates on the thread, without opening a model turn. Keep the request ID
// and revision separate from the adapter's active turn and steer bookkeeping.
Status DriverSessionManager::write_codex_goal(Runtime& rt, std::string_view command) {
    if (rt.snap.vendor_session_id.empty() || !rt.proc) return Status::refused("No Codex thread.");
    rt.codex_goal.thread_id = rt.snap.vendor_session_id;
    auto request = rt.codex_goal.make_request(command);
    if (!request) return Status::refused("Invalid goal command.");
    const auto id = rt.next_req_id++;
    const auto line = JsonValue(JsonValue::Object{{"jsonrpc", "2.0"}, {"id", id}, {"method", request->first},
                                                   {"params", std::move(request->second)}}).dump();
    if (line.size() > max_write_line_bytes(Harness::Codex)) return Status::refused(std::string(kPromptLineTooLarge));
    auto saved = persist_session(rt.snap);
    if (!saved.is_ok()) return saved;
    try {
        auto sent = rt.proc->write_line(line);
        if (!sent.is_ok()) return sent;
    } catch (...) {
        return Status::failed("Codex goal delivery could not be confirmed.");
    }
    rt.goal_request = id;
    rt.goal_method = request->first;
    rt.goal_revision = rt.codex_goal.revision;
    return Status::ok();
}

Status DriverSessionManager::read_goal_report(Runtime& rt, std::string_view line, bool& consumed) {
    consumed = false;
    auto& s = rt.snap;
    const auto h = s.config.harness;
    if (!native_goal(h) || (!rt.goal_request && line.find("goal") == std::string_view::npos &&
                            line.find("local_command_output") == std::string_view::npos)) return Status::ok();
    JsonValue doc;
    if (!parse_json(line, doc).is_ok()) return Status::ok();
    const auto method = doc.get_str("method").value_or("");
    const auto* params = doc.get("params");
    std::optional<std::string> objective;
    if (h == Harness::Codex) {
        if (s.vendor_session_id.empty()) return Status::ok();
        rt.codex_goal.thread_id = s.vendor_session_id;
        bool changed = false;
        if (method.empty() && rt.goal_request && doc.get_u64("id") == rt.goal_request) {
            consumed = true;
            rt.goal_request = 0;
            const auto* result = doc.get("result");
            if (!result || doc.get("error") || !rt.codex_goal.on_answer(
                rt.goal_method, *result, rt.goal_revision, &changed).is_ok()) return Status::ok();
        } else if (params) {
            if (!rt.codex_goal.on_notification(method, *params, &changed).is_ok()) return Status::ok();
        }
        if (changed) objective = rt.codex_goal.active() ? rt.codex_goal.objective : "";
    } else if (h == Harness::Grok && method == "_x.ai/session_notification" && params) {
        const auto& id = rt.adapter->vendor_session_id();
        const auto* update = params->get("update");
        if (id.empty() || params->get_str("sessionId") != id || !update ||
            update->get_str("sessionUpdate") != "goal_updated") return Status::ok();
        const auto status = update->get_str("status");
        if (status == "cleared" || status == "complete") objective = "";
        if (status == "active" || status == "user_paused") {
            auto text = update->get_str("objective");
            if (text && !text->empty()) objective = *text;
        }
    } else if (h == Harness::Claude) {
        const auto type = doc.get_str("type");
        if (type == "active_goal" && doc.get("value") && doc.get("value")->is_null()) objective = "";
        if (type == "system" && doc.get_str("subtype") == "local_command_output" &&
            s.open_turn && rt.native_goal_turn == s.open_turn) {
            auto text = doc.get_str("content").value_or("");
            text.erase(0, text.find_first_not_of(" \r\n\t"));
            text.erase(text.find_last_not_of(" \r\n\t") + 1);
            if (text.rfind("Goal set: ", 0) == 0) objective = text.substr(10);
            if (text.rfind("Goal cleared", 0) == 0 || text == "No goal set") objective = "";
        }
    }
    if (!objective || s.stopped_by_person || s.pending_goal_clear) return Status::ok();
    auto previous = std::exchange(s.goal, scrub_text(*objective));
    const auto deadline = std::exchange(s.goal_next_ms, 0);
    auto saved = persist_session(s);
    if (!saved.is_ok()) {
        s.goal = std::move(previous);
        s.goal_next_ms = deadline;
    }
    return saved;
}

Status DriverSessionManager::goal_command(const std::string& session_id, std::string_view args,
                                          std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    auto& rt = it->second;
    auto& s = rt.snap;
    constexpr std::string_view spaces = " \t\r\n\f\v";
    args.remove_prefix(std::min(args.size(), args.find_first_not_of(spaces)));
    args = args.substr(0, args.find_last_not_of(spaces) + 1);
    if (args.empty()) {
        return append_mid_turn_notice(session_id, s.goal.empty()
            ? "No active goal. Use `/goal <text>` to send now and repeat every five minutes."
            : std::string("**Active goal**") + (s.goal_next_ms ? " · every five minutes" : "") + "\n\n" + s.goal);
    }
    const bool clear = args == "clear" || args == "off";
    if (native_goal(s.config.harness)) {
        if (clear && s.stopped_by_person) return Status::ok();
        return queue_goal(rt, clear ? "/goal clear" : "/goal " + scrub_text(args), now_ms, false);
    }
    if (!clear) return queue_goal(rt, scrub_text(args), now_ms, false);
    auto old = std::exchange(s.goal, {});
    auto deadline = std::exchange(s.goal_next_ms, 0);
    auto queue = s.queue;
    drop_waiting_goals(s);
    auto saved = persist_session(s);
    if (!saved.is_ok()) {
        s.goal = std::move(old);
        s.goal_next_ms = deadline;
        s.queue = std::move(queue);
    }
    return saved;
}

Status DriverSessionManager::check_goal_reminder(const std::string& session_id, std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    auto& rt = it->second;
    auto& s = rt.snap;
    if (!s.goal_next_ms || now_ms < s.goal_next_ms || s.goal.empty() || s.stopped_by_person ||
        native_goal(s.config.harness)) return Status::ok();
    const bool duplicate = std::any_of(s.queue.begin(), s.queue.end(),
        [&](const auto& q) { return q.text == s.goal; });
    if (!duplicate && !rt.closing_since_ms && !rt.restart_pending && !s.driver_down && !s.sign_in_held &&
        (!s.credits.out() || account_has_fallback_credits(s.config.harness, s.config.account_has_fallback)) &&
        s.credits.can_auto_send(now_ms, s.config.harness, s.config.account_has_fallback)) {
        return queue_goal(rt, s.goal, now_ms, true);
    }
    const auto before = std::exchange(s.goal_next_ms, next_goal_time(now_ms));
    auto saved = persist_session(s);
    if (!saved.is_ok()) s.goal_next_ms = before;
    return saved;
}

Status DriverSessionManager::queue_goal(Runtime& rt, std::string text, std::uint64_t now_ms, bool reminder) {
    auto& s = rt.snap;
    if (text.empty() || !queued_prompt_fits(rt, text, false))
        return Status::refused(std::string(kPromptLineTooLarge));
    if (rt.restart_pending || s.sign_in_held || s.driver_down)
        return Status::refused("Cannot set a goal while the driver is unavailable.");
    const bool native = native_goal(s.config.harness);
    const auto old_goal = s.goal;
    const auto old_deadline = s.goal_next_ms;
    const bool stopped = s.stopped_by_person;
    auto old_queue = s.queue;
    if (!native) {
        drop_waiting_goals(s);
        s.goal = text;
        s.goal_next_ms = next_goal_time(now_ms);
    }
    SessionSnapshot::QueuedPrompt item{std::move(text), false, false, true};
    if (stopped) s.queue.push_front(std::move(item));
    else s.queue.push_back(std::move(item));
    s.stopped_by_person = false;
    // The objective, deadline and waiting send must be durable before starting a process.
    auto saved = persist_session(s);
    if (saved.is_ok()) {
        const auto next = s.next_turn;
        auto sent = drain_queue_internal(rt, now_ms);
        if (sent.is_ok() || s.next_turn != next) return sent;
        s.queue = std::move(old_queue);
        s.stopped_by_person = stopped;
        s.goal = old_goal;
        if (!reminder) s.goal_next_ms = old_deadline;
        auto restored = persist_session(s);
        return restored.is_ok() ? sent : restored;
    }
    s.goal = old_goal;
    s.goal_next_ms = old_deadline;
    s.queue = std::move(old_queue);
    s.stopped_by_person = stopped;
    return saved;
}

Status DriverSessionManager::drain_queue_internal(Runtime& rt, std::uint64_t now_ms,
                                                  std::uint64_t* turn_out) {
    if (now_ms > 0) last_now_ms_ = now_ms;
    const std::uint64_t effective_now = (now_ms > 0) ? now_ms : last_now_ms_;
    // The queue's oldest prompt leaves it before the open, so the open persists the queue without it. An open that
    // fails (a write, a driver down) puts it back at the front, as it was, so a queued prompt is never lost; it is
    // tried again at the next event. A prompt whose line is over the cap can never be sent: it leaves the queue
    // with a notice the person sees, and the next one is tried, so it never holds up the prompts behind it.
    while (true) {
        if (rt.closing_since_ms || rt.restart_pending || rt.snap.queue.empty() || rt.snap.open_turn != 0 ||
            rt.snap.driver_down || rt.snap.sign_in_held || !stop_rule::opensByItself(rt.snap.stopped_by_person)) {
            return Status::ok();
        }
        const SessionSnapshot::QueuedPrompt& front = rt.snap.queue.front();
        const bool has_fallback =
            account_has_fallback_credits(rt.snap.config.harness, rt.snap.config.account_has_fallback);
        if (rt.snap.credits.out() && !has_fallback) {
            return Status::ok();
        }
        // Only automated/peer sends are gated by can_auto_send; a person's prompt is never blocked by it.
        if ((front.is_peer || front.is_wake || (front.is_goal && !native_goal(rt.snap.config.harness))) &&
            !rt.snap.credits.can_auto_send(effective_now, rt.snap.config.harness,
                                           rt.snap.config.account_has_fallback)) {
            return Status::ok();
        }
        if (rt.snap.config.harness == Harness::Codex || rt.snap.config.harness == Harness::Muse) {
            Status ss = start_driver(rt.snap.config.session_id);
            if (!ss.is_ok()) return ss;
            if (rt.codex_boot != Runtime::CodexBoot::Ready || rt.adapter->muse_opening()) return Status::ok();
        }
        if (rt.snap.pending_goal_clear && !front.is_peer && !front.is_wake) {
            if (rt.goal_request) return Status::ok();
            rt.snap.pending_goal_clear = false;
            auto clear = rt.snap.config.harness == Harness::Codex
                ? write_codex_goal(rt, "/goal clear")
                : open_turn_internal(rt, "/goal clear", false, effective_now, nullptr, false, true);
            if (!clear.is_ok()) {
                rt.snap.pending_goal_clear = true;
                (void)persist_session(rt.snap);
            }
            return clear;
        }
        if (front.is_goal && rt.snap.config.harness == Harness::Codex) {
            if (rt.goal_request) return Status::ok();
            auto queued = std::move(rt.snap.queue.front());
            rt.snap.queue.pop_front();
            auto sent = write_codex_goal(rt, queued.text);
            if (!sent.is_ok()) {
                rt.snap.queue.push_front(std::move(queued));
                (void)persist_session(rt.snap);
            }
            return sent;
        }
        // Pop in memory BEFORE open_turn_internal's single persist_session() so open_turn and the
        // popped queue commit atomically (zero duplicate-send crash window); restore on failure.
        SessionSnapshot::QueuedPrompt next_p = std::move(rt.snap.queue.front());
        rt.snap.queue.pop_front();
        const auto next_turn = rt.snap.next_turn;
        Status os =
            open_turn_internal(rt, next_p.text, next_p.is_wake, effective_now, turn_out, next_p.is_peer, next_p.is_goal);
        // A throw during the write consumes this turn even if its error cannot be stored.
        if (os.is_ok() || rt.snap.next_turn != next_turn) return os;
        if (os.message() == kPromptLineTooLarge || os.message() == kSessionRecordTooLarge) {
            const std::string why =
                os.message() == kPromptLineTooLarge
                    ? "with what goes with it, its line is over this harness's limit of " +
                          std::to_string(max_write_line_bytes(rt.snap.config.harness)) + " bytes"
                    : "the session's stored record would be over the store's limit of " +
                          std::to_string(store::kMaxValueBytes) + " bytes";
            rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
                SessionSnapshot::TranscriptItem::Kind::Notice, 0,
                "A queued prompt of " + std::to_string(next_p.text.size()) + " bytes was not sent: " + why +
                    ". It was taken out of the queue."});
            (void)persist_session(rt.snap);
            continue;
        }
        rt.snap.queue.push_front(std::move(next_p));
        (void)persist_session(rt.snap);  // the quarantine path persisted the queue without it
        return os;
    }
}

Status DriverSessionManager::submit_prompt(const std::string& session_id, std::string prompt,
                                           std::uint64_t* turn_out, bool is_peer, std::uint64_t now_ms) {
    if (!is_peer && prompt.empty()) return Status::refused("prompt is empty");
    if (now_ms > 0) last_now_ms_ = now_ms;
    const std::uint64_t effective_now = (now_ms > 0) ? now_ms : last_now_ms_;
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;

    // Stopped by the person (stop_rule.h): another AI's prompt waits in the queue, held, until the person prompts;
    // the person's prompt ends the stop and goes first, ahead of everything that waited (v1 #1272, #1295).
    const bool was_stopped = rt.snap.stopped_by_person;
    bool person_first = false;
    if (was_stopped || rt.snap.credits.awaits_person()) {
        if (is_peer) {
            std::string scrubbed = scrub_text(prompt);
            if (!queued_prompt_fits(rt, scrubbed, is_peer)) return Status::refused(std::string(kPromptLineTooLarge));
            rt.snap.queue.push_back(SessionSnapshot::QueuedPrompt{std::move(scrubbed), is_peer, false});
            if (turn_out) *turn_out = 0;
            Status ps = persist_session(rt.snap);
            if (!ps.is_ok()) rt.snap.queue.pop_back();
            return ps;
        }
        person_first = true;
        if (rt.closing_since_ms || (rt.snap.open_turn != 0 && !faults_.allow_overlapping_turns)) {
            // The stopped turn has not closed yet: the person's prompt is the next to open.
            std::string scrubbed = scrub_text(prompt);
            if (!queued_prompt_fits(rt, scrubbed, is_peer)) {
                rt.snap.stopped_by_person = was_stopped;
                return Status::refused(std::string(kPromptLineTooLarge));
            }
            rt.snap.stopped_by_person = false;
            rt.snap.queue.push_front(SessionSnapshot::QueuedPrompt{std::move(scrubbed), false, false});
            if (turn_out) *turn_out = 0;
            Status ps = persist_session(rt.snap);
            if (!ps.is_ok()) {
                rt.snap.queue.pop_front();
                rt.snap.stopped_by_person = was_stopped;
            }
            return ps;
        }
    }

    // With a turn open, the prompt goes behind the queue; one that could never be sent is refused now, before it
    // is queued. A failed persist takes it back out, so a prompt the caller is told failed is never sent later.
    if (rt.closing_since_ms || (rt.snap.open_turn != 0 && !faults_.allow_overlapping_turns)) {
        std::string scrubbed = scrub_text(prompt);
        if (!queued_prompt_fits(rt, scrubbed, is_peer)) return Status::refused(std::string(kPromptLineTooLarge));
        rt.snap.queue.push_back(SessionSnapshot::QueuedPrompt{std::move(scrubbed), is_peer, false});
        if (turn_out) *turn_out = 0;
        Status ps = persist_session(rt.snap);
        if (!ps.is_ok()) rt.snap.queue.pop_back();
        return ps;
    }
    // A person's own prompt wakes a down driver using the exact same holds and quota
    // checks as admin_start (sign_in_held, credits.out() without fallback even when
    // reset_at == 0, and zero_quota_window without fallback all refuse).
    bool cleared_down = false;
    if (!is_peer && rt.snap.driver_down) {
        AdminStartCheckInput chk;
        chk.is_requester_admin = true;
        chk.driver_down = rt.snap.driver_down;
        chk.sign_in_held = rt.snap.sign_in_held;
        chk.credits_out = rt.snap.credits.holds(0, account_has_fallback_credits(
                                                       rt.snap.config.harness,
                                                       rt.snap.config.account_has_fallback)) ||
                          rt.snap.credits.out();
        chk.reset_at_s = rt.snap.credits.reset_at();
        chk.harness = rt.snap.config.harness;
        chk.account_has_fallback = rt.snap.config.account_has_fallback;
        chk.model = rt.snap.config.model;
        if (rt.snap.meter.has_value()) chk.quota = rt.snap.meter->quota;

        Status cs = can_admin_start(chk);
        if (!cs.is_ok()) return cs;
        rt.snap.driver_down = false;
        cleared_down = true;
    }
    if ((!is_peer && rt.snap.pending_goal_clear) || (!rt.snap.queue.empty() &&
        (!person_first || rt.snap.config.harness == Harness::Codex || rt.snap.config.harness == Harness::Muse))) {
        // A Codex or Muse bootstrap may need to queue this prompt until the thread is ready. Put the
        // person who resumed a stopped session ahead of held work even across that wait.
        std::string scrubbed = scrub_text(prompt);
        if (!queued_prompt_fits(rt, scrubbed, is_peer)) {
            if (cleared_down) rt.snap.driver_down = true;
            return Status::refused(std::string(kPromptLineTooLarge));
        }
        SessionSnapshot::QueuedPrompt queued{std::move(scrubbed), is_peer, false};
        if (person_first) {
            rt.snap.stopped_by_person = false;
            rt.snap.queue.push_front(std::move(queued));
        } else {
            rt.snap.queue.push_back(std::move(queued));
        }
        if (turn_out) *turn_out = 0;
        Status ps = persist_session(rt.snap);
        if (!ps.is_ok()) {
            if (person_first) {
                rt.snap.queue.pop_front();
                rt.snap.stopped_by_person = was_stopped;
            } else {
                rt.snap.queue.pop_back();
            }
            if (cleared_down) rt.snap.driver_down = true;
            return ps;
        }
        // Queued, so accepted: the drain is this event's one try, and its failure leaves the prompts queued for
        // the next event, not refused.
        Status ds = drain_queue_internal(rt, effective_now);
        if (!ds.is_ok() && cleared_down) {
            rt.snap.driver_down = true;
        }
        return Status::ok();
    }
    const auto previous_turn = rt.snap.next_turn;
    if (person_first) rt.snap.stopped_by_person = false;
    Status os = open_turn_internal(rt, std::move(prompt), false, effective_now, turn_out, is_peer);
    if (person_first && !os.is_ok() && rt.snap.next_turn == previous_turn) {
        rt.snap.stopped_by_person = was_stopped;
        if (cleared_down) rt.snap.driver_down = true;
        const auto saved = persist_session(rt.snap);
        if (!saved.is_ok()) return saved;
    }
    if (!os.is_ok() && cleared_down) {
        rt.snap.driver_down = true;
    }
    return os;
}

Status DriverSessionManager::begin_mcp_wait(const std::string& session_id, std::string call_id,
                                            std::string tool_name) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    rt.snap.mcp_wait_active = true;
    rt.snap.mcp_wait_nonce = std::move(call_id);
    rt.snap.mcp_wait_tool = scrub_text(tool_name);
    rt.adapter->set_tools_used(true);
    return persist_session(rt.snap);
}

Status DriverSessionManager::finish_mcp_wait(const std::string& session_id, std::string_view call_id) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (call_id.empty() || rt.snap.mcp_wait_nonce == call_id) {
        rt.snap.mcp_wait_active = false;
        rt.snap.mcp_wait_nonce.clear();
        rt.snap.mcp_wait_tool.clear();
    }
    return persist_session(rt.snap);
}

void DriverSessionManager::sync_steer_tracking(Runtime& rt) {
    rt.snap.in_flight_steers.assign(rt.adapter->in_flight_steers().begin(), rt.adapter->in_flight_steers().end());
    rt.snap.delivered_steers = rt.adapter->delivered_steers();
    rt.snap.refused_steers.assign(rt.adapter->refused_steers().begin(), rt.adapter->refused_steers().end());
    rt.snap.concurrent_steer_sent = rt.adapter->concurrent_steer_sent();
}

Status DriverSessionManager::push_pending_steers(Runtime& rt, std::uint64_t now_ms) {
    if (rt.snap.open_turn == 0 || !rt.proc || rt.closing_since_ms) return Status::ok();
    const bool mcp_busy = rt.snap.mcp_wait_active || rt.adapter->has_active_mcp_call();
    if (rt.adapter->queues_steers() && !faults_.unbounded_queue_steers && mcp_busy) {
        rt.adapter->set_has_pending_steers(!rt.snap.pending_steers.empty());
        sync_steer_tracking(rt);
        return Status::ok();
    }
    bool snapshot_changed = false;
    while (!rt.snap.pending_steers.empty() && rt.adapter->can_dispatch_queued_steer(now_ms)) {
        const SessionSnapshot::PendingSteer& ps = rt.snap.pending_steers.front();
        const std::uint64_t steer_req_id = rt.next_req_id;
        std::string line;
        if (rt.snap.config.harness == Harness::Mock) {
            line = proto::encode_server_message(
                proto::Steer{rt.snap.open_turn, ps.steer_id, ps.text, false, ps.person});
        } else {
            line = rt.adapter->encode_steer(steer_req_id, rt.snap.open_turn, ps.steer_id,
                                            rt.snap.vendor_session_id, ps.text);
        }
        if (line.size() > max_write_line_bytes(rt.snap.config.harness)) {
            // Never sent: marked refused, with a notice the person sees, and the next steer is tried. Not an
            // error, so a poll's batch of driver output goes on being applied.
            const std::uint64_t refused_id = ps.steer_id;
            rt.adapter->forget_unsent_steer(refused_id);
            rt.adapter->mark_steer_refused(refused_id);
            rt.snap.pending_steers.pop_front();
            rt.adapter->set_has_pending_steers(!rt.snap.pending_steers.empty());
            rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
                SessionSnapshot::TranscriptItem::Kind::Notice, rt.snap.open_turn,
                "A steer was not sent: its line is over this harness's limit of " +
                    std::to_string(max_write_line_bytes(rt.snap.config.harness)) + " bytes."});
            snapshot_changed = true;
            continue;
        }

        // Until the adapter is ready the original prompts remain recoverable, even if
        // this turn finishes or the process exits. Claim them before external I/O.
        std::deque<SessionSnapshot::QueuedPrompt> original;
        if (ps.queued_count) {
            auto left = ps.queued_count;
            std::string claimed;
            original = std::move(rt.snap.queue);
            rt.snap.queue.clear();
            for (const auto& queued : original) {
                if (left && !queued.is_peer && !queued.is_wake && !queued.is_goal) {
                    if (left != ps.queued_count) claimed += "\n\n";
                    claimed += queued.text;
                    --left;
                } else rt.snap.queue.push_back(queued);
            }
            Status claim = (left || claimed != ps.text)
                ? Status::failed("person queue changed before take") : persist_session(rt.snap);
            if (!claim.is_ok()) {
                rt.snap.queue = std::move(original);
                rt.adapter->forget_unsent_steer(ps.steer_id);
                return claim;
            }
        }
        Status ws = rt.proc->write_line(line);
        if (!ws.is_ok()) {
            if (ps.queued_count) {
                rt.snap.queue = std::move(original);
                const auto restored = persist_session(rt.snap);
                if (!restored.is_ok()) ws = restored;
            }
            rt.adapter->forget_unsent_steer(ps.steer_id);
            rt.adapter->set_has_pending_steers(!rt.snap.pending_steers.empty());
            sync_steer_tracking(rt);
            return ws;
        }
        rt.adapter->muse_written(HarnessAdapter::MuseCall::Steer, steer_req_id, line,
                                 ps.steer_id, ps.text, ps.person);
        const std::uint64_t dispatched_id = ps.steer_id;
        const bool dispatched_person = ps.person;
        const bool took_queue = ps.queued_count != 0;
        auto taken = took_queue ? std::move(rt.snap.pending_steers.front().text) : std::string{};
        rt.snap.pending_steers.pop_front();
        if (rt.snap.config.harness != Harness::Mock) ++rt.next_req_id;
        rt.adapter->set_has_pending_steers(!rt.snap.pending_steers.empty());
        if (dispatched_person && (rt.snap.open_turn_is_peer || took_queue)) {
            // Keep the unfinished redaction suffix on the earlier side of the cut.
            const auto before = rt.snap.transcript.size();
            seal_growing_internal(rt, true);
            if (rt.turn_redactor && rt.turn_redactor->mark_cut()) {
                rt.notice_cuts.push_back({rt.snap.transcript.size(), rt.snap.transcript.size() != before, {},
                                          rt.snap.open_turn_is_peer});
            }
            rt.snap.open_turn_is_peer = false;
            if (took_queue) {
                rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
                    SessionSnapshot::TranscriptItem::Kind::UserPrompt, rt.snap.open_turn, std::move(taken)});
                rt.snap.growing_continuing = false;
                snapshot_changed = true;
            }
        }
        rt.adapter->on_steer_dispatched(dispatched_id, dispatched_person);
        if (rt.adapter->queues_steers() && !faults_.unbounded_queue_steers) {
            break; // Strictly one session/prompt steer at a time on Antigravity!
        }
    }
    rt.adapter->set_has_pending_steers(!rt.snap.pending_steers.empty());
    sync_steer_tracking(rt);
    if (snapshot_changed) return persist_session(rt.snap);
    return Status::ok();
}

Status DriverSessionManager::steer_open_turn(const std::string& session_id, std::string text, bool person,
                                             std::string* yield_notice_out, std::uint64_t now_ms) {
    return steer_internal(session_id, std::move(text), person, yield_notice_out, now_ms, 0);
}

Status DriverSessionManager::take_person_queue(const std::string& session_id, std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (rt.closing_since_ms || rt.restart_pending || rt.snap.stopped_by_person) return Status::ok();
    if (!rt.snap.open_turn) {
        // An ordered take may arrive just after the turn ended. Respect the
        // ordinary queue's boot, sign-in and credit gates when waking an idle seat.
        if (std::none_of(rt.snap.queue.begin(), rt.snap.queue.end(),
                         [](const auto& q) { return !q.is_peer && !q.is_wake && !q.is_goal; })) return Status::ok();
        const Status started = drain_queue_internal(rt, now_ms);
        if (!started.is_ok() || !rt.snap.open_turn) return started;
    }
    if (rt.discard_steers_for_turn == rt.snap.open_turn) return Status::ok();

    // Another nudge can arrive while an ACP tool still blocks a previous one.
    std::size_t reserved = 0;
    for (const auto& steer : rt.snap.pending_steers) reserved += steer.queued_count;
    std::string text;
    std::size_t count = 0;
    for (const auto& q : rt.snap.queue) {
        if (q.is_peer || q.is_wake || q.is_goal) continue;
        if (reserved) {
            --reserved;
            continue;
        }
        if (count++) text += "\n\n";
        text += q.text;
    }
    if (!count) return Status::ok();
    return steer_internal(session_id, std::move(text), true, nullptr, now_ms, count);
}

Status DriverSessionManager::steer_internal(const std::string& session_id, std::string text, bool person,
                                            std::string* yield_notice_out, std::uint64_t now_ms,
                                            std::size_t queued_count) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (rt.snap.open_turn == 0 || !rt.proc) {
        return Status::refused("no open turn to steer");
    }
    if (rt.closing_since_ms) return Status::refused("driver is closing; retry after it exits");
    if (!person && rt.discard_steers_for_turn == rt.snap.open_turn) {
        return Status::refused("the interrupted turn is still closing");
    }
    if (!person && !stop_rule::opensByItself(rt.snap.stopped_by_person)) {
        return Status::refused("stopped by the person: held until the person prompts");
    }
    if (text.size() > max_write_line_bytes(rt.snap.config.harness)) {
        return Status::refused(std::string(kSteerLineTooLarge));
    }
    {
        // The line this steer would be written as (escaping can make it several times the text), with the widest
        // request id: one that could never be sent is refused now, before it is queued.
        const std::uint64_t probe_id = rt.next_steer_id;
        std::string probe;
        if (rt.snap.config.harness == Harness::Mock) {
            probe = proto::encode_server_message(proto::Steer{rt.snap.open_turn, probe_id, text, false, person});
        } else {
            probe = rt.adapter->encode_steer(proto::kMaxInteger, rt.snap.open_turn, probe_id,
                                             rt.snap.vendor_session_id, text);
            rt.adapter->forget_unsent_steer(probe_id);
        }
        if (probe.size() > max_write_line_bytes(rt.snap.config.harness)) {
            return Status::refused(std::string(kSteerLineTooLarge));
        }
    }
    rt.snap.last_steer_sent_cancel = false;
    const bool mcp_busy = rt.snap.mcp_wait_active || rt.adapter->has_active_mcp_call();
    if (person && harness_queues(rt.snap.config.harness) && mcp_busy) {
        const std::string tool = !rt.snap.mcp_wait_tool.empty()
                                     ? rt.snap.mcp_wait_tool
                                     : (rt.adapter->has_active_mcp_call() ? rt.adapter->active_mcp_title() : "mcp");
        std::string notice = std::string("PREEMPTED: live user steer arrived") +
                             (rt.snap.open_turn_is_peer ? " during peer turn" : "") +
                             "; yielding blocked MCP tool wait (" + tool + ") without cancelling turn/subagents.";
        if (!rt.snap.mcp_wait_nonce.empty()) {
            const std::string bus_yield =
                proto::encode_server_message(proto::BusResult{rt.snap.mcp_wait_nonce, "", notice});
            Status bs = rt.proc->write_line(bus_yield);
            if (!bs.is_ok()) return bs;
        }
        rt.snap.mcp_wait_active = false;
        rt.snap.mcp_wait_nonce.clear();
        rt.snap.mcp_wait_tool.clear();
        rt.adapter->note_mcp_preempted();
        ++rt.snap.mcp_preempt_count;
        notice = scrub_text(notice);
        rt.snap.last_mcp_yield_notice = notice;
        if (yield_notice_out) *yield_notice_out = std::move(notice);

        if (faults_.send_cancel_on_person_preempt) {
            rt.snap.last_steer_sent_cancel = true;
            const std::string stop_line =
                rt.adapter->encode_stop(rt.next_req_id++, rt.snap.open_turn, rt.snap.vendor_session_id);
            Status ws = rt.proc->write_line(stop_line);
            if (!ws.is_ok()) return ws;
            rt.snap.child_count = 0;
            rt.snap.child_labels.clear();
            rt.snap.child_models.clear();
            rt.snap.child_efforts.clear();
        }
    }

    const std::uint64_t sid = rt.next_steer_id++;
    rt.snap.pending_steers.push_back(SessionSnapshot::PendingSteer{sid, std::move(text), person, queued_count});
    rt.adapter->set_has_pending_steers(true);
    Status ds = push_pending_steers(rt, now_ms);
    if (!ds.is_ok()) {
        // The caller is told this steer failed, so it must not stay pending for a later push to deliver.
        auto& q = rt.snap.pending_steers;
        q.erase(std::remove_if(q.begin(), q.end(),
                               [sid](const SessionSnapshot::PendingSteer& p) { return p.steer_id == sid; }),
                q.end());
        rt.adapter->set_has_pending_steers(!q.empty());
        return ds;
    }
    if (rt.adapter->refused_steers().count(sid) != 0) {
        // Its line was over the cap when written (a pasted image grew since the check above): never sent.
        (void)persist_session(rt.snap);
        return Status::refused(std::string(kSteerLineTooLarge));
    }
    return persist_session(rt.snap);
}

Status DriverSessionManager::stop_and_clear_queue(const std::string& session_id) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    // Commit the removal before interrupting. Done can immediately drain the queue.
    if (!rt.snap.queue.empty() || rt.snap.wake_pending || !rt.snap.goal.empty() || rt.goal_request ||
        (rt.snap.open_turn && rt.native_goal_turn == rt.snap.open_turn)) {
        decltype(rt.snap.queue) saved;
        saved.swap(rt.snap.queue);
        const auto goal = std::exchange(rt.snap.goal, {});
        const auto deadline = std::exchange(rt.snap.goal_next_ms, 0);
        const auto pending = rt.snap.pending_goal_clear;
        if (native_goal(rt.snap.config.harness) && (!goal.empty() || rt.goal_request ||
            (rt.snap.open_turn && rt.native_goal_turn == rt.snap.open_turn))) rt.snap.pending_goal_clear = true;
        const bool wake = rt.snap.wake_pending;
        rt.snap.wake_pending = false;
        Status status = persist_session(rt.snap);
        if (!status.is_ok()) {
            saved.swap(rt.snap.queue);
            rt.snap.wake_pending = wake;
            rt.snap.goal = goal;
            rt.snap.goal_next_ms = deadline;
            rt.snap.pending_goal_clear = pending;
            return status;
        }
    }
    rt.snap.pending_steers.clear();
    if (rt.adapter) rt.adapter->set_has_pending_steers(false);
    rt.discard_steers_for_turn = rt.snap.open_turn;
    return stop_open_turn(session_id);
}

Status DriverSessionManager::blank_slate(const std::string& session_id, DriverBlankSlate* out) {
    if (out) *out = DriverBlankSlate{};
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    DriverBlankSlate rep;
    const bool was_stopped = rt.snap.stopped_by_person;
    const auto goal = std::exchange(rt.snap.goal, {});
    const auto deadline = std::exchange(rt.snap.goal_next_ms, 0);
    const auto pending = rt.snap.pending_goal_clear;
    if (native_goal(rt.snap.config.harness) && (!goal.empty() || rt.goal_request ||
        (rt.snap.open_turn && rt.native_goal_turn == rt.snap.open_turn))) rt.snap.pending_goal_clear = true;
    const bool wake_pending = rt.snap.wake_pending;
    auto previous_queue = std::move(rt.snap.queue);
    auto previous_steers = std::move(rt.snap.pending_steers);
    // The stop first: nothing below, and nothing after, opens a turn until the person prompts.
    rt.snap.stopped_by_person = true;
    // What waits: another AI's prompt is kept (held); the person's queued prompts, wakes and the driver's own wake
    // are dropped (stop_rule.h keptByStop). Steers not yet written into the stopped turn: the person's are dropped,
    // another AI's are kept as its prompts, behind the queue.
    std::deque<SessionSnapshot::QueuedPrompt> kept;
    for (const auto& q : previous_queue) {
        if (stop_rule::keptByStop(q.is_peer && !q.is_wake)) {
            kept.push_back(q);
        } else {
            ++rep.prompts_dropped;
        }
    }
    for (const auto& st : previous_steers) {
        if (stop_rule::keptByStop(!st.person)) {
            kept.push_back(SessionSnapshot::QueuedPrompt{st.text, true, false});
        } else {
            ++rep.steers_dropped;
        }
    }
    rep.peer_prompts_kept = kept.size();
    rt.snap.queue = std::move(kept);
    rt.snap.pending_steers.clear();
    rt.snap.wake_pending = false;
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) {
        rt.snap.stopped_by_person = was_stopped;
        rt.snap.goal = goal;
        rt.snap.goal_next_ms = deadline;
        rt.snap.pending_goal_clear = pending;
        rt.snap.queue = std::move(previous_queue);
        rt.snap.pending_steers = std::move(previous_steers);
        rt.snap.wake_pending = wake_pending;
        return ps;
    }
    if (rt.adapter) rt.adapter->set_has_pending_steers(false);
    rt.discard_steers_for_turn = rt.snap.open_turn;
    // What runs: the open turn, and the sub-agents it started, are stopped at the harness (its interrupt). The
    // harness reports the turn's end and its children's count, as for any stop.
    Status ws = Status::ok();
    if ((rt.snap.open_turn != 0 || rt.snap.child_count > 0) && rt.proc && rt.adapter && !rt.closing_since_ms) {
        // Background children can outlive the turn. The Mock protocol requires a positive turn ID.
        auto turn = rt.snap.open_turn;
        if (turn == 0 && rt.snap.config.harness == Harness::Mock && rt.snap.next_turn > 1)
            turn = rt.snap.next_turn - 1;
        const std::string line = rt.adapter->encode_stop(rt.next_req_id++, turn, rt.snap.vendor_session_id);
        const bool local_stop = rt.adapter->muse_cancel_unadmitted();
        if (local_stop) {
            proto::Done stopped;
            stopped.turn = turn;
            stopped.outcome = proto::Outcome::Stopped;
            ws = apply_driver_message(rt, stopped, last_now_ms_);
        }
        // Earlier turns may still own live children even when this start was refused.
        if (ws.is_ok() && (!local_stop || rt.snap.child_count > 0)) {
            ws = rt.proc->write_line(line);
            if (ws.is_ok()) rt.adapter->muse_written(HarnessAdapter::MuseCall::Interrupt, rt.next_req_id - 1, line);
        }
        rep.turn_stopped = ws.is_ok();
    }
    if (out) *out = rep;
    return ws;
}

Status DriverSessionManager::end_stop_by_person(const std::string& session_id, std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (!rt.snap.stopped_by_person) return Status::ok();
    rt.snap.stopped_by_person = false;
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) {
        rt.snap.stopped_by_person = true;
        return ps;
    }
    // What was held goes now, in order: the queue, then a held wake.
    Status ds = drain_queue_internal(rt, now_ms);
    if (!ds.is_ok()) return ds;
    if (rt.snap.open_turn == 0 && rt.snap.wake_pending && !rt.snap.driver_down && !rt.snap.sign_in_held) {
        return send_automated_wake(session_id, "Automated wake: the person prompted; resuming held work.", now_ms);
    }
    return Status::ok();
}

Status DriverSessionManager::compact_session_context(const std::string& session_id, std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("This session is gone.");
    Runtime& current = it->second;
    const auto& s = current.snap;
    if (s.open_turn || !s.queue.empty() || s.pending_goal_clear || !s.pending_steers.empty() || current.restart_pending ||
        current.closing_since_ms || s.mcp_wait_active) {
        return Status::refused("Finish or stop the current work before changing its context.");
    }

    Runtime fresh;
    fresh.snap.global_id = s.global_id;
    fresh.snap.config = s.config;
    fresh.snap.goal = s.goal;
    fresh.snap.goal_next_ms = s.goal_next_ms;
    fresh.snap.next_turn = s.next_turn;
    fresh.snap.sign_in_held = s.sign_in_held;
    fresh.snap.stopped_by_person = s.stopped_by_person;
    fresh.snap.credits = s.credits;
    fresh.snap.wake_pending = s.wake_pending;
    fresh.snap.transcript = s.transcript;
    fresh.snap.meter = s.meter;
    fresh.snap.instructions_commit_sha = s.instructions_commit_sha;
    fresh.snap.instructions_sha256 = s.instructions_sha256;
    fresh.snap.loaded_from_dirty_tree = s.loaded_from_dirty_tree;
    fresh.startup_context = current.startup_context;
    fresh.snap.compacted_at_ms = now_ms;
    fresh.adapter = std::make_unique<HarnessAdapter>(s.config.harness);
    configure_adapter_context(fresh);

    // Retire the old vendor session only after the transcript and the pending
    // handoff are durable. No driver request or transcript entry for /compact.
    const auto saved = persist_session(fresh.snap);
    if (!saved.is_ok()) return saved;
    if (current.proc) (void)current.proc->terminate(true);
    current = std::move(fresh);
    return Status::ok();
}

Status DriverSessionManager::clear_session_context(const std::string& session_id) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& current = it->second;
    Runtime fresh;
    fresh.snap.global_id = current.snap.global_id;
    fresh.snap.config = current.snap.config;
    fresh.snap.goal = current.snap.goal;
    fresh.snap.goal_next_ms = current.snap.goal_next_ms;
    fresh.snap.next_turn = current.snap.next_turn;
    fresh.snap.sign_in_held = current.snap.sign_in_held;
    fresh.snap.stopped_by_person = current.snap.stopped_by_person;
    fresh.snap.credits = current.snap.credits;
    fresh.snap.wake_pending = current.snap.wake_pending;
    for (const auto& prompt : current.snap.queue) {
        if (prompt.is_peer || prompt.is_wake) fresh.snap.queue.push_back(prompt);
    }
    for (const auto& steer : current.snap.pending_steers) {
        if (!steer.person) fresh.snap.queue.push_back({steer.text, true, false});
    }
    fresh.adapter = std::make_unique<HarnessAdapter>(fresh.snap.config.harness);
    configure_adapter_context(fresh);

    // Commit the fresh context before retiring the old process. A failed write leaves the
    // running turn and queue intact, and late replies cannot enter the new transcript.
    const auto saved = persist_session(fresh.snap);
    if (!saved.is_ok()) return saved;
    if (current.proc) (void)current.proc->terminate(true);
    current = std::move(fresh);
    return Status::ok();
}

Status DriverSessionManager::stop_open_turn(const std::string& session_id) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (rt.snap.open_turn == 0 || !rt.proc || rt.closing_since_ms) return Status::ok();
    const std::string line = rt.adapter->encode_stop(rt.next_req_id++, rt.snap.open_turn, rt.snap.vendor_session_id);
    if (rt.adapter->muse_cancel_unadmitted()) {
        proto::Done stopped;
        stopped.turn = rt.snap.open_turn;
        stopped.outcome = proto::Outcome::Stopped;
        return apply_driver_message(rt, stopped, last_now_ms_);
    }
    Status ws = rt.proc->write_line(line);
    if (ws.is_ok()) rt.adapter->muse_written(HarnessAdapter::MuseCall::Interrupt, rt.next_req_id - 1, line);
    return ws;
}

Status DriverSessionManager::send_automated_wake(const std::string& session_id, std::string prompt,
                                                 std::uint64_t now_ms, std::uint64_t* turn_out) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;

    if (!stop_rule::opensByItself(rt.snap.stopped_by_person)) {
        // Held, never lost: it goes once the person has prompted (v1 #1272: no recovery, limit or harness wake opens
        // a turn of a stopped AI).
        rt.snap.wake_pending = true;
        (void)persist_session(rt.snap);
        return Status::refused("stopped by the person: the wake is held until the person prompts");
    }
    if (!faults_.wake_while_throttled &&
        !rt.snap.credits.can_auto_send(now_ms, rt.snap.config.harness, rt.snap.config.account_has_fallback)) {
        rt.snap.wake_pending = true;
        (void)persist_session(rt.snap);
        return Status::refused("OutOfCredits hold active before reset_at; refusing automated wake");
    }
    if (rt.snap.open_turn != 0) {
        rt.snap.wake_pending = true;
        return persist_session(rt.snap);
    }
    if (!faults_.wake_while_throttled || rt.snap.credits.can_auto_send(now_ms, rt.snap.config.harness, rt.snap.config.account_has_fallback)) {
        rt.snap.credits.answered();
    } else {
        // Faulty wake test mode: still clear credits_out on open so TLA trace matches LiftCreditHold.
        rt.snap.credits.answered();
    }
    rt.snap.driver_down = false;
    return open_turn_internal(rt, std::move(prompt), true, now_ms, turn_out);
}

void DriverSessionManager::update_meter_from_usage(Runtime& rt, const proto::Usage& u,
                                                   std::optional<double> cost) {
    if (!rt.snap.meter.has_value()) rt.snap.meter = SessionMeter{};
    auto& m = *rt.snap.meter;
    if (u.context_used) m.context_used = u.context_used;
    if (u.context_window) m.context_window = u.context_window;
    if (u.input || u.output || u.cache_read || u.cache_write) {
        if (!m.tokens) m.tokens = MeterTokens{};
        if (u.input) m.tokens->input = *u.input;
        if (u.output) m.tokens->output = *u.output;
        if (u.cache_read) m.tokens->cached_read = *u.cache_read;
        if (u.cache_write) m.tokens->cached_write = *u.cache_write;
    }
    if (cost) m.cost_usd = cost;
}

std::vector<std::string> DriverSessionManager::clear_account_credits(std::string_view account,
                                                                     std::uint64_t now_ms) {
    std::vector<std::string> woke;
    if (account.empty()) return woke;
    (void)CreditsBook::record_back(store_, std::string(account));
    std::vector<std::string> wake_ids;
    for (auto& [sid, sib] : sessions_) {
        if (sib.snap.config.account != account) continue;
        const bool was_held = sib.snap.credits.out() || sib.snap.credits.wait_until() != 0;
        if (was_held) {
            sib.snap.credits.answered();
            if (!sib.snap.sign_in_held) sib.snap.driver_down = false;
            (void)persist_session(sib.snap);
            if (sib.snap.wake_pending && sib.snap.open_turn == 0 && !sib.snap.driver_down && !sib.snap.sign_in_held) {
                wake_ids.push_back(sid);
            }
        }
    }
    for (const auto& sid : wake_ids) {
        if (send_automated_wake(sid, "Automated wake: account credits restored.", now_ms).is_ok()) {
            woke.push_back(sid);
        }
    }
    return woke;
}

Status DriverSessionManager::resume_after_sign_in(const std::string& session_id, std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (!rt.snap.sign_in_held) {
        return Status::refused("session is not held for sign-in");
    }

    rt.snap.sign_in_held = false;
    rt.snap.turn_errored = false;
    const bool credit_held =
        rt.snap.credits.holds(now_ms, account_has_fallback_credits(rt.snap.config.harness,
                                                                   rt.snap.config.account_has_fallback)) ||
        rt.snap.credits.out();
    if (!credit_held) {
        rt.snap.driver_down = false;
    }
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) return ps;

    if (!rt.snap.driver_down && rt.snap.open_turn == 0 && stop_rule::opensByItself(rt.snap.stopped_by_person)) {
        if (!rt.snap.queue.empty()) {
            return drain_queue_internal(rt, now_ms);
        }
        if (rt.snap.wake_pending) {
            return open_turn_internal(rt, "Sign-in restored; resuming pending work.", true, now_ms, nullptr);
        }
    }
    return Status::ok();
}

std::vector<std::string> DriverSessionManager::clear_account_sign_in_hold(std::string_view account,
                                                                          std::uint64_t now_ms) {
    std::vector<std::string> resumed;
    if (account.empty()) return resumed;
    std::vector<std::string> matching;
    for (const auto& [sid, rt] : sessions_) {
        if (rt.snap.config.account == account && rt.snap.sign_in_held) {
            matching.push_back(sid);
        }
    }
    for (const auto& sid : matching) {
        if (resume_after_sign_in(sid, now_ms).is_ok()) {
            resumed.push_back(sid);
        }
    }
    return resumed;
}

void DriverSessionManager::mark_turn_answered(Runtime& rt, std::uint64_t now_ms, bool force) {
    if (!force && rt.snap.turn_answered && !rt.snap.credits.out() && rt.snap.credits.wait_until() == 0) {
        return;
    }
    rt.snap.turn_answered = true;
    rt.snap.sign_in_held = false;
    rt.snap.credits.answered();
    if (!rt.snap.config.account.empty()) {
        (void)clear_account_credits(rt.snap.config.account, now_ms);
    }
}

void DriverSessionManager::seal_growing_internal(Runtime& rt, bool cut) {
    if (!cut) flush_turn_redactor(rt);
    const auto is_ascii_space = [](char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r';
    };
    if (!rt.snap.growing_continuing && !rt.snap.growing_text.empty() &&
        std::all_of(rt.snap.growing_text.begin(), rt.snap.growing_text.end(), is_ascii_space)) {
        rt.snap.growing_text.clear();
        std::vector<proto::DriverMessage> unused;
        (void)rt.adapter->seal_text_block(rt.snap.open_turn, unused);
        return;
    }
    if (!rt.snap.growing_text.empty()) {
        rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
            SessionSnapshot::TranscriptItem::Kind::AiText, rt.snap.open_turn, std::move(rt.snap.growing_text),
            rt.snap.open_turn_is_peer});
        rt.snap.growing_text.clear();
        rt.snap.growing_continuing = cut;
    } else if (!cut) {
        rt.snap.growing_continuing = false;
    }
    std::vector<proto::DriverMessage> unused;
    (void)rt.adapter->seal_text_block(rt.snap.open_turn, unused);
}

Status DriverSessionManager::apply_driver_message(Runtime& rt, const proto::DriverMessage& msg,
                                                  std::uint64_t now_ms) {
    auto finish_turn = [&] {
        // Muse may complete the turn during an admission wait. Only take back the
        // explicitly rejected attempt and successors we have never written.
        if (rt.snap.config.harness == Harness::Muse && rt.snap.open_turn != 0 &&
            rt.discard_steers_for_turn != rt.snap.open_turn) {
            auto& waiting = rt.snap.pending_steers;
            for (auto it = waiting.rbegin(); it != waiting.rend(); ++it) {
                if (it->queued_count) continue; // unsent queue take still owns its original rows
                rt.snap.queue.push_front({std::move(it->text), !it->person, false});
            }
            if (auto refused = rt.adapter->muse_unadmitted_steer()) {
                rt.snap.queue.push_front({std::move(refused->first), !refused->second, false});
            }
        }
        rt.adapter->set_turn_active(false);
    };
    if (const auto* h = std::get_if<proto::Hello>(&msg)) {
        rt.snap.features = h->features;
        // A driver ready with prompts queued and no turn open (an earlier open failed): one try now.
        // drain_queue_internal applies the holds and credit gates for the queue's oldest prompt.
        return drain_queue_internal(rt, now_ms);
    }
    if (const auto* tx = std::get_if<proto::Text>(&msg)) {
        if (rt.snap.open_turn == 0 || tx->turn != rt.snap.open_turn) return Status::ok();
        if (!tx->delta.empty() && !rt.snap.turn_errored) {
            mark_turn_answered(rt, now_ms);
        }
        if (!rt.turn_redactor) rt.turn_redactor = make_turn_redactor();
        const std::string scrubbed = rt.turn_redactor->feed(tx->delta);
        append_redacted_text(rt, scrubbed);
        return Status::ok();
    }
    if (const auto* end = std::get_if<proto::TextEnd>(&msg)) {
        if (rt.snap.open_turn != 0 && end->turn == rt.snap.open_turn) seal_growing_internal(rt);
        return Status::ok();
    }
    if (const auto* tl = std::get_if<proto::Tool>(&msg)) {
        if (rt.snap.open_turn == 0 || tl->turn != rt.snap.open_turn) return Status::ok();
        if (!rt.snap.turn_errored) {
            mark_turn_answered(rt, now_ms);
        }
        // Keep the scrubbed display label, never raw tool arguments or results.
        // Most adapters emit TextEnd before Tool. If a stream is still growing,
        // use a redactor cut to keep its pending suffix on the right side of the tool.
        const auto before = rt.snap.transcript.size();
        if (rt.turn_redactor) {
            seal_growing_internal(rt, true);
            if (rt.turn_redactor->mark_cut()) {
                rt.notice_cuts.push_back({rt.snap.transcript.size(), rt.snap.transcript.size() != before, {},
                                          rt.snap.open_turn_is_peer});
            }
        }
        std::string line = tl->name.empty() ? "tool" : tl->name;
        if (!tl->summary.empty()) line += ": " + tl->summary;
        rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
            SessionSnapshot::TranscriptItem::Kind::Tool, tl->turn,
            proto::sanitize_child_label(scrub_text(line)), rt.snap.open_turn_is_peer});
        if (harness_queues(rt.snap.config.harness) &&
            (rt.adapter->has_active_mcp_call() || tl->name.rfind("mcp_", 0) == 0 ||
             tl->name.rfind("nexus_", 0) == 0)) {
            rt.snap.mcp_wait_active = true;
            rt.snap.mcp_wait_tool = scrub_text(tl->name);
        }
        return Status::ok();
    }
    if (const auto* bq = std::get_if<proto::BusQuery>(&msg)) {
        rt.adapter->set_tools_used(true);
        if (rt.snap.open_turn != 0) {
            rt.snap.mcp_wait_active = true;
            rt.snap.mcp_wait_nonce = bq->nonce;
            rt.snap.mcp_wait_tool = scrub_text("nexus_bus_status:" + bq->action);
        }
        return Status::ok();
    }
    if (const auto* bd = std::get_if<proto::BusSend>(&msg)) {
        rt.adapter->set_tools_used(true);
        if (rt.snap.open_turn != 0) {
            rt.snap.mcp_wait_active = true;
            rt.snap.mcp_wait_nonce = bd->nonce;
            rt.snap.mcp_wait_tool = "nexus_bus_send";
        }
        return Status::ok();
    }
    if (const auto* ses = std::get_if<proto::Session>(&msg)) {
        rt.snap.vendor_session_id = ses->id;
        return persist_session(rt.snap);
    }
    if (const auto* ca = std::get_if<proto::ChildAgents>(&msg)) {
        // Strictly separate from open_turn: child_count can be > 0 while open_turn == 0!
        const std::uint32_t prev_count = rt.snap.child_count;
        rt.snap.child_count = ca->count;
        rt.snap.child_labels = ca->labels;
        rt.snap.child_models = ca->models;
        rt.snap.child_efforts = ca->efforts;
        if (rt.snap.open_turn != 0 && ca->count > 0 && !rt.snap.turn_errored) {
            mark_turn_answered(rt, now_ms);
        }
        if (ca->wake_required && prev_count > 0 && ca->count == 0 && rt.snap.open_turn == 0) {
            rt.snap.wake_pending = true;
        }
        return Status::ok();
    }
    if (const auto* q = std::get_if<proto::Quota>(&msg)) {
        if (!rt.snap.meter.has_value()) rt.snap.meter = SessionMeter{};
        bool found = false;
        for (auto& eq : rt.snap.meter->quota) {
            if (eq.minutes == q->minutes && eq.model == q->model) {
                eq.used_percent = static_cast<double>(q->used_percent);
                found = true;
                break;
            }
        }
        if (!found) {
            rt.snap.meter->quota.push_back(MeterQuota{q->minutes, static_cast<double>(q->used_percent), q->model});
        }
        if (q->has_fallback_credits) {
            rt.snap.config.account_has_fallback = true;
        }
        const bool avail_verdict = (q->used_percent < 100) ||
                                   account_has_fallback_credits(rt.snap.config.harness,
                                                                rt.snap.config.account_has_fallback);
        if (avail_verdict) {
            if (!rt.snap.config.account.empty()) {
                (void)clear_account_credits(rt.snap.config.account, now_ms);
            } else if (rt.snap.credits.out()) {
                rt.snap.credits.answered();
                if (!rt.snap.sign_in_held) rt.snap.driver_down = false;
            }
        }
        if (q->used_percent >= 100 && !account_has_fallback_credits(rt.snap.config.harness,
                                                                    rt.snap.config.account_has_fallback)) {
            rt.snap.credits.limit_reported(q->resets_at, rt.snap.config.account);
            rt.snap.credits.exhausted();
            if (q->resets_at && !rt.snap.config.account.empty()) {
                (void)CreditsBook::record_out(store_, rt.snap.config.account, *q->resets_at);
            }
        }
        return Status::ok();
    }
    if (const auto* us = std::get_if<proto::Usage>(&msg)) {
        update_meter_from_usage(rt, *us, std::nullopt);
        return Status::ok();
    }
    if (const auto* mu = std::get_if<proto::MeterUpdate>(&msg)) {
        if (!rt.snap.meter.has_value()) rt.snap.meter = SessionMeter{};
        if (mu->usage) update_meter_from_usage(rt, *mu->usage, mu->cost_usd);
        if (mu->context_used) rt.snap.meter->context_used = mu->context_used;
        if (mu->context_window) rt.snap.meter->context_window = mu->context_window;
        if (mu->cost_usd) rt.snap.meter->cost_usd = mu->cost_usd;
        if (!mu->quota.empty()) {
            rt.snap.meter->quota.clear();
            for (const auto& qi : mu->quota) {
                rt.snap.meter->quota.push_back(MeterQuota{qi.minutes, static_cast<double>(qi.used_percent), qi.model});
            }
        }
        return Status::ok();
    }
    if (const auto* er = std::get_if<proto::Error>(&msg)) {
        if (er->turn && *er->turn != rt.snap.open_turn) return Status::ok();
        const auto failed_turn = rt.snap.open_turn;
        rt.snap.turn_errored = true;
        rt.snap.turn_answered = false;
        if (er->code == proto::ErrorCode::NoCredential) {
            rt.snap.sign_in_held = true;
            rt.snap.driver_down = true;
        } else if (er->code == proto::ErrorCode::UsageLimit) {
            if (failed_turn != 0) {
                rt.snap.last_turn_errored = true;
                rt.snap.last_error_code = "usage-limit";
                rt.snap.last_error_message = "Provider usage limit reached.";
            }
            const bool fallback = account_has_fallback_credits(rt.snap.config.harness,
                                                               rt.snap.config.account_has_fallback);
            rt.snap.wake_pending = true;
            if (!fallback) {
                rt.snap.credits.limit_reported(er->resets_at, rt.snap.config.account);
                rt.snap.credits.exhausted();
                if (er->resets_at && !rt.snap.config.account.empty()) {
                    (void)CreditsBook::record_out(store_, rt.snap.config.account, *er->resets_at);
                }
                rt.snap.driver_down = true;
            }
        } else if (er->code == proto::ErrorCode::RateLimit) {
            rt.snap.credits.throttled(er->resets_at);
            if (failed_turn != 0) {
                rt.snap.last_turn_errored = true;
                rt.snap.last_error_code = "rate-limit";
                rt.snap.last_error_message = "Provider rate limit reached.";
            }
        }
        seal_growing_internal(rt, false);
        finish_turn();
        rt.snap.open_turn = 0;
        rt.snap.open_turn_is_peer = false;
        rt.snap.open_turn_is_wake = false;
        rt.snap.turn_errored = false;
        rt.snap.turn_answered = false;
        rt.snap.growing_continuing = false;
        rt.snap.pending_steers.clear();
        rt.snap.in_flight_steers.clear();
        rt.snap.mcp_wait_active = false;
        rt.snap.mcp_wait_nonce.clear();
        rt.snap.mcp_wait_tool.clear();
        rt.snap.return_carried = false; // Turn did not confirm!
        if (failed_turn != 0 && er->code != proto::ErrorCode::UsageLimit &&
            er->code != proto::ErrorCode::RateLimit) {
            rt.snap.last_turn_errored = true;
            rt.snap.last_error_code = terminal_error_code(er->code);
            rt.snap.last_error_message = scrub_text(er->cause.empty() ? "Driver reported a failed turn." : er->cause);
            if (er->cause.rfind("Codex could not load the nexus toolbox", 0) == 0 ||
                er->cause.rfind("Antigravity failed the turn: it refused the nexus tool ", 0) == 0 ||
                er->cause.rfind("Antigravity failed the turn: its agent could not start: agent executor error: building toolbox:", 0) == 0 ||
                er->cause.rfind("The harness refused session/new: building toolbox:", 0) == 0)
                rt.snap.last_error_message = toolbox_notice(rt.snap.config.ai_name, rt.snap.last_error_message);
            constexpr std::size_t max_error_bytes = 512;
            if (rt.snap.last_error_message.size() > max_error_bytes) {
                std::size_t end = max_error_bytes;
                while ((static_cast<unsigned char>(rt.snap.last_error_message[end]) & 0xc0) == 0x80) --end;
                rt.snap.last_error_message.resize(end);
            }
            for (char& c : rt.snap.last_error_message) {
                if (c == '\n' || c == '\r' || c == '\t') c = ' ';
            }
            if (rt.snap.last_error_message.rfind("The driver failed the turn: ", 0) == 0) {
                const auto name = harness_name(rt.snap.config.harness);
                std::fprintf(stderr, "nexus-rpc-driver: %.*s turn %llu: %s\n", static_cast<int>(name.size()),
                             name.data(), static_cast<unsigned long long>(failed_turn), rt.snap.last_error_message.c_str());
            }
            auto notice = rt.snap.last_error_message;
            if (rt.snap.driver_down && !er->fix.empty() && er->cause.rfind("The driver failed the turn: ", 0) == 0)
                notice = scrub_text(er->fix) + " " + notice;
            rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
                SessionSnapshot::TranscriptItem::Kind::Notice, failed_turn, std::move(notice)});
        }
        Status ps = persist_session(rt.snap);
        if (!ps.is_ok()) return ps;
        if (er->code != proto::ErrorCode::NoCredential && er->code != proto::ErrorCode::RateLimit) {
            return drain_queue_internal(rt, now_ms);
        }
        return Status::ok();
    }
    if (const auto* wk = std::get_if<proto::Wake>(&msg)) {
        // A wake whose open fails is never lost: it waits in the queue below. A failed write was this event's one
        // try, so it is sent at a later event; one that can never be sent is dropped by the drain with a notice.
        std::optional<Status> open_failed;
        if (rt.snap.credits.can_auto_send(now_ms, rt.snap.config.harness, rt.snap.config.account_has_fallback)) {
            if (!rt.closing_since_ms && rt.snap.open_turn == 0 && !rt.snap.driver_down && rt.snap.queue.empty()) {
                Status os = open_turn_internal(rt, wk->prompt, true, now_ms, nullptr);
                if (os.is_ok()) return os;
                open_failed = std::move(os);
            }
        }
        if (!wk->prompt.empty()) {
            rt.snap.queue.push_back(SessionSnapshot::QueuedPrompt{wk->prompt, /*is_peer=*/true, /*is_wake=*/true});
        }
        rt.snap.wake_pending = true;
        Status ps = persist_session(rt.snap);
        if (!ps.is_ok()) return ps;
        if (open_failed && open_failed->message() != kPromptLineTooLarge &&
            open_failed->message() != kSessionRecordTooLarge) {
            return *open_failed;
        }
        return drain_queue_internal(rt, now_ms);
    }
    if (const auto* dn = std::get_if<proto::Done>(&msg)) {
        if (rt.snap.open_turn == 0 || dn->turn != rt.snap.open_turn) return Status::ok();
        if (dn->outcome == proto::Outcome::Error) {
            rt.snap.last_turn_errored = true;
            rt.snap.last_error_code = "driver_turn_failed";
            rt.snap.last_error_message = "Driver reported a failed turn.";
        }
        if (dn->usage || dn->session_cost_usd) {
            update_meter_from_usage(rt, dn->usage.value_or(proto::Usage{}), dn->session_cost_usd);
        }
        seal_growing_internal(rt, false);
        sync_steer_tracking(rt);
        finish_turn();
        rt.snap.open_turn = 0;
        rt.snap.open_turn_is_peer = false;
        rt.snap.open_turn_is_wake = false;
        rt.snap.turn_errored = false;
        rt.snap.turn_answered = false;
        rt.snap.growing_continuing = false;
        rt.snap.pending_steers.clear();
        rt.snap.in_flight_steers.clear();
        rt.snap.mcp_wait_active = false;
        rt.snap.mcp_wait_nonce.clear();
        rt.snap.mcp_wait_tool.clear();
        if (dn->outcome == proto::Outcome::Ok && !rt.snap.turn_errored) {
            mark_turn_answered(rt, now_ms, true);
            if (rt.snap.return_carried) {
                // Confirm step of EndedWork.tla: ONLY clear RETURNED on confirmed completion!
                rt.snap.return_owed = 0;
                rt.snap.return_carried = false;
                rt.snap.return_sent_count = 0;
                rt.snap.last_return_notice.clear();
            }
        } else {
            rt.snap.return_carried = false; // Must re-deliver if still owed.
        }
        auto untaken = rt.adapter->take_untaken_steers();
        // Only discard returns belonging to the stopped turn. A fresh prompt may
        // already have arrived while its interrupt was in flight.
        if (rt.discard_steers_for_turn == dn->turn) untaken.clear();
        for (auto uit = untaken.rbegin(); uit != untaken.rend(); ++uit) {
            rt.snap.queue.push_front(SessionSnapshot::QueuedPrompt{std::move(*uit), false, false});
        }
        Status ps = persist_session(rt.snap);
        if (!ps.is_ok()) return ps;

        // Drain next queued prompt (including any steer requeued on timeout or second unacked result).
        return drain_queue_internal(rt, now_ms);
    }
    return Status::ok();
}

Status DriverSessionManager::poll_session(const std::string& session_id, int timeout_ms, std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (rt.codex_boot_reaping) {
        (void)reap_failed_codex_boot(rt);
        return Status::ok();
    }
    if (!rt.proc) return Status::ok();

    std::vector<std::string> lines;
    bool eof = false;
    const bool booting = rt.codex_boot != Runtime::CodexBoot::Ready;
    // Explicit start_driver callers have no clock value. Begin the initialize budget at the first poll.
    if (booting && !rt.codex_boot_started_ms) rt.codex_boot_started_ms = now_ms;
    Status rs = rt.proc->read_lines(booting || rt.closing_since_ms ? 0 : std::max(0, timeout_ms), lines, eof);
    if (!rs.is_ok()) return rs;

    // Observe closure before applying output: a final Done, Hello or Wake can otherwise send on this handle.
    // Exit can follow an empty nonblocking read, with the last output still in the pipe.
    const ProcessExit ex = rt.proc->poll_exit();
    if ((eof || ex.exited) && !rt.closing_since_ms) rt.closing_since_ms = now_ms;

    for (const auto& ln : lines) {
        if (rt.codex_boot != Runtime::CodexBoot::Ready) {
            Status bs = advance_codex_boot(rt, ln, now_ms);
            if (!bs.is_ok()) return bs;
            continue;
        }
        bool consumed;
        if (read_catalog_reply(rt, ln, now_ms)) continue;
        auto goal = read_goal_report(rt, ln, consumed);
        if (!goal.is_ok()) return goal;
        if (consumed) continue;
        std::vector<proto::DriverMessage> evs;
        Status fs = rt.adapter->feed_vendor_line(ln, rt.snap.open_turn, evs, now_ms);
        if (!fs.is_ok()) {
            std::fprintf(stderr, "nexus drivers[%s]: skipped unparseable stdout line: %s\n",
                         session_id.c_str(), fs.message().c_str());
            continue;
        }
        for (const auto& ev : evs) {
            if (rt.snap.config.harness == Harness::Grok && !rt.closing_since_ms && rt.proc) {
                std::string query;
                if (const auto* error = std::get_if<proto::Error>(&ev);
                    error && rt.adapter->grok_defer_refusal(*error, now_ms, query)) {
                    try {
                        if (query.empty() || rt.proc->write_line(query).is_ok()) continue;
                    } catch (...) {
                        // Only a billing read failed. Deliver the original refusal.
                    }
                    (void)rt.adapter->grok_finish_refusal(now_ms, true);
                }
            }
            Status as = apply_driver_message(rt, ev, now_ms);
            if (!as.is_ok()) return as;
        }
        if (rt.snap.open_turn != 0) {
            Status ps = push_pending_steers(rt, now_ms);
            if (!ps.is_ok()) return ps;
        }
    }
    if (!rt.proc) return Status::ok();
    if (rt.snap.config.harness == Harness::Codex && !rt.closing_since_ms &&
        rt.codex_boot == Runtime::CodexBoot::Ready) {
        // Children can outlive their parent's turn. A failed status read leaves
        // ownership unchanged and expires independently of the prompt.
        for (const auto& query : rt.adapter->codex_child_refresh(now_ms)) {
            if (!rt.proc->write_line(query).is_ok()) break;
        }
    }
    if (rt.snap.config.harness == Harness::Grok && rt.snap.open_turn) {
        if (auto error = rt.adapter->grok_finish_refusal(now_ms, rt.closing_since_ms.has_value())) {
            Status as = apply_driver_message(rt, *error, now_ms);
            if (!as.is_ok()) return as;
        }
    }
    if (!rt.closing_since_ms && rt.codex_boot != Runtime::CodexBoot::Ready &&
        rt.codex_boot_started_ms && now_ms >= *rt.codex_boot_started_ms &&
        now_ms - *rt.codex_boot_started_ms >= kCodexBootStepTimeoutMs) {
        return fail_codex_boot(rt, rt.codex_boot == Runtime::CodexBoot::Initialize
            ? "Codex initialize timed out. Restart the driver to retry."
            : "Codex thread open timed out. Restart the driver to retry.");
    }
    if (rt.snap.config.harness == Harness::Muse && !rt.closing_since_ms && !rt.restart_pending) {
        // Keep consuming output (including child notifications) between attempts.
        // No uncertain transport failure or prompt timeout ever schedules a replay.
        Status sent = Status::ok();
        try {
            if (rt.adapter->muse_boot_failed()) {
                sent = Status::failed("Muse refused the session handshake.");
            } else if (rt.adapter->muse_needs_session()) {
                sent = rt.proc->write_line(rt.adapter->encode_initialized());
                if (sent.is_ok()) {
                    const auto id = rt.next_req_id++;
                    const auto open = rt.adapter->encode_session_open(
                        id, rt.snap.config.project_dir, rt.snap.vendor_session_id,
                        rt.snap.config.include_project_tools, rt.snap.config.model, rt.snap.config.effort);
                    sent = rt.proc->write_line(open);
                    if (sent.is_ok()) {
                        rt.catalog_reply_id = id;
                        rt.adapter->muse_written(HarnessAdapter::MuseCall::Session, id, open);
                    }
                }
            } else {
                std::string retry;
                sent = rt.adapter->muse_retry(now_ms, rt.next_req_id, retry);
                if (sent.is_ok() && !retry.empty()) {
                    if (retry.size() > max_write_line_bytes(Harness::Muse))
                        sent = Status::refused("Muse retry exceeds the line limit.");
                    else
                        sent = rt.proc->write_line(retry);
                }
            }
        } catch (...) {
            sent = Status::failed("Muse command delivery could not be confirmed.");
        }
        if (!sent.is_ok()) {
            (void)rt.proc->terminate(true);
            rt.closing_since_ms = now_ms;
            rt.snap.driver_down = true;
            rt.snap.last_turn_errored = true;
            rt.snap.last_error_code = "muse_command";
            rt.snap.last_error_message = "Muse command failed. Check the session before retrying.";
            const Status saved = persist_session(rt.snap);
            return saved.is_ok() ? sent : saved;
        }
    }
    const std::size_t host_dropped = rt.proc->take_dropped_oversized_lines();
    if (host_dropped > 0 && rt.snap.open_turn != 0) {
        const std::string msg = "driver output line exceeded 1 MiB limit and was dropped";
        proto::Error err;
        err.cause = msg;
        err.turn = rt.snap.open_turn;
        err.code = proto::ErrorCode::Other;
        Status as = apply_driver_message(rt, err, now_ms);
        if (!as.is_ok()) return as;
    }
    if (rt.snap.open_turn != 0 && !rt.closing_since_ms) {
        rt.adapter->advance_clock(now_ms);
        std::vector<proto::DriverMessage> timeout_evs;
        rt.adapter->check_claude_steer_timeout(rt.snap.open_turn, now_ms, timeout_evs);
        for (const auto& ev : timeout_evs) {
            Status as = apply_driver_message(rt, ev, now_ms);
            if (!as.is_ok()) return as;
        }
        if (rt.snap.open_turn != 0) {
            Status ps = push_pending_steers(rt, now_ms);
            if (!ps.is_ok()) return ps;
        } else {
            sync_steer_tracking(rt);
        }
    } else {
        sync_steer_tracking(rt);
        if (!rt.snap.queue.empty()) {
            Status ds = drain_queue_internal(rt, now_ms);
            if (!ds.is_ok()) return ds;
        }
    }

    if (!rt.proc) return Status::ok();
    if (rt.restart_pending) return restart_step(rt, session_id, now_ms, ex, eof);
    if (rt.closing_since_ms) {
        if (!ex.exited || !eof || rt.proc->read_slice_full()) {
            // A capped read can leave output behind. Bound the wait even if a descendant
            // keeps writing to the inherited pipe after the driver has exited.
            ++rt.closing_polls;
            const bool grace_spent = now_ms >= *rt.closing_since_ms + kEofReapGraceMs ||
                                     rt.closing_polls >= kEofReapMaxPolls;
            if (!grace_spent) return Status::ok();
        }
        if (ex.exited) rt.snap.last_exit_status = ex.status;
        if (rt.codex_boot != Runtime::CodexBoot::Ready) {
            return fail_codex_boot(rt, "Codex exited before its thread was ready. Restart the driver to retry.");
        }
        const bool had_open = (rt.snap.open_turn != 0);
        const bool had_children = (rt.snap.child_count > 0);
        rt.proc.reset();
        reset_dead_driver(rt);
        if ((had_open || had_children) && !faults_.drop_turn_return_on_crash) {
            ++rt.snap.return_owed;
            rt.snap.last_return_notice = "RETURNED: driver exited while turn/background work was open.";
            rt.snap.driver_down = true;
        } else if (faults_.drop_turn_return_on_crash) {
            rt.snap.return_owed = 0;
            rt.snap.driver_down = true;
        }
        if (!rt.snap.last_turn_errored && (had_open || had_children || ex.signal ||
                                             (ex.status && *ex.status != 0))) {
            rt.snap.last_turn_errored = true;
            rt.snap.last_error_code = "driver_exit";
            if (ex.signal) {
                rt.snap.last_error_message = "Driver stopped with signal " + std::to_string(*ex.signal) + ".";
            } else if (ex.status && *ex.status != 0) {
                rt.snap.last_error_message = "Driver exited with status " + std::to_string(*ex.status) + ".";
            } else {
                rt.snap.last_error_message = "Driver stopped while a turn or background work was open.";
            }
        }
        rt.snap.return_carried = false;
        Status ps = persist_session(rt.snap);
        if (!ps.is_ok()) return ps;
        // A finished turn can leave work waiting. It can now start on a fresh driver.
        return drain_queue_internal(rt, now_ms);
    }
    return Status::ok();
}

std::string DriverSessionManager::launch_key(const SessionConfig& c) const {
    return launch_key(c, seat_is_admin(c.ai_name));
}

std::string DriverSessionManager::launch_key(const SessionConfig& c, bool admin) const {
    // Length-prefixed fields, so no value can imitate a boundary.
    std::string k;
    auto add = [&](std::string_view v) {
        k += std::to_string(v.size());
        k += ':';
        k.append(v.data(), v.size());
    };
    auto add_list = [&](const std::vector<std::string>& vs) {
        add(std::to_string(vs.size()));
        for (const auto& v : vs) add(v);
    };
    add(admin ? "admin" : "walled");
    add(server_guid_);
    add(c.session_id);
    add(std::to_string(clamp_max_subagents(c.max_subagents)));
    add(c.ai_name);
    add(harness_name(c.harness));
    add(c.binary);
    add(c.account_home);
    add(c.project_dir);
    add(c.memory_dir);
    add(c.limited ? "1" : "0");
    add(c.include_project_tools ? "1" : "0");
    add_list(c.read_dirs);
    add_list(c.keep_out);
    add_list(c.deny_write);
    add(c.net_tcp.has_value() ? "net_tcp" : "default");
    if (c.net_tcp.has_value()) add_list(*c.net_tcp);
    return k;
}

void DriverSessionManager::stop_for_wall_change(Runtime& rt) {
    if (rt.proc) {
        (void)rt.proc->terminate(true);
        rt.proc.reset();
    }
    rt.started_key.clear();
    const bool had_open = (rt.snap.open_turn != 0);
    const bool had_work = had_open || rt.snap.child_count > 0;
    reset_dead_driver(rt);
    rt.snap.durable_live = false;
    rt.snap.driver_down = false;
    rt.snap.return_carried = false;
    if (had_work && !faults_.drop_turn_return_on_crash) {
        if (had_open || rt.snap.return_owed == 0) ++rt.snap.return_owed;
        rt.snap.last_return_notice = "RETURNED: your driver was restarted because what its wall depends on changed.";
    }
    (void)persist_session(rt.snap);
}

void DriverSessionManager::reset_dead_driver(Runtime& rt) {
    rt.goal_request = 0;
    rt.native_goal_turn = 0;
    rt.codex_goal = {};
    rt.closing_since_ms.reset();
    rt.closing_polls = 0;
    rt.codex_boot = Runtime::CodexBoot::Ready;
    rt.codex_boot_reaping = false;
    seal_growing_internal(rt, false);
    rt.snap.driver_alive = false;
    rt.snap.durable_live = false;
    rt.snap.open_turn = 0;
    rt.snap.open_turn_is_peer = false;
    rt.snap.open_turn_is_wake = false;
    rt.snap.growing_continuing = false;
    rt.snap.pending_steers.clear();
    rt.snap.in_flight_steers.clear();
    rt.snap.mcp_wait_active = false;
    rt.snap.mcp_wait_nonce.clear();
    rt.snap.mcp_wait_tool.clear();
    rt.snap.child_count = 0;
    rt.snap.child_labels.clear();
    rt.snap.child_models.clear();
    rt.snap.child_efforts.clear();
    rt.adapter = std::make_unique<HarnessAdapter>(rt.snap.config.harness);
    configure_adapter_context(rt);
}

Status DriverSessionManager::handle_driver_crash(const std::string& session_id, std::string reason) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (rt.proc) {
        (void)rt.proc->terminate(true);
        rt.proc.reset();
    }
    const bool had_open = (rt.snap.open_turn != 0);
    const bool had_work = had_open || rt.snap.child_count > 0 || rt.snap.durable_live;
    reset_dead_driver(rt);
    rt.snap.driver_down = true;
    rt.snap.return_carried = false;
    if (had_work && !faults_.drop_turn_return_on_crash) {
        if (had_open || rt.snap.return_owed == 0) ++rt.snap.return_owed;
        rt.snap.last_return_notice = scrub_text("RETURNED: " + reason + ".");
    } else if (faults_.drop_turn_return_on_crash) {
        rt.snap.return_owed = 0;
    }
    if (had_work && !rt.snap.last_turn_errored) {
        rt.snap.last_turn_errored = true;
        rt.snap.last_error_code = "driver_crash";
        rt.snap.last_error_message = "Driver stopped unexpectedly.";
    }
    return persist_session(rt.snap);
}

Status DriverSessionManager::admin_start(const std::string& session_id, bool requester_is_admin,
                                         std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;

    if (!faults_.allow_admin_start_zero_quota) {
        AdminStartCheckInput chk;
        chk.is_requester_admin = requester_is_admin;
        // Prompts queued with no turn open (an earlier open failed) are something to start, driver down or not.
        chk.driver_down = rt.snap.driver_down || (rt.snap.open_turn == 0 && !rt.snap.queue.empty());
        chk.sign_in_held = rt.snap.sign_in_held;
        chk.credits_out = rt.snap.credits.holds(now_ms, account_has_fallback_credits(
                                                            rt.snap.config.harness,
                                                            rt.snap.config.account_has_fallback)) ||
                          rt.snap.credits.out();
        chk.reset_at_s = rt.snap.credits.reset_at();
        chk.harness = rt.snap.config.harness;
        chk.account_has_fallback = rt.snap.config.account_has_fallback;
        chk.model = rt.snap.config.model;
        if (rt.snap.meter.has_value()) chk.quota = rt.snap.meter->quota;

        Status cs = can_admin_start(chk);
        if (!cs.is_ok()) return cs;
    }

    rt.snap.driver_down = false;
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) return ps;

    return drain_queue_internal(rt, now_ms);
}

Status DriverSessionManager::check_session_credit_reset(const std::string& session_id,
                                                        std::uint64_t now_ms, bool& woke) {
    woke = false;
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    if (now_ms > 0) last_now_ms_ = now_ms;
    Runtime& rt = it->second;
    if (!rt.snap.credits.check_reset_auto_wake(now_ms, rt.snap.config.harness,
                                              rt.snap.config.account_has_fallback)) {
        return Status::ok();
    }
    if (!rt.snap.sign_in_held) rt.snap.driver_down = false;
    woke = true;
    if (rt.snap.wake_pending && rt.snap.open_turn == 0 && !rt.snap.sign_in_held &&
        stop_rule::opensByItself(rt.snap.stopped_by_person)) {
        return open_turn_internal(rt, "Credits have reset; resuming queued/pending work.",
                                  true, now_ms, nullptr);
    }
    return persist_session(rt.snap);
}

std::vector<std::string> DriverSessionManager::check_reset_auto_wakes(std::uint64_t now_ms) {
    if (now_ms > 0) last_now_ms_ = now_ms;
    std::vector<std::string> woke;
    const std::uint64_t now_s = now_ms / 1000ULL;
    std::vector<std::string> expired_accounts;
    (void)CreditsBook::expire(store_, now_s, &expired_accounts);

    for (auto& [sid, rt] : sessions_) {
        bool reset = false;
        const Status status = check_session_credit_reset(sid, now_ms, reset);
        if (reset) {
            if (status.is_ok()) woke.push_back(sid);
        } else if (rt.snap.open_turn == 0 && !rt.snap.queue.empty()) {
            const std::uint64_t before_turn = rt.snap.open_turn;
            if (drain_queue_internal(rt, now_ms).is_ok() && rt.snap.open_turn != before_turn) {
                woke.push_back(sid);
            }
        }
    }
    return woke;
}

std::string DriverSessionManager::health_report(const std::string& session_id,
                                                const std::vector<std::pair<std::string, std::string>>& drops,
                                                const HealthBusStatus& bus, std::string_view capacity) const {
    auto it = sessions_.find(session_id);
    const std::optional<SessionMeter> meter = (it == sessions_.end()) ? std::nullopt : it->second.snap.meter;
    return health_text(drops, bus, capacity, meter);
}

Status DriverSessionManager::apply_antigravity_quota_json(const std::string& session_id,
                                                            std::string_view quota_json, std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    std::vector<proto::Quota> rows;
    Status ps = parse_antigravity_quota_json(quota_json, now_ms, rows);
    if (!ps.is_ok()) return ps;
    for (const auto& q : rows) {
        Status as = apply_driver_message(it->second, q, now_ms);
        if (!as.is_ok()) return as;
    }
    return persist_session(it->second.snap);
}

std::string DriverSessionManager::usage_report(const std::string& session_id) const {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return {};
    const auto& s = it->second.snap;
    if (s.config.account.empty()) return {};
    return format_usage_report(s.config.harness, s.meter);
}

Status DriverSessionManager::seal_growing_text(const std::string& session_id) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    seal_growing_internal(it->second, it->second.snap.open_turn != 0);
    return persist_session(it->second.snap);
}

Status DriverSessionManager::append_mid_turn_notice(const std::string& session_id, std::string notice_text) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (!faults_.allow_unsealed_notice_order) {
        // Seal visible text now. The redactor keeps its unfinished suffix
        // across the notice and reports where the cut lands once it is safe.
        const auto previous_size = rt.snap.transcript.size();
        const bool open = rt.snap.open_turn != 0;
        seal_growing_internal(rt, open);
        if (open && rt.turn_redactor && rt.turn_redactor->mark_cut()) {
            rt.notice_cuts.push_back({rt.snap.transcript.size(), rt.snap.transcript.size() != previous_size, {},
                                      rt.snap.open_turn_is_peer});
        }
    }
    rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
        SessionSnapshot::TranscriptItem::Kind::Notice, rt.snap.open_turn, scrub_text(notice_text)});
    return persist_session(rt.snap);
}

Status DriverSessionManager::apply_model_effort_command(const std::string& session_id, bool model_command,
                                                        std::string_view model, std::string_view effort) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    auto& cfg = rt.snap.config;
    if (model.empty() && effort.empty()) {
        const auto& current = model_command ? cfg.model : cfg.effort;
        return append_mid_turn_notice(session_id, std::string(model_command ? "Model: " : "Effort: ") +
                                      (current.empty() ? "default" : current));
    }

    const std::string previous_model = cfg.model;
    const std::string previous_effort = cfg.effort;
    if (!model.empty()) cfg.model = scrub_text(model);
    if (!effort.empty()) cfg.effort = scrub_text(effort);
    else if (cfg.model != previous_model) cfg.effort.clear();

    // A successful setting change is silent. Keep the command boundary for streaming text.
    auto previous_text = rt.snap.growing_text;
    const auto previous_continuing = rt.snap.growing_continuing;
    const auto previous_transcript_size = rt.snap.transcript.size();
    const auto status = seal_growing_text(session_id);
    if (!status.is_ok()) {
        cfg.model = previous_model;
        cfg.effort = previous_effort;
        rt.snap.growing_text = std::move(previous_text);
        rt.snap.growing_continuing = previous_continuing;
        rt.snap.transcript.resize(previous_transcript_size);
        return status;
    }
    if (rt.adapter) rt.adapter->set_parent_model_effort(cfg.model, cfg.effort);
    return status;
}

// The same snapshot supplies the session cursor and /agents. A parked parent
// contributes no row, even when its background workers are still running.
static std::string agents_report(const SessionSnapshot& snap, const HarnessAdapter* adapter,
                                 const store::Store& store) {
    // v1 Hub caps the report at 4096 agents including the parent. Only the
    // first 1024 child descriptions are carried. Count the remainder as unknown.
    constexpr std::uint32_t report_limit = 4096;
    const std::uint32_t parents = snap.open_turn ? 1u : 0u;
    const auto count = std::min(snap.child_count, report_limit - parents);
    std::vector<agents_table::Run> children;
    const auto described = std::min<std::size_t>(count, proto::kMaxChildLabels);
    children.reserve(described);
    for (std::size_t i = 0; i < described; ++i) {
        agents_table::Run run{};
        if (i < snap.child_models.size()) run.model = snap.child_models[i];
        if (i < snap.child_efforts.size()) run.effort = snap.child_efforts[i];
        children.push_back(run);
    }

    const auto harness = snap.config.harness;
    std::vector<std::string> order;
    std::map<std::string, std::string> defaults;
    if (adapter) {
        order = adapter->offered_models();
        defaults = adapter->default_efforts();
    }
    // Only use local catalog data. A missing catalog must never block the command.
    std::optional<HarnessCatalog> catalog;
    if ((parents || count) && ModelCatalogStore::load(store, harness, snap.config.account, catalog).is_ok() && catalog) {
        const bool use_order = order.empty();
        for (const auto& entry : catalog->models) {
            if (use_order) order.push_back(entry.id);
            if (!entry.default_effort.empty()) defaults.emplace(entry.id, entry.default_effort);
        }
    }
    const auto model = adapter ? adapter->effective_parent_model() : snap.config.model;
    const auto effort = adapter && (harness == Harness::Muse || harness == Harness::Antigravity)
        ? adapter->effective_parent_effort() : snap.config.effort;
    return agents_table::format(harness_name(harness), {model, effort}, parents, count, children, defaults, order);
}

Status DriverSessionManager::submit_user_command(const std::string& session_id, std::string command_text,
                                                 std::string* notice_out) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    std::string notice;
    const auto start = command_text.find_first_not_of(" \t\r\n\f\v");
    const auto end = command_text.find_first_of(" \t\r\n\f\v", start);
    const std::string_view verb = start == std::string::npos ? std::string_view{} :
        std::string_view(command_text).substr(start, end - start);
    std::string lower_verb(verb);
    for (char& c : lower_verb) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }

    if (verb == "/goal") {
        const auto args = std::string_view(command_text).substr(std::min(end, command_text.size()));
        const auto before = rt.snap.transcript.size();
        auto result = goal_command(session_id, args, last_now_ms_);
        if (notice_out) {
            notice_out->clear();
            if (rt.snap.transcript.size() > before &&
                rt.snap.transcript.back().kind == SessionSnapshot::TranscriptItem::Kind::Notice)
                *notice_out = rt.snap.transcript.back().text;
        }
        return result;
    }
    if (verb == "/restart" && command_text.find_first_not_of(" \t\r\n\f\v", end) == std::string::npos) {
        std::string answer;
        Status rs = restart_driver(session_id, true, 0, &answer);
        if (!rs.is_ok()) return rs;
        Status as = append_mid_turn_notice(session_id, answer);
        if (notice_out) *notice_out = answer;
        return as;
    }

    // Keep these verbs in sync with the desktop route in scripts/views/workspace.star.
    if (verb == "/restart") {
        notice = "Use /restart on its own to restart this AI's driver, or /restart window to restart this window.";
    } else if (lower_verb == "/upgrade" || lower_verb == "/extra-usage" || lower_verb == "/buy" ||
        lower_verb == "/billing" || lower_verb == "/subscribe" || lower_verb == "/purchase" ||
        lower_verb == "/top-up" || lower_verb == "/topup") {
        notice = "nexus never buys usage, changes a plan or turns extra usage on. "
                 "Do that in the provider's own settings, outside nexus.";
    } else if (verb == "/update" && command_text.find_first_not_of(" \t\r\n\f\v", end) == std::string::npos) {
        auto status = ModelCatalogStore::mark_all_due(store_);
        if (!status.is_ok()) return status;
        notice = "Model catalogs will refresh when each driver next starts.";
    } else if (verb == "/agents") {
        notice = agents_report(rt.snap, rt.adapter.get(), store_);
    } else if (verb == "/usage") {
        notice = usage_report(session_id);
        if (notice.empty()) {
            std::fprintf(stderr, "nexus drivers[%s]: /usage: no usage percentage known; no card shown\n",
                         session_id.c_str());
            if (notice_out) notice_out->clear();
            return seal_growing_text(session_id);
        }
    } else if (verb == "/model" || verb == "/effort") {
        const bool model_command = verb == "/model";
        constexpr auto space = " \t\r\n\f\v";
        const auto first = command_text.find_first_not_of(space, end);
        const auto split = command_text.find_first_of(space, first);
        const auto second = command_text.find_first_not_of(space, split);
        const auto last = command_text.find_first_of(space, second);
        if ((!model_command && second != std::string::npos) ||
            command_text.find_first_not_of(space, last) != std::string::npos) {
            notice = model_command ? "Use /model [model [effort]]" : "Use /effort [effort]";
        } else if (first == std::string::npos) {
            const auto& current = model_command ? rt.snap.config.model : rt.snap.config.effort;
            notice = std::string(model_command ? "Model: " : "Effort: ") + (current.empty() ? "default" : current);
        } else {
            const auto arg = command_text.substr(first, split - first);
            const auto extra = second == std::string::npos ? std::string{} : command_text.substr(second, last - second);
            if (notice_out) notice_out->clear();
            return apply_model_effort_command(session_id, model_command, model_command ? arg : "",
                                              model_command ? extra : arg);
        }
    } else if (command_text == "/signin" || command_text == "/resume-sign-in") {
        Status rs = resume_after_sign_in(session_id);
        if (!rs.is_ok()) return rs;
        notice = "Sign-in hold cleared; session ready.";
    } else if (command_text == "/info" || command_text.rfind("/info ", 0) == 0) {
        notice = "**Session info**\n- **AI:** " + rt.snap.config.ai_name + "\n- **Harness:** " +
                 std::string(harness_name(rt.snap.config.harness));
    } else {
        notice = "Executed `" + command_text + "`";
    }
    notice = scrub_text(notice);
    Status as = append_mid_turn_notice(session_id, notice);
    if (!as.is_ok()) return as;
    if (notice_out) *notice_out = std::move(notice);
    return Status::ok();
}

Status DriverSessionManager::feed_raw_chunk(const std::string& session_id, proto::LineReader& reader,
                                            std::string_view chunk, std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (rt.codex_boot_reaping) return Status::ok();
    std::vector<proto::DriverMessage> evs;
    evs.reserve(4);
    const std::size_t dropped_before = reader.dropped_oversized_lines();
    Status cb_err = Status::ok();
    Status scan_st = reader.scan(chunk, [&](std::string_view line) {
        if (rt.codex_boot != Runtime::CodexBoot::Ready) {
            Status bs = advance_codex_boot(rt, line, now_ms);
            if (bs.is_ok() && rt.codex_boot == Runtime::CodexBoot::Ready)
                bs = drain_queue_internal(rt, now_ms);
            if (!bs.is_ok()) cb_err = bs;
            return bs;
        }
        evs.clear();
        bool consumed;
        if (read_catalog_reply(rt, line, now_ms)) return Status::ok();
        auto goal = read_goal_report(rt, line, consumed);
        if (!goal.is_ok()) cb_err = goal;
        if (!goal.is_ok() || consumed) return goal;
        Status fs = rt.adapter->feed_vendor_line(line, rt.snap.open_turn, evs, now_ms);
        if (!fs.is_ok()) {
            std::fprintf(stderr, "nexus drivers[%s]: skipped unparseable stdout line: %s\n",
                         session_id.c_str(), fs.message().c_str());
            return Status::ok();
        }
        for (const auto& ev : evs) {
            Status as = apply_driver_message(rt, ev, now_ms);
            if (!as.is_ok()) {
                cb_err = as;
                return as;
            }
        }
        if (rt.snap.open_turn != 0) {
            Status ps = push_pending_steers(rt, now_ms);
            if (!ps.is_ok()) {
                cb_err = ps;
                return ps;
            }
        }
        sync_steer_tracking(rt);
        return Status::ok();
    });
    const std::size_t dropped_now = reader.dropped_oversized_lines() - dropped_before;
    if (dropped_now > 0) {
        std::fprintf(stderr, "nexus drivers[%s]: discarded %zu oversized stdout line(s)\n",
                     session_id.c_str(), dropped_now);
    }
    if (!cb_err.is_ok()) return cb_err;
    if (dropped_now > 0) {
        if (rt.snap.open_turn != 0) {
            const std::string msg = "driver output line exceeded 1 MiB limit and was dropped";
            proto::Error err;
            err.cause = msg;
            err.turn = rt.snap.open_turn;
            err.code = proto::ErrorCode::Other;
            Status as = apply_driver_message(rt, err, now_ms);
            if (!as.is_ok()) return as;
        }
        return Status::ok();
    }
    return scan_st;
}

Status DriverSessionManager::apply_catalog(const std::string& session_id, const HarnessCatalog& cat) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    if (it->second.adapter) it->second.adapter->apply_catalog_for_agents(cat);
    return Status::ok();
}

SessionActivity DriverSessionManager::session_activity(const std::string& session_id, std::uint64_t now_ms) const {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return SessionActivity::Down;
    const SessionSnapshot& s = it->second.snap;
    if (s.child_count > 0) return SessionActivity::Working;
    if (s.open_turn != 0) return SessionActivity::Busy;
    const bool fallback = account_has_fallback_credits(s.config.harness, s.config.account_has_fallback);
    const bool credits_out = s.credits.out() && !fallback;
    // v1.0.44 (453d6804): passive wakes held behind Out of credits MUST NOT report Busy! Nor while stopped by the
    // person (stop_rule.h pendingShowsWork): what only waits shows grey.
    if (stop_rule::pendingShowsWork(s.stopped_by_person, credits_out) && !s.driver_down && !s.sign_in_held &&
        !s.turn_errored) {
        if ((s.wake_pending || !s.queue.empty() || !s.goal.empty()) &&
            s.credits.can_auto_send(now_ms, s.config.harness, s.config.account_has_fallback)) {
            return SessionActivity::Busy;
        }
    }
    if (s.driver_down || s.sign_in_held || s.turn_errored || credits_out) return SessionActivity::Down;
    return SessionActivity::Idle;
}

SessionActivity DriverSessionManager::shown_activity(const std::string& session_id, std::uint64_t now_ms) const {
    const SessionActivity a = session_activity(session_id, now_ms);
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return a;
    const SessionSnapshot& s = it->second.snap;
    if (!s.credits.out() || account_has_fallback_credits(s.config.harness, s.config.account_has_fallback)) {
        return a;
    }
    const bool broken = s.sign_in_held || s.turn_errored || s.return_owed > 0;
    return (a == SessionActivity::Down && !broken) ? SessionActivity::Idle : a;
}

bool DriverSessionManager::all_turns_quiet(Harness harness) const {
    for (const auto& [_, rt] : sessions_) {
        if (rt.snap.config.harness == harness && rt.snap.open_turn != 0) return false;
    }
    return true;
}

} // namespace nexus::app::drivers
