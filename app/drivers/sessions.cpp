#include <cerrno>
#include <cstdio>
#include "sessions.h"
#include "sync/session_called.h"
#include "fresh_summary.h"
#include "login_words.h"
#include "startup_text.h"
#include "grok_batches.h"
#include "muse_resume_read.h"
#include "peer_start.h"
#if !defined(_WIN32)
#include <signal.h>
#include <unistd.h>
#endif
#include "common/stop_rule.h"
#include "common/structural_scan.h"
#include "give_back.h"
#include "driver_messages.h"
#include "fresh_summary.h"
#include "tool_line.h"

#include "json.h"
#include "rooms.h"
#include "turn_end_undo.h"

#include <algorithm>
#include <exception>
#include <filesystem>
#include <limits>
#include <set>
#include <utility>

namespace nexus::app::drivers {

namespace {

std::string session_working_dir(const SessionConfig& cfg) {
    return driver_working_dir(cfg.harness, cfg.account_home, cfg.project_dir, cfg.session_id, cfg.include_project_tools);
}

// The first person line already in the session, when no prompt name is held. The line being sent is used only when
// the transcript has none that can name it. A slash command, a peer line and the session goal are not names. The
// opening is skipped only when it is the first of what remains.
store::Status note_first_person_name(store::Store& store, const SessionSnapshot& snap, std::string_view present) {
    const std::string& session_id = snap.config.session_id;
    sync::CalledNames names;
    if (!sync::load_called_names(store, session_id, names)) return store::Status::ok();
    if (!names.prompt_kept && !names.prompt_decided) {
        bool first = true;
        for (const auto& item : snap.transcript) {
            if (item.kind != SessionSnapshot::TranscriptItem::Kind::UserPrompt || item.peer) continue;
            const auto text = sync::trim_session_name(item.text);
            if (text.empty() || text.front() == '/') continue;
            if (!snap.goal.empty() && text == snap.goal) continue;
            if (first) {
                first = false;
                if (sync::text_is_opening(text, sync::opening_of(names))) continue;
            }
            const auto kept = sync::kept_session_name(text);
            if (kept.empty()) continue;
            names.prompt = kept;
            names.prompt_decided = true;
            names.prompt_kept = true;
            return sync::write_called_names(store, session_id, names);
        }
        if (!first) {
            names.prompt_decided = true;
            names.prompt.clear();
            names.prompt_kept = false;
            return sync::write_called_names(store, session_id, names);
        }
    }
    return sync::note_prompt_session_name_once(store, session_id, present);
}


std::string antigravity_tab_room(const SessionConfig& cfg) {
    return driver_tab_room(cfg.harness, cfg.session_id, cfg.include_project_tools);
}

// The request a harness's session open is (v1's names, for the boot's failure sentence).
std::string open_method(Harness h, bool loading) {
    switch (h) {
        case Harness::Grok:
        case Harness::Antigravity: return loading ? "session/load" : "session/new";
        case Harness::Muse: return loading ? "session/resume" : "session/start";
        case Harness::Codex: return loading ? "thread/resume" : "thread/start";
        case Harness::Claude:
        case Harness::Mock: break;
    }
    return "initialize";
}
// The wake's prompt when the driver says its children ended with no summary of them: v1's words for that wake
// (drivers/rpc/nexus_rpc/wake.json "empty"), what the harness's turn is given, never shown to the person.
constexpr std::string_view kChildrenFinishedWake = "Sub-agents finished.";
constexpr char kUnconfirmedSelfTimer[] =
    "Nexus restarted and could not confirm delivery of a scheduled self-wake. The wake may already have been delivered.";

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

bool os_pid_is_alive(std::int64_t pid) noexcept {
#if !defined(_WIN32)
    if (pid <= 1) return false;
    return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
#else
    (void)pid;
    return false;
#endif
}

std::int64_t handover_pid(const HandoverProcessState& state) {
    if (state.held_process && *state.held_process) return (*state.held_process)->pid();
    return state.pid;
}

JsonValue::Object transcript_item_json(const SessionSnapshot::TranscriptItem& ti) {
    JsonValue::Object to;
    const char* ks = "notice";
    switch (ti.kind) {
        case SessionSnapshot::TranscriptItem::Kind::UserPrompt: ks = "user"; break;
        case SessionSnapshot::TranscriptItem::Kind::AiText: ks = "ai"; break;
        case SessionSnapshot::TranscriptItem::Kind::Notice: ks = "notice"; break;
        case SessionSnapshot::TranscriptItem::Kind::Tool: ks = "tool"; break;
        case SessionSnapshot::TranscriptItem::Kind::Bus: ks = "bus"; break;
    }
    to["kind"] = ks;
    to["turn"] = JsonValue(ti.turn);
    to["text"] = ti.text;
    if (ti.peer) to["peer"] = true;
    if (ti.at_ms != 0) to["at_ms"] = JsonValue(ti.at_ms);
    if (ti.continues || ti.block_known) to["continues"] = ti.continues;     // said to be false only where it is known
    if (ti.answer) to["answer"] = true;
    if (ti.compaction) to["compaction"] = true;
    if (ti.goal_command) to["goal_command"] = true;
    if (ti.detail_start != 0) to["detail_start"] = JsonValue(static_cast<std::uint64_t>(ti.detail_start));
    if (ti.account_email_end != 0)
        to["account_email_end"] = JsonValue(static_cast<std::uint64_t>(ti.account_email_end));
    if (!ti.source.empty()) to["source"] = ti.source;
    return to;
}

void seal_reply(SessionSnapshot& snap, bool cut) {
    const bool has_text = !snap.growing_text.empty() &&
                          (snap.growing_continuing || snap.growing_text.find_first_not_of(" \t\n\r") != std::string::npos);
    if (has_text) {
        SessionSnapshot::TranscriptItem reply{SessionSnapshot::TranscriptItem::Kind::AiText, snap.open_turn,
                                              std::move(snap.growing_text), snap.open_turn_is_peer};
        reply.continues = snap.growing_continuing;
        snap.transcript.push_back(std::move(reply));
    }
    snap.growing_text.clear();
    if (has_text || !cut) snap.growing_continuing = cut;
}

Bytes json_bytes(JsonValue::Object o) {
    const std::string dump = JsonValue(std::move(o)).dump();
    return Bytes(reinterpret_cast<const std::uint8_t*>(dump.data()),
                 reinterpret_cast<const std::uint8_t*>(dump.data()) + dump.size());
}

// Without its transcript, as the store keeps it (session_record.h), the word itself left out.
Bytes serialize_session(const SessionSnapshot& s, bool with_transcript,
                        const std::vector<SessionSnapshot::QueuedPrompt>& additional_queue = {},
                        bool save_pending_steers = true) {
    JsonValue::Object o;
    o["global_id"] = s.global_id;
    o["session_id"] = s.config.session_id;
    o["ai_name"] = s.config.ai_name;
    o["harness"] = std::string(harness_name(s.config.harness));
    o["account"] = s.config.account;
    o["account_has_fallback"] = s.config.account_has_fallback;
    if (s.config.api_billed) o["api_billed"] = true;
    o["binary"] = s.config.binary;
    o["account_home"] = s.config.account_home;
    o["project_dir"] = s.config.project_dir;
    if (!s.config.instance.empty()) o["instance"] = s.config.instance;
    o["memory_dir"] = s.config.memory_dir;
    o["memory_off"] = s.config.memory_off;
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
    if (s.open_turn != 0 && s.stopped_open_turn == s.open_turn) o["stopped_open_turn"] = JsonValue(s.stopped_open_turn);
    if (s.open_turn != 0 && s.take_queue_stopped_turn == s.open_turn)
        o["take_queue_stopped_turn"] = JsonValue(s.take_queue_stopped_turn);
    if (s.open_turn != 0 && s.opening_give != 0) o["opening_give"] = JsonValue(s.opening_give);
    o["vendor_session_id"] = s.vendor_session_id;
    o["durable_live"] = s.durable_live;
    o["driver_down"] = s.driver_down;
    // That background work runs, for the server after this one: it tells the AI to go on (v1 DriverState::working).
    if (s.child_count > 0) o["child_count"] = JsonValue(static_cast<std::uint64_t>(s.child_count));
    if (s.child_count > 0 && s.stopped_children) o["stopped_children"] = true;
    if (s.go_on_owed) o["go_on_owed"] = true;
    if (s.sign_in_go_on_owed) o["sign_in_go_on_owed"] = true;
    if (s.last_driver_pid > 1) o["last_driver_pid"] = JsonValue(static_cast<std::uint64_t>(s.last_driver_pid));
    if (s.next_account) {
        JsonValue::Object next;
        next["account"] = s.next_account->account;
        next["harness"] = std::string(harness_name(s.next_account->harness));
        next["binary"] = s.next_account->binary;
        next["account_home"] = s.next_account->account_home;
        next["model"] = s.next_account->model;
        next["effort"] = s.next_account->effort;
        next["limited"] = s.next_account->limited;
        next["api_billed"] = s.next_account->api_billed;
        o["next_account"] = JsonValue(std::move(next));
    }
    if (!s.account_request.empty()) o["account_request"] = s.account_request;
    if (s.closed) o["closed"] = true;
    if (s.declared_before != 0) o["declared_before"] = s.declared_before;
    if (s.summary_owed) o["summary_owed"] = true;
    if (s.summary_carried) o["summary_carried"] = true;
    if (!s.summary_text.empty()) o["summary_text"] = s.summary_text;
    if (!s.note_owed.empty()) o["note_owed"] = s.note_owed;
    if (s.told_turn != 0) {
        o["told_turn"] = JsonValue(s.told_turn);
        o["note_carried"] = JsonValue(s.note_carried);
    }
    if (s.last_turn_errored) {
        o["last_turn_errored"] = true;
        o["last_error_code"] = s.last_error_code;
        o["last_error_message"] = s.last_error_message;
    }
    if (s.last_exit_status) o["last_exit_status"] = JsonValue(*s.last_exit_status);
    o["sign_in_held"] = s.sign_in_held;
    o["stopped_by_person"] = s.stopped_by_person;
    o["await_person"] = s.await_person;
    o["wake_pending"] = s.wake_pending;
    if (!s.goal.empty()) o["goal"] = s.goal;
    if (s.goal_next_ms != 0) o["goal_next_ms"] = JsonValue(s.goal_next_ms);
    if (s.goal_clear_owed) o["goal_clear_owed"] = true;
    if (!s.held_wake.empty()) o["held_wake"] = s.held_wake;
    o["return_owed"] = JsonValue(static_cast<std::uint64_t>(s.return_owed));
    o["return_carried"] = s.return_carried;
    o["return_sent_count"] = JsonValue(static_cast<std::uint64_t>(s.return_sent_count));
    o["last_return_notice"] = s.last_return_notice;
    if (!s.ended.empty()) {
        JsonValue::Object e;
        e["lines"] = serialize_string_list(s.ended.lines);
        e["id"] = JsonValue(s.ended.id);
        e["turn"] = JsonValue(s.ended.turn);
        e["repeat"] = JsonValue(static_cast<std::uint64_t>(s.ended.repeat));
        e["later"] = serialize_string_list(s.ended.later);
        o["ended_work"] = JsonValue(std::move(e));
    }
    o["instructions_commit_sha"] = s.instructions_commit_sha;
    o["instructions_sha256"] = s.instructions_sha256;
    if (s.instructions_owed) o["instructions_owed"] = true;
    if (!s.vendor_session_dir.empty()) o["vendor_session_dir"] = s.vendor_session_dir;
    if (!s.former_dirs.empty()) o["former_dirs"] = serialize_string_list(s.former_dirs);
    if (s.instructions_carried) o["instructions_carried"] = true;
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
    if (s.growing_continuing) o["growing_continuing"] = true;
    if (with_transcript) {
        JsonValue::Array ta;
        for (const auto& ti : s.transcript) ta.emplace_back(transcript_item_json(ti));
        o["transcript"] = JsonValue(std::move(ta));
    }
    if (s.account_pinned) o["account_pinned"] = true;
    if (!s.limit.idle()) {
        JsonValue::Object limit;
        limit["waits"] = JsonValue(static_cast<std::uint64_t>(s.limit.waits));
        if (s.limit.of_model) limit["of_model"] = true;
        if (s.limit.request) limit["request"] = true;
        if (s.limit.model_switched) limit["model_switched"] = true;
        if (!s.limit.tried.empty()) limit["tried"] = serialize_string_list(s.limit.tried);
        o["limit"] = JsonValue(std::move(limit));
    }
    JsonValue::Array qa;
    const auto queued_json = [](const SessionSnapshot::QueuedPrompt& q) {
        JsonValue::Object qo;
        qo["text"] = q.text;
        qo["is_peer"] = q.is_peer;
        // An opener cannot be a wake. Keep this entry within the deferred marker's size.
        if (q.restored_opener) qo["opener"] = true;
        else qo["is_wake"] = q.is_wake;
        if (q.shown) qo["shown"] = true;
        if (q.bus_shown) qo["bus_shown"] = serialize_string_list(*q.bus_shown);
        if (q.bus_shown && !q.bus_ids.empty()) qo["bus_ids"] = serialize_string_list(q.bus_ids);
        if (!q.source.empty()) qo["source"] = q.source;
        if (q.command) qo["command"] = true;
        if (q.give != 0) qo["give"] = JsonValue(q.give);
        if (q.timer_only) qo["timer_only"] = true;
        if (q.replay_order != 0) qo["replay_order"] = JsonValue(q.replay_order);
        if (q.resumes_stopped_session) qo["resumes_stopped_session"] = true;
        if (q.unfinished) qo["unfinished"] = true;
        if (q.goes_on) qo["goes_on"] = true;
        return qo;
    };
    const auto append_queued = [&](const SessionSnapshot::QueuedPrompt& q) { qa.emplace_back(queued_json(q)); };
    if (s.open_turn != 0 && s.turn_request) {
        auto request = queued_json(*s.turn_request);
        request["turn"] = JsonValue(s.open_turn);
        o["turn_request"] = JsonValue(std::move(request));
    }
    for (const auto& q : s.queue) append_queued(q);
    for (const auto& q : additional_queue) append_queued(q);
    o["queue"] = JsonValue(std::move(qa));
    const auto save_gives = [&](const char* key, const std::vector<std::uint64_t>& gives) {
        if (gives.empty()) return;
        JsonValue::Array values;
        for (const auto give : gives) values.emplace_back(give);
        o[key] = JsonValue(std::move(values));
    };
    if (s.open_turn != 0 && !s.stopped_by_person && s.stopped_open_turn != s.open_turn) {
        // Keep room for the shown queue entry in the head. Never persist the wire
        // line: only the scrubbed text already displayed to the person can be retried.
        if (s.deferred_person_prompt) {
            JsonValue::Object held;
            held["turn"] = JsonValue(s.open_turn);
            held["text"] = s.deferred_person_prompt->text;
            held["shown"] = true;
            if (s.deferred_person_prompt->command) held["command"] = true;
            if (!s.deferred_person_prompt->source.empty()) held["source"] = s.deferred_person_prompt->source;
            if (s.deferred_person_prompt->unfinished) held["unfinished"] = true;
            if (s.deferred_person_prompt->resumes_stopped_session) held["resumes_stopped_session"] = true;
            o["deferred_person_prompt"] = JsonValue(std::move(held));
        } else if (s.deferred_bus_prompt) {
            JsonValue::Object held;
            held["turn"] = JsonValue(s.open_turn);
            held["text"] = s.deferred_bus_prompt->text;
            if (s.deferred_bus_prompt->unfinished) held["unfinished"] = true;
            o[s.deferred_bus_prompt->timer_only ? "deferred_timer_prompt" : "deferred_peer_prompt"] =
                JsonValue(std::move(held));
        } else if (s.deferred_write_turn == s.open_turn) {
            o["deferred_write_turn"] = JsonValue(s.open_turn);
            if (s.deferred_write_is_self_timer) o["deferred_write_is_self_timer"] = true;
        }
    }
    if (save_pending_steers && s.open_turn != 0 && s.stopped_open_turn != s.open_turn) {
        JsonValue::Array steers;
        for (const auto& steer : s.pending_steers) {
            if (!steer.recovery_text || (s.stopped_by_person && steer.person)) continue;
            JsonValue::Object item;
            item["text"] = *steer.recovery_text;
            item["person"] = steer.person;
            if (steer.give != 0) item["give"] = JsonValue(steer.give);
            // The first commit accepts the steer. Until its transcript commit, keep
            // the scrubbed entries so a cold open can finish showing them.
            if (steer.bus_shown) {
                if (steer.bus_shown->empty()) item["shown"] = true;
                else item["bus_shown"] = serialize_string_list(*steer.bus_shown);
                if (!steer.bus_shown->empty() && !steer.bus_ids.empty()) item["bus_ids"] = serialize_string_list(steer.bus_ids);
            }
            steers.emplace_back(std::move(item));
        }
        if (!steers.empty()) o["unwritten_steers"] = JsonValue(std::move(steers));
    }
    if (s.open_turn != 0) {
        save_gives("turn_gives", s.turn_gives);
        save_gives("unwritten_turn_gives", s.unwritten_turn_gives);
    }
    save_gives("cut_gives", s.cut_gives);
    save_gives("unwritten_cut_gives", s.unwritten_cut_gives);
    return json_bytes(std::move(o));
}

// The entries of what is shown of another AI's messages, each with the id of the message it shows.
std::vector<SessionSnapshot::TranscriptItem> bus_rows(const std::vector<std::string>& shown, const std::vector<std::string>& ids,
                                                      std::uint64_t turn, bool peer) {
    std::vector<SessionSnapshot::TranscriptItem> rows;
    for (std::size_t i = 0; i < shown.size(); ++i) {
        rows.push_back(SessionSnapshot::TranscriptItem{SessionSnapshot::TranscriptItem::Kind::Bus, turn, shown[i], peer});
        if (ids.size() == shown.size()) rows.back().source = ids[i];
    }
    return rows;
}

SessionSnapshot::TranscriptItem transcript_item_of(const JsonValue& item) {
    const auto ks = item.get_str("kind").value_or("notice");
    SessionSnapshot::TranscriptItem ti;
    if (ks == "user") ti.kind = SessionSnapshot::TranscriptItem::Kind::UserPrompt;
    else if (ks == "ai") ti.kind = SessionSnapshot::TranscriptItem::Kind::AiText;
    else if (ks == "tool") ti.kind = SessionSnapshot::TranscriptItem::Kind::Tool;
    else if (ks == "bus") ti.kind = SessionSnapshot::TranscriptItem::Kind::Bus;
    else ti.kind = SessionSnapshot::TranscriptItem::Kind::Notice;
    ti.turn = item.get_u64("turn").value_or(0);
    ti.text = item.get_str("text").value_or("");
    ti.peer = item.get_bool("peer").value_or(false);
    ti.at_ms = item.get_u64("at_ms").value_or(0);
    ti.time_unknown = ti.at_ms == 0;
    const auto continues = item.get_bool("continues");
    ti.continues = continues.value_or(false);
    ti.block_known = continues.has_value() && !*continues;
    ti.answer = item.get_bool("answer").value_or(false);
    ti.compaction = item.get_bool("compaction").value_or(false);
    ti.goal_command = item.get_bool("goal_command").value_or(false);
    // A mark past the text's end marks nothing (v1 src/server/durable.cpp).
    const auto mark = [&](const char* name) -> std::uint32_t {
        const auto at = item.get_u64(name).value_or(0);
        return at <= ti.text.size() ? static_cast<std::uint32_t>(at) : 0u;
    };
    ti.detail_start = mark("detail_start");
    ti.account_email_end = mark("account_email_end");
    ti.source = item.get_str("source").value_or("");
    return ti;
}

Status deserialize_session(ByteSpan raw, SessionSnapshot& out, bool* has_transcript = nullptr) {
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
    out.config.api_billed = doc.get_bool("api_billed").value_or(false);
    out.config.binary = doc.get_str("binary").value_or("");
    out.config.account_home = doc.get_str("account_home").value_or("");
    out.config.project_dir = doc.get_str("project_dir").value_or("");
    out.config.instance = doc.get_str("instance").value_or("");
    out.config.memory_dir = doc.get_str("memory_dir").value_or("");
    out.config.memory_off = doc.get_bool("memory_off").value_or(false);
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
    out.stopped_open_turn = doc.get_u64("stopped_open_turn").value_or(0);
    out.take_queue_stopped_turn = doc.get_u64("take_queue_stopped_turn").value_or(0);
    if (out.open_turn != 0) out.opening_give = doc.get_u64("opening_give").value_or(0);
    out.vendor_session_id = doc.get_str("vendor_session_id").value_or("");
    if (const auto* next = doc.get("next_account")) {
        const auto harness = parse_harness(next->get_str("harness").value_or(""));
        const auto account = next->get_str("account").value_or("");
        if (!harness || account.empty()) return Status::failed("invalid next_account");
        out.next_account = SessionSnapshot::NextAccount{account, *harness, next->get_str("binary").value_or(""),
                                                        next->get_str("account_home").value_or(""),
                                                        next->get_str("model").value_or(""),
                                                        next->get_str("effort").value_or(""),
                                                         next->get_bool("limited").value_or(true), next->get_bool("api_billed").value_or(false)};
    }
    out.account_request = doc.get_str("account_request").value_or("");
    out.account_pinned = doc.get_bool("account_pinned").value_or(false);
    if (const auto* limit = doc.get("limit")) {
        const auto waits = limit->get_u64("waits").value_or(0);
        if (waits > static_cast<std::uint64_t>(SessionSnapshot::Limit::Waits::Left)) return Status::failed("invalid limit");
        out.limit.waits = static_cast<SessionSnapshot::Limit::Waits>(waits);
        out.limit.of_model = limit->get_bool("of_model").value_or(false);
        out.limit.request = limit->get_bool("request").value_or(false);
        out.limit.model_switched = limit->get_bool("model_switched").value_or(false);
        if (const auto* tried = limit->get("tried")) {
            if (Status ts = deserialize_string_list(tried, "tried", out.limit.tried); !ts.is_ok()) return ts;
        }
    }
    if (const auto* asked = doc.get("turn_request"); asked && asked->get_u64("turn") == out.open_turn) {
        SessionSnapshot::QueuedPrompt request;
        request.text = asked->get_str("text").value_or("");
        request.is_peer = asked->get_bool("is_peer").value_or(true);
        request.is_wake = asked->get_bool("is_wake").value_or(false);
        request.command = asked->get_bool("command").value_or(false);
        request.timer_only = asked->get_bool("timer_only").value_or(false);
        request.unfinished = asked->get_bool("unfinished").value_or(false);
        request.shown = true;
        if (!request.text.empty()) out.turn_request = std::move(request);
    }
    out.closed = doc.get_bool("closed").value_or(false);
    out.declared_before = doc.get_u64("declared_before").value_or(0);
    // An older build of the window's line kept the text itself under this key.
    out.summary_text = doc.get_str("summary_text").value_or(doc.get_str("summary_owed").value_or(""));
    out.summary_owed = doc.get_bool("summary_owed").value_or(!out.summary_text.empty());
    out.summary_carried = doc.get_bool("summary_carried").value_or(false);
    out.note_owed = doc.get_str("note_owed").value_or("");
    out.told_turn = doc.get_u64("told_turn").value_or(0);
    out.note_carried = std::min<std::uint64_t>(doc.get_u64("note_carried").value_or(0), out.note_owed.size());
    out.durable_live = doc.get_bool("durable_live").value_or(false);
    out.driver_down = doc.get_bool("driver_down").value_or(false);
    out.child_count = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(doc.get_u64("child_count").value_or(0), std::numeric_limits<std::uint32_t>::max()));
    out.go_on_owed = doc.get_bool("go_on_owed").value_or(false);
    out.sign_in_go_on_owed = doc.get_bool("sign_in_go_on_owed").value_or(false);
    if (const auto lp = doc.get_u64("last_driver_pid")) out.last_driver_pid = static_cast<std::int64_t>(*lp);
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
    // A hold for a login is for this run only (v1 Hub::refused_, hub.h:1415, "never read from disk"): after a
    // restart the account counts as signed in until a driver refuses it again. The down mark it set goes with it, or
    // nothing would lift it.
    if (doc.get_bool("sign_in_held").value_or(false)) out.driver_down = false;
    out.sign_in_held = false;
    out.stopped_by_person = doc.get_bool("stopped_by_person").value_or(false);
    out.stopped_children = out.child_count != 0 &&
                           (doc.get_bool("stopped_children").value_or(false) || out.stopped_by_person ||
                            (out.open_turn != 0 && out.stopped_open_turn == out.open_turn));
    out.await_person = doc.get_bool("await_person").value_or(false);
    out.wake_pending = doc.get_bool("wake_pending").value_or(false);
    out.goal = doc.get_str("goal").value_or("");
    out.goal_next_ms = doc.get_u64("goal_next_ms").value_or(0);
    out.goal_clear_owed = doc.get_bool("goal_clear_owed").value_or(false);
    out.held_wake = doc.get_str("held_wake").value_or("");
    out.return_owed = static_cast<std::uint32_t>(doc.get_u64("return_owed").value_or(0));
    out.return_carried = doc.get_bool("return_carried").value_or(false);
    out.return_sent_count = static_cast<std::uint32_t>(doc.get_u64("return_sent_count").value_or(0));
    out.last_return_notice = doc.get_str("last_return_notice").value_or("");
    if (const JsonValue* e = doc.get("ended_work")) {
        if (Status es = deserialize_string_list(e->get("lines"), "ended_work", out.ended.lines); !es.is_ok()) return es;
        if (Status es = deserialize_string_list(e->get("later"), "ended_work", out.ended.later); !es.is_ok()) return es;
        out.ended.id = e->get_u64("id").value_or(0);
        out.ended.turn = e->get_u64("turn").value_or(0);
        out.ended.repeat = static_cast<std::uint8_t>(std::min<std::uint64_t>(e->get_u64("repeat").value_or(0), 2));
    }
    out.instructions_commit_sha = doc.get_str("instructions_commit_sha").value_or("");
    out.instructions_sha256 = doc.get_str("instructions_sha256").value_or("");
    out.instructions_owed = doc.get_bool("instructions_owed").value_or(false);
    out.vendor_session_dir = doc.get_str("vendor_session_dir").value_or("");
    if (Status fs = deserialize_string_list(doc.get("former_dirs"), "former_dirs", out.former_dirs); !fs.is_ok()) return fs;
    out.instructions_carried = doc.get_bool("instructions_carried").value_or(false);
    out.credits.restore(doc.get_bool("credits_out").value_or(false),
                        doc.get_u64("credits_reset_at").value_or(0),
                        doc.get_str("credits_account").value_or(""),
                        doc.get_u64("credits_last_woke").value_or(0));
    out.open_turn_is_peer = doc.get_bool("open_turn_is_peer").value_or(false);
    // A legacy record carries no proof. A write intent always precludes exact replay.
    if (out.open_turn != 0 && !out.stopped_by_person && out.stopped_open_turn != out.open_turn) {
        if (doc.get_u64("deferred_write_turn") == out.open_turn) {
            out.deferred_write_turn = out.open_turn;
            out.deferred_write_is_self_timer = doc.get_bool("deferred_write_is_self_timer").value_or(false);
        } else if (out.open_turn_is_peer) {
            const auto* timer = doc.get("deferred_timer_prompt");
            const auto* held = timer ? timer : doc.get("deferred_peer_prompt");
            if (held && held->get_u64("turn") == out.open_turn && (timer || out.opening_give == 0)) {
                if (auto text = held->get_str("text"); text && !text->empty()) {
                    out.deferred_bus_prompt = SessionSnapshot::QueuedPrompt{std::move(*text), true, false, true};
                    out.deferred_bus_prompt->timer_only = timer != nullptr;
                    out.deferred_bus_prompt->unfinished = held->get_bool("unfinished").value_or(false);
                    out.deferred_bus_prompt->restored_opener = timer == nullptr;
                }
            }
        } else if (const auto* held = doc.get("deferred_person_prompt");
                   held && held->get_u64("turn") == out.open_turn && held->get_bool("shown").value_or(false)) {
            if (auto text = held->get_str("text"); text && !text->empty()) {
                out.deferred_person_prompt = SessionSnapshot::QueuedPrompt{std::move(*text), false, false, true};
                out.deferred_person_prompt->command = held->get_bool("command").value_or(false);
                out.deferred_person_prompt->source = held->get_str("source").value_or("");
                out.deferred_person_prompt->restored_opener = true;
                out.deferred_person_prompt->unfinished = held->get_bool("unfinished").value_or(false);
                out.deferred_person_prompt->resumes_stopped_session = held->get_bool("resumes_stopped_session").value_or(false);
            }
        }
    }
    if (out.open_turn != 0 && out.stopped_open_turn != out.open_turn) {
        const auto* items = doc.get("unwritten_steers");
        if (items && items->as_array()) {
            for (const auto& item : *items->as_array()) {
                auto text = item.get_str("text");
                const auto person = item.get_bool("person");
                if (!text || !person || (out.stopped_by_person && *person)) continue;
                SessionSnapshot::PendingSteer steer;
                steer.text = std::move(*text);
                steer.person = *person;
                steer.give = item.get_u64("give").value_or(0);
                if (item.get_bool("shown").value_or(false)) {
                    steer.bus_shown.emplace();
                } else if (const auto* display = item.get("bus_shown")) {
                    Status shown = deserialize_string_list(display, "bus_shown", steer.bus_shown.emplace());
                    if (shown.is_ok()) shown = deserialize_string_list(item.get("bus_ids"), "bus_ids", steer.bus_ids);
                    if (!shown.is_ok()) return shown;
                }
                out.pending_steers.push_back(std::move(steer));
            }
        }
    }
    out.turn_answered = doc.get_bool("turn_answered").value_or(false);
    out.mcp_wait_active = doc.get_bool("mcp_wait_active").value_or(false);
    out.mcp_wait_nonce = doc.get_str("mcp_wait_nonce").value_or("");
    out.mcp_wait_tool = doc.get_str("mcp_wait_tool").value_or("");
    out.mcp_preempt_count = static_cast<std::uint32_t>(doc.get_u64("mcp_preempt_count").value_or(0));
    out.last_mcp_yield_notice = doc.get_str("last_mcp_yield_notice").value_or("");
    out.growing_text = doc.get_str("growing_text").value_or("");
    out.growing_continuing = doc.get_bool("growing_continuing").value_or(false);
    if (const JsonValue* ta = doc.get("transcript"); ta && ta->as_array()) {
        if (has_transcript) *has_transcript = true;
        for (const auto& item : *ta->as_array()) out.transcript.push_back(transcript_item_of(item));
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
                qp.shown = item.get_bool("shown").value_or(false);
                qp.command = item.get_bool("command").value_or(false);
                qp.give = item.get_u64("give").value_or(0);
                qp.timer_only = item.get_bool("timer_only").value_or(false);
                qp.replay_order = item.get_u64("replay_order").value_or(0);
                qp.resumes_stopped_session = item.get_bool("resumes_stopped_session").value_or(false);
                qp.goes_on = item.get_bool("goes_on").value_or(false);
                qp.restored_opener = !qp.is_wake && qp.shown && (!qp.is_peer || (qp.give == 0 && !qp.timer_only)) &&
                                     item.get_bool("opener").value_or(false);
                if (item.get("bus_shown") != nullptr) {
                    Status shown = deserialize_string_list(item.get("bus_shown"), "bus_shown", qp.bus_shown.emplace());
                    if (shown.is_ok()) shown = deserialize_string_list(item.get("bus_ids"), "bus_ids", qp.bus_ids);
                    if (!shown.is_ok()) return shown;
                }
                qp.command = item.get_bool("command").value_or(false);
                qp.source = item.get_str("source").value_or("");
                qp.unfinished = item.get_bool("unfinished").value_or(false);
                out.queue.push_back(std::move(qp));
            }
        }
    }
    const auto load_gives = [&](const char* key, std::vector<std::uint64_t>& gives) {
        const auto* array = doc.get(key);
        if (array == nullptr || array->as_array() == nullptr) return;
        for (const auto& item : *array->as_array()) {
            const auto give = item.as_u64().value_or(0);
            if (give != 0) gives.push_back(give);
        }
    };
    load_gives("turn_gives", out.turn_gives);
    load_gives("unwritten_turn_gives", out.unwritten_turn_gives);
    out.pending_steers.erase(std::remove_if(out.pending_steers.begin(), out.pending_steers.end(), [&](const auto& steer) {
        return steer.give != 0 &&
               (std::find(out.unwritten_turn_gives.begin(), out.unwritten_turn_gives.end(), steer.give) ==
                    out.unwritten_turn_gives.end() ||
                std::find(out.turn_gives.begin(), out.turn_gives.end(), steer.give) != out.turn_gives.end());
    }), out.pending_steers.end());
    load_gives("cut_gives", out.cut_gives);
    load_gives("unwritten_cut_gives", out.unwritten_cut_gives);
    return Status::ok();
}

void erase_give(std::vector<std::uint64_t>& gives, std::uint64_t give) {
    gives.erase(std::remove(gives.begin(), gives.end(), give), gives.end());
}

void forget_turn_give(SessionSnapshot& snap, std::uint64_t give) {
    erase_give(snap.turn_gives, give);
    erase_give(snap.unwritten_turn_gives, give);
}

auto replay_queue_position(std::deque<SessionSnapshot::QueuedPrompt>& queue, std::uint64_t order, bool restoring) {
    auto at = queue.begin();
    while (at != queue.end() && (at->is_wake || at->resumes_stopped_session || at->restored_opener)) ++at;
    // New chunks follow their siblings. An unwritten head goes back before them.
    while (at != queue.end() && (at->replay_order > order || (!restoring && at->replay_order == order))) ++at;
    return at;
}

void forget_queued_gives(SessionSnapshot& snap) {
    for (const auto& queued : snap.queue) {
        if (queued.give != 0) forget_turn_give(snap, queued.give);
    }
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
    bool holds_input() const override { return !buf_.empty() || pem_.active; }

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
            // The credential after such a word is held whole, whatever is in it: only all of it says whether it is one.
            std::size_t cred = buf_.size();
            while (cred > 0 && structural_scan::is_token_char(static_cast<unsigned char>(buf_[cred - 1]))) --cred;
            std::size_t blank = cred;
            while (blank > 0 && (buf_[blank - 1] == ' ' || buf_[blank - 1] == '\t')) --blank;
            std::size_t scheme = std::string::npos;
            for (const std::string_view word : {std::string_view("bearer"), std::string_view("basic")}) {
                if (blank < cred && cred < buf_.size() && blank >= word.size() && structural_scan::ci_match(buf_, blank - word.size(), word)) {
                    scheme = blank - word.size();
                }
            }
            if (scheme != std::string::npos && buf_.size() - scheme < 65536) {
                emit_len = scheme;
            } else if (after_auth) {
                emit_len = prev_start;
            } else if (hold_tail) {
                emit_len = tail_start;
            }
            if (emit_len == 0) return {};
            const std::string_view slice(buf_.data(), emit_len);
            const std::size_t pb = slice.rfind("-----BEGIN ");
            bool pem_closed = false;
            const bool at_end = emit_len == buf_.size();
            const bool opens_pem = (pb != std::string_view::npos &&
                pem_scan::scan_pem_span(slice, pb, pem_closed, at_end) == slice.size() - pb && !pem_closed);
            auto mapped = cuts_.prefix(emit_len);
            opts.before = gave_;
            std::string out = structural_scan::scrub_structural(slice, opts, mapped.empty() ? nullptr : &mapped, at_end);
            cuts_.consume(emit_len, mapped);
            if (opens_pem) pem_.enter();
            buf_.erase(0, emit_len);
            gave(out);
            return out;
        }
        opts.before = gave_;
        std::string all = std::move(buf_);
        buf_.clear();
        auto mapped = cuts_.prefix(all.size());
        std::string out = structural_scan::scrub_structural(all, opts, mapped.empty() ? nullptr : &mapped);
        cuts_.consume(all.size(), mapped);
        return out;
    }

    void gave(std::string_view out) {
        constexpr std::size_t kLast = 64;
        gave_.append(out.substr(out.size() - std::min(out.size(), kLast)));
        if (gave_.size() > kLast) gave_.erase(0, gave_.size() - kLast);
    }

    std::string buf_;
    std::string gave_;  // the last of what was given on, for a header's name before a credential that is still to come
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
        case proto::ErrorCode::AccountVerification: return "account-verification";
        case proto::ErrorCode::Other: return "other";
    }
    return "other";
}

// A report as v1 keeps it: at most kReportBytes (src/server/supervisor.cpp), never half a character.
std::string report_text(std::string s) {
    constexpr std::size_t kReportBytes = 1024;
    if (s.size() <= kReportBytes) return s;
    std::size_t end = kReportBytes;
    while (end > 0 && (static_cast<unsigned char>(s[end]) & 0xC0) == 0x80) --end;
    s.resize(end);
    return s;
}

// The harness's own requests, answered by its adapter as it read them (swap row 2.4): written at once, so no turn
// waits on an answer that never comes. A failed write is said; the driver's end is found as it always is.
void write_agent_replies(const std::string& session_id, HarnessAdapter& adapter, ProcessHandle* proc,
                         const std::function<std::string(std::string_view)>& redacted) {
    if (!adapter.has_agent_replies()) return;
    for (const auto& said : adapter.take_agent_request_log()) {
        std::string line = redacted(said);
        constexpr std::size_t kMost = 2000;
        if (line.size() > kMost) {
            std::size_t end = kMost;
            while (end > 0 && (static_cast<unsigned char>(line[end]) & 0xC0) == 0x80) --end;
            line.resize(end);
        }
        std::fprintf(stderr, "nexus drivers[%s]: %s\n", session_id.c_str(), line.c_str());
    }
    for (const auto& reply : adapter.take_agent_replies()) {
        if (!proc) return;
        Status ws = proc->write_line(reply);
        if (!ws.is_ok()) {
            std::fprintf(stderr, "nexus drivers[%s]: could not answer the harness's request: %s\n",
                         session_id.c_str(), ws.message().c_str());
            return;
        }
    }
}

} // namespace

Bytes encode_session_record(const SessionSnapshot& s) { return serialize_session(s, true); }

Status decode_session_record(ByteSpan raw, SessionSnapshot& out, bool* has_transcript) {
    if (has_transcript) *has_transcript = false;
    return deserialize_session(raw, out, has_transcript);
}

Bytes encode_session_head(const SessionSnapshot& s) { return serialize_session(s, false); }

Bytes encode_transcript_item(const SessionSnapshot::TranscriptItem& item) { return json_bytes(transcript_item_json(item)); }

Status decode_transcript_item(ByteSpan raw, SessionSnapshot::TranscriptItem& out) {
    JsonValue doc;
    const Status ps = parse_json(std::string(reinterpret_cast<const char*>(raw.data()), raw.size()), doc);
    if (!ps.is_ok()) return ps;
    if (!doc.is_object()) return Status::failed("a transcript entry is not a JSON object");
    out = transcript_item_of(doc);
    return Status::ok();
}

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
    Recovery recovery;
    std::uint64_t stop_deadline_next_turn;
    std::uint64_t stop_deadline_ms;
    bool end_after_stop;
    std::string unsent_prompt;
    std::string unsent_peer_text;
    std::shared_ptr<ToolNote> tool_note;
    bool finished_since_start = false;
    std::uint64_t unsent_peer_give;
    std::uint64_t unsent_peer_replay_order;
    std::optional<SessionSnapshot::QueuedPrompt> deferred_person_prompt;
    std::optional<SessionSnapshot::QueuedPrompt> deferred_bus_prompt;
    DriverSessionManager::Runtime::TakeQueue take;
    DriverSessionManager::Runtime::Settings settings;
    DriverSessionManager::Runtime::CatalogAsk catalog_ask;
    std::unique_ptr<HarnessAdapter> adapter;
    std::unique_ptr<TurnStreamRedactor> redactor;
    std::deque<Runtime::NoticeCut> cuts;
    // The driver's redacted stderr lines (row 2.12), as text: the successor's own redactor reads what comes next. A
    // detach is refused while the stderr redactor holds input, so nothing it held is lost or read anew mid-block.
    std::deque<std::string> stderr_lines;
    DriverJobs jobs;
    SessionSnapshot transient;

    static void copy_live_fields(SessionSnapshot& dst, const SessionSnapshot& src) {
        dst.child_count = src.child_count;
        dst.stopped_children = src.stopped_children;
        dst.child_labels = src.child_labels;
        dst.child_models = src.child_models;
        dst.child_efforts = src.child_efforts;
        dst.child_programs = src.child_programs;
        dst.loaded_from_dirty_tree = src.loaded_from_dirty_tree;
        dst.open_turn_is_wake = src.open_turn_is_wake;
        dst.turn_errored = src.turn_errored;
        dst.last_steer_sent_cancel = src.last_steer_sent_cancel;
        dst.growing_continuing = src.growing_continuing;
        dst.pending_steers = src.pending_steers;
        dst.peer_steers_sent = src.peer_steers_sent;
        dst.in_flight_steers = src.in_flight_steers;
        dst.untaken_steers = src.untaken_steers;
        dst.delivered_steers = src.delivered_steers;
        dst.refused_steers = src.refused_steers;
        dst.concurrent_steer_sent = src.concurrent_steer_sent;
        dst.meter = src.meter;
        dst.features = src.features;
    }

    DriverContinuation(Runtime& rt, std::int64_t process_id)
        : global_id(rt.snap.global_id), open_turn(rt.snap.open_turn), next_turn(rt.snap.next_turn),
          pid(process_id), next_req_id(rt.next_req_id), next_steer_id(rt.next_steer_id),
          discard_steers_for_turn(rt.discard_steers_for_turn), recovery(rt.recovery),
          stop_deadline_next_turn(rt.stop_deadline_next_turn), stop_deadline_ms(rt.stop_deadline_ms),
          end_after_stop(rt.end_after_stop),
          unsent_prompt(rt.unsent_prompt), unsent_peer_text(rt.unsent_peer_text),
          tool_note(rt.tool_note), finished_since_start(rt.finished_since_start),
          unsent_peer_give(rt.unsent_peer_give), unsent_peer_replay_order(rt.unsent_peer_replay_order),
          deferred_person_prompt(rt.snap.deferred_person_prompt),
          deferred_bus_prompt(rt.snap.deferred_bus_prompt),
          take(std::move(rt.take)),
          settings(std::move(rt.settings)),
          catalog_ask(std::move(rt.catalog_ask)),
          adapter(std::make_unique<HarnessAdapter>(*rt.adapter)),
          redactor(std::move(rt.turn_redactor)), cuts(std::move(rt.notice_cuts)) {
        jobs = std::exchange(rt.jobs, DriverJobs{});
        if (rt.stderr_tail) stderr_lines = rt.stderr_tail->take_lines();
        rt.stderr_tail.reset();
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
               deferred_person_prompt.has_value() == s.deferred_person_prompt.has_value() &&
               (!deferred_person_prompt || deferred_person_prompt->text == s.deferred_person_prompt->text) &&
               deferred_bus_prompt.has_value() == s.deferred_bus_prompt.has_value() &&
               (!deferred_bus_prompt || (deferred_bus_prompt->text == s.deferred_bus_prompt->text &&
                                         deferred_bus_prompt->timer_only == s.deferred_bus_prompt->timer_only)) &&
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
        rt.unsent_prompt = std::move(unsent_prompt);
        rt.unsent_peer_text = std::move(unsent_peer_text);
        rt.tool_note = std::move(tool_note);
        rt.finished_since_start = finished_since_start;
        rt.unsent_peer_give = unsent_peer_give;
        rt.unsent_peer_replay_order = unsent_peer_replay_order;
        rt.snap.deferred_person_prompt = std::move(deferred_person_prompt);
        rt.snap.deferred_bus_prompt = std::move(deferred_bus_prompt);
        rt.discard_steers_for_turn = discard_steers_for_turn;
        rt.take = std::move(take);
        rt.settings = std::move(settings);
        rt.catalog_ask = std::move(catalog_ask);
        rt.recovery = recovery;
        rt.stop_deadline_next_turn = stop_deadline_next_turn;
        rt.stop_deadline_ms = stop_deadline_ms;
        rt.end_after_stop = end_after_stop;
        rt.adapter = std::move(adapter);
        rt.turn_redactor = std::move(redactor);
        rt.notice_cuts = std::move(cuts);
        rt.jobs = std::move(jobs);
    }
    // The tail on the successor's redactor, with the lines kept before the handover.
    void install_stderr(Runtime& rt, std::unique_ptr<TurnStreamRedactor> fresh) {
        rt.stderr_tail.reset();
        if (stderr_lines.empty()) return;
        rt.stderr_tail = std::make_unique<StderrTail>(std::move(fresh), std::move(stderr_lines));
    }
};

bool DriverSessionManager::driver_not_ready(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return false;
    if (waits_to_start(it->second)) return true;
    if (!it->second.proc) return it->second.start_owed;
    return it->second.codex_boot != Runtime::CodexBoot::Ready || opener_waits(it->second) ||
           it->second.closing_since_ms.has_value() || login_changes(it->second) || turn_waits_for_network(it->second);
}

bool DriverSessionManager::boots_before_prompt(Harness h) {
    return h == Harness::Codex || h == Harness::Grok || h == Harness::Antigravity || h == Harness::Muse;
}

DriverSessionManager::~DriverSessionManager() {
    for (auto& kv : sessions_) flush_turn_redactor(kv.second);
    sweep_jobs(last_now_ms_, true);
}

void DriverSessionManager::park_at_shutdown(Runtime& rt, bool graceful) {
    end_grok_batch(rt, grok_batch::EndKind::Stop, grok_batch::kDriverStopped);
    if (!rt.proc) {
        // A proven zero-byte refusal can end the process before its reset commit succeeds.
        if (Status ps = checkpoint_output(rt); !ps.is_ok()) {
            log_line("session " + rt.snap.config.session_id + ": stop checkpoint was not stored: " + ps.message());
        }
        return;
    }
    // Seal text already accepted for the open turn, including any suffix held by the redactor.
    // The turn stays open in the record for recovery. Parking drains and discards unread stdout.
    if (graceful && rt.snap.open_turn != 0) seal_growing_internal(rt, false);
    park_stopped_driver(rt, last_now_ms_, graceful);
    reaping_.back().immediate_shutdown = !graceful;
    // TERM alone leaves the driver free to continue. Keep its live mark and pid until
    // the reap pass observes exit or the host accepts a force stop.
    if (Status ps = persist_shutdown_session(rt); !ps.is_ok()) {
        log_line("session " + rt.snap.config.session_id + ": stop checkpoint was not stored: " + ps.message());
    }
}

Status DriverSessionManager::persist_shutdown_session(Runtime& rt) {
    if (rt.snap.pending_steers.empty() && !rt.snap.deferred_person_prompt && !rt.snap.deferred_bus_prompt &&
        rt.unsent_peer_text.empty()) {
        return persist_session(rt.snap);
    }

    // The parked driver cannot take any more lines. The prompt awaiting its first write goes before its steers.
    const auto previous_queue = rt.snap.queue;
    const auto previous_pending = rt.snap.pending_steers;
    const auto previous_turn = rt.snap.open_turn;
    const auto previous_opening_give = rt.snap.opening_give;
    const auto previous_person = rt.snap.deferred_person_prompt;
    const auto previous_bus_prompt = rt.snap.deferred_bus_prompt;
    const auto previous_gives = rt.snap.turn_gives;
    const auto previous_unwritten = rt.snap.unwritten_turn_gives;
    const bool previous_instructions_owed = rt.snap.instructions_owed;
    const bool previous_instructions_carried = rt.snap.instructions_carried;
    const bool previous_return_carried = rt.snap.return_carried;
    const auto restore = [&] {
        rt.snap.queue = previous_queue;
        rt.snap.pending_steers = previous_pending;
        rt.snap.open_turn = previous_turn;
        rt.snap.opening_give = previous_opening_give;
        rt.snap.deferred_person_prompt = previous_person;
        rt.snap.deferred_bus_prompt = previous_bus_prompt;
        rt.snap.turn_gives = previous_gives;
        rt.snap.unwritten_turn_gives = previous_unwritten;
        rt.snap.instructions_owed = previous_instructions_owed;
        rt.snap.instructions_carried = previous_instructions_carried;
        rt.snap.return_carried = previous_return_carried;
    };
    const auto stage_prompt = [&] {
        if (rt.snap.open_turn == 0) return false;
        if (requeue_deferred_person_prompt(rt)) {
            rt.snap.deferred_person_prompt.reset();
        } else if (requeue_deferred_bus_prompt(rt)) {
            rt.snap.deferred_bus_prompt.reset();
        } else {
            if (rt.unsent_peer_text.empty()) return false;
            give_back_unsent_peer(rt.unsent_peer_text, rt.unsent_peer_give, rt.snap.queue, rt.unsent_peer_replay_order);
        }
        rt.snap.owe_cut_instructions();
        rt.snap.return_carried = false;
        return true;
    };
    const auto transfer_gives = [&](bool prompt_staged) {
        // Remove only attempts whose queued copies this same checkpoint will store. If some cannot fit,
        // leave the turn open so the bus still has their recovery evidence.
        forget_queued_gives(rt.snap);
        if (prompt_staged && rt.snap.pending_steers.empty() &&
            rt.snap.turn_gives.empty() && rt.snap.unwritten_turn_gives.empty() &&
            (rt.snap.child_count == 0 || rt.snap.stopped_children) && !rt.adapter->own_turn_running()) {
            rt.snap.open_turn = 0;
            rt.snap.opening_give = 0;
        }
    };
    // Transfer ownership before sizing and committing. A crash before the reap
    // must not restore both the queued copy and an unwritten steer for it.
    auto pending = std::exchange(rt.snap.pending_steers, {});
    for (auto& steer : pending) steer.text = scrub_text(steer.text);
    const bool stopped_turn = rt.snap.open_turn != 0 && rt.discard_steers_for_turn == rt.snap.open_turn;
    (void)give_back_steers(rt.snap, stopped_turn, {}, std::move(pending), harness_holds_goals(rt.snap.config.harness));
    bool prompt_staged = stage_prompt();
    transfer_gives(prompt_staged);
    const bool all_fit = encode_session_head(rt.snap).size() <= store::kMaxValueBytes;
    if (!all_fit) {
        // If possible, keep the earlier prompt as well as the existing queue, reply, and exit evidence.
        restore();
        // Keep a durable opener with its pending steers. Cold recovery puts it
        // ahead of them. A peer opener without a durable body still needs staging.
        prompt_staged = (rt.snap.pending_steers.empty() || !rt.unsent_peer_text.empty()) && stage_prompt();
        transfer_gives(prompt_staged);
        if (prompt_staged && encode_session_head(rt.snap).size() > store::kMaxValueBytes) {
            restore();
            prompt_staged = false;
        }
        log_line("session " + rt.snap.config.session_id +
                 ": not all unwritten work fit within the shutdown checkpoint's session record limit");
    }
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) {
        // The checkpoint on driver exit can try the same work again.
        restore();
        return ps;
    }
    if (all_fit || prompt_staged) {
        rt.snap.deferred_person_prompt.reset();
        rt.snap.deferred_bus_prompt.reset();
        rt.unsent_peer_text.clear();
        rt.unsent_peer_give = 0;
        rt.unsent_peer_replay_order = 0;
    }
    return ps;
}

void DriverSessionManager::store_driver_end(Runtime& rt, const ProcessHandle& driver) {
    // An ordinary stop sees each driver end, and stores it (v1 Supervisor::exited): the next start owes the AI
    // no "unknown" and does not show it down. A turn it cut stays open in the record, for that start to return.
    rt.snap.driver_alive = false;
    rt.snap.durable_live = false;
    rt.snap.last_driver_pid = 0;
    // A buffered write can succeed before the whole prompt has reached the pipe.
    const auto write_intent = rt.snap.deferred_write_turn;
    const bool written = rt.uncertain_person_turn != write_intent &&
                         driver.stdin_written_through(rt.prompt_write_buffered_end);
    if (written) rt.snap.deferred_write_turn = 0;
    if (Status ps = persist_shutdown_session(rt); !ps.is_ok()) {
        rt.snap.deferred_write_turn = write_intent;
        log_line("session " + rt.snap.config.session_id + ": its driver's end at the stop was not stored: " + ps.message());
    } else if (written && write_intent != 0 && write_intent == rt.snap.open_turn &&
               !rt.snap.turn_answered && !rt.snap.open_turn_is_peer && !rt.snap.open_turn_is_wake &&
               rt.snap.stopped_open_turn != write_intent) {
        log_line("session " + rt.snap.config.session_id + " stopped before the driver answered the written prompt");
    }
}

void DriverSessionManager::shutdown() {
    if (closed_) return;
    closed_ = true;
    for (auto& kv : sessions_) {
        Runtime& rt = kv.second;
        park_at_shutdown(rt, false);
        release_runtime_seat_mcp(rt);
    }
    set_seat_mcp_provider({});
    poll_reaps(last_now_ms_ + kTermGraceMs);
    settle_jobs_at_close();
    reaping_.clear();
    set_wall_wrapper(nullptr);
    set_claude_token_source(nullptr);
    set_login_refused(nullptr);
    set_login_changing(nullptr);
    set_login_reach(nullptr);
    set_admin_authority(nullptr);
    set_start_refusal(nullptr);
    set_definition_required(nullptr);
    set_login_gate(nullptr);
    set_served_tools(nullptr);
    set_turn_redactor_factory(nullptr);
    live_session_ = nullptr;
    ai_stopped_ = nullptr;
    sessions_.clear();
    // Handles SIGKILL and remember. This drain is the close path; poll_exit is not running.
    host_.reap_at_close();
}

const DriverSessionManager::SeatMcpBinding* DriverSessionManager::active_seat_mcp(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end() || !it->second.seat_mcp.has_value()) return nullptr;
    return &(*it->second.seat_mcp);
}

const DriverSessionManager::SeatMcpBinding* DriverSessionManager::active_child_seat_mcp(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end() || !it->second.child_seat_mcp.has_value()) return nullptr;
    return &(*it->second.child_seat_mcp);
}

Status DriverSessionManager::acquire_child_seat_mcp(const std::string& session_id, SeatMcpBinding& out) {
    if (closed_) return Status::refused("driver manager is closed");
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    if (!seat_mcp_provider_.acquire) return Status::refused("no seat MCP provider configured");
    Runtime& rt = it->second;
    if (rt.child_seat_mcp.has_value()) {
        release_child_seat_mcp(session_id);
    }
    const bool admin = seat_is_admin(rt.snap.config.ai_name);
    SeatMcpBinding binding;
    Status st = seat_mcp_provider_.acquire(rt.snap.config, admin, /*is_child=*/true, binding);
    if (!st.is_ok()) return st;
    rt.child_seat_mcp = binding;
    out = std::move(binding);
    return Status::ok();
}

void DriverSessionManager::release_child_seat_mcp(const std::string& session_id) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return;
    Runtime& rt = it->second;
    if (rt.child_seat_mcp.has_value()) {
#if !defined(_WIN32)
        if (rt.child_seat_mcp->owned_child_fd.has_value() && *rt.child_seat_mcp->owned_child_fd >= 3) {
            ::close(*rt.child_seat_mcp->owned_child_fd);
            rt.child_seat_mcp->owned_child_fd.reset();
        }
#endif
        if (seat_mcp_provider_.release) {
            seat_mcp_provider_.release(session_id, /*is_child=*/true);
        }
        rt.child_seat_mcp.reset();
    }
}

void DriverSessionManager::release_runtime_seat_mcp(Runtime& rt) {
    if (rt.child_seat_mcp.has_value()) {
#if !defined(_WIN32)
        if (rt.child_seat_mcp->owned_child_fd.has_value() && *rt.child_seat_mcp->owned_child_fd >= 3) {
            ::close(*rt.child_seat_mcp->owned_child_fd);
            rt.child_seat_mcp->owned_child_fd.reset();
        }
#endif
        if (seat_mcp_provider_.release) {
            seat_mcp_provider_.release(rt.snap.config.session_id, /*is_child=*/true);
        }
        rt.child_seat_mcp.reset();
    }
    if (rt.seat_mcp.has_value()) {
#if !defined(_WIN32)
        if (rt.seat_mcp->owned_child_fd.has_value() && *rt.seat_mcp->owned_child_fd >= 3) {
            ::close(*rt.seat_mcp->owned_child_fd);
            rt.seat_mcp->owned_child_fd.reset();
        }
#endif
        if (seat_mcp_provider_.release) {
            seat_mcp_provider_.release(rt.snap.config.session_id, /*is_child=*/false);
        }
        rt.seat_mcp.reset();
    }
    rt.antigravity_mcp_written = false;
}

void DriverSessionManager::write_antigravity_seat_mcp_config(Runtime& rt) const {
    const auto& target_mcp = rt.child_seat_mcp.has_value() ? rt.child_seat_mcp : rt.seat_mcp;
    if (!target_mcp.has_value() || rt.snap.config.account_home.empty()) return;
    std::error_code ec;
    const std::filesystem::path home(rt.snap.config.account_home);
    if (!std::filesystem::is_directory(home, ec) || ec) return;
    AntigravityRoomConfig room;
    room.home_dir = rt.snap.config.account_home;
    room.tab_room = antigravity_tab_room(rt.snap.config);
    room.project_dir = rt.snap.config.project_dir;
    // As write_start_room gives them at the start: the standing instructions, without the lines on the AI's own tools.
    room.instructions = rt.standing_text;
    room.include_project_tools = rt.snap.config.include_project_tools;
    room.mcp_socket = target_mcp->mcp_socket;
    room.dial_fd = target_mcp->dial_fd;
    room.mcp_bridge_bin = target_mcp->mcp_bridge_bin;
    if (write_antigravity_room(room).is_ok()) {
        rt.antigravity_mcp_written = true;
    }
}

void DriverSessionManager::set_turn_redactor_factory(TurnRedactorFactory factory) {
    // A stderr tail moves to the new factory's redactor with its lines, unless its redactor holds input: that stays
    // with the redactor that read the start of it (row 2.12).
    std::map<std::string, std::deque<std::string>> stderr_kept;
    for (auto& kv : sessions_) {
        flush_turn_redactor(kv.second);
        auto& tail = kv.second.stderr_tail;
        if (tail && !tail->holding()) {
            stderr_kept[kv.first] = tail->take_lines();
            tail.reset();
        }
    }
    redactor_factory_ = std::move(factory);
    for (auto& [id, lines] : stderr_kept) {
        sessions_.at(id).stderr_tail = std::make_unique<StderrTail>(make_turn_redactor(), std::move(lines));
    }
}

std::unique_ptr<TurnStreamRedactor> DriverSessionManager::make_turn_redactor() const {
    if (redactor_factory_) return redactor_factory_();
    return std::make_unique<StructuralTurnRedactor>();
}

void DriverSessionManager::log_line(std::string_view line) const {
    if (driver_log_) {
        driver_log_(line);
        return;
    }
    std::fprintf(stderr, "%.*s\n", static_cast<int>(line.size()), line.data());
}

Status DriverSessionManager::handle_oversized_lines(Runtime& rt, const std::string& session_id, std::size_t limit,
                                                   const std::vector<proto::OversizedLine>& over,
                                                   std::uint64_t turn_at_read, std::uint64_t now_ms,
                                                   VendorLineFault fault) {
    if (over.empty()) return Status::ok();
    const bool stopping = rt.closing_since_ms.has_value() || rt.stopped_for_oversized_line;
    // Only the turn that was open when the read began: every byte of that read was written before any turn opened
    // since (a Done among the same read's lines can close it and open the next from the queue).
    const bool same_turn = turn_at_read != 0 && rt.snap.open_turn == turn_at_read;
    const bool end_turn = same_turn && !stopping;
    for (std::size_t i = 0; i < over.size(); ++i) {
        // The first bytes go through the turn redactor, then every byte outside printable ASCII is shown as '.'.
        // The redactor reads the whole of what was kept of the line's start (up to kOversizedRedactBytes) before the
        // log quotes its first kOversizedHeadBytes, so a secret that runs past the quoted bytes is matched whole.
        std::string head = scrub_text(over[i].head);
        if (head.size() > proto::kOversizedHeadBytes) head.resize(proto::kOversizedHeadBytes);
        for (char& c : head) {
            const auto u = static_cast<unsigned char>(c);
            if (u < 0x20 || u > 0x7e) c = '.';
        }
        std::string what;
        if (end_turn && i == 0) {
            what = "turn " + std::to_string(rt.snap.open_turn) + " is ended and the driver stopped";
        } else if (end_turn || stopping) {
            what = "the driver is already stopping";
        } else if (turn_at_read != 0) {
            what = "turn " + std::to_string(turn_at_read) + ", open when it was read, has already ended, so nothing "
                   "else is done";
        } else {
            what = "no turn is open, so nothing else is done";
        }
        const std::string len = " (" + std::to_string(over[i].bytes) + " bytes long)";
        std::string passed;
        switch (fault) {
        case VendorLineFault::None:
            passed = "passed the " + std::to_string(limit) + "-byte limit (" + std::to_string(over[i].bytes) +
                     " bytes of it read)";
            break;
        case VendorLineFault::TooManyValues:
            passed = "held more than the " + std::to_string(proto::kMaxVendorLineValues) +
                     " JSON values nexus parses in one line" + len;
            break;
        case VendorLineFault::NotJson:
            passed = "is not JSON" + len;
            break;
        case VendorLineFault::NotObject:
            passed = "is not a JSON object" + len;
            break;
        }
        log_line("nexus drivers[" + session_id + "]: a " + std::string(harness_name(rt.snap.config.harness)) +
                 " stdout line " + passed + "; " + what + ". It began: " + head);
    }
    if (!end_turn) return Status::ok();
    // v1's sentence and the failed-turn code (driver_turn_failed, as a Harness error), shown as the turn's notice.
    std::string cause;
    switch (fault) {
    case VendorLineFault::None:
        cause = "The harness sent an RPC line longer than the " + std::to_string(limit) + " bytes nexus reads.";
        break;
    case VendorLineFault::TooManyValues:
        cause = "The harness sent an RPC line of more than the " + std::to_string(proto::kMaxVendorLineValues) +
                " JSON values nexus parses.";
        break;
    case VendorLineFault::NotJson:
        cause = "The harness sent an RPC line that is not JSON.";  // v1's sentence (Rpc.read)
        break;
    case VendorLineFault::NotObject:
        cause = "The harness sent an RPC line that is not a JSON object.";
        break;
    }
    seal_growing_internal(rt, false);
    rt.snap.last_turn_errored = true;
    rt.snap.last_error_code = terminal_error_code(proto::ErrorCode::Harness);
    rt.snap.last_error_message = cause;
    tell_failure(rt, rt.snap.open_turn, proto::ErrorCode::Harness, cause, {}, cause);
    if (!rt.proc) return handle_driver_crash(session_id, cause);
    // Stopped as v1 reaps its harness. The exit path (poll_session, closing_since_ms) closes the turn once the driver
    // is gone, owes its return as for any driver that dies mid-turn, and keeps the error above; nothing is sent to
    // this driver meanwhile (drain_queue_internal waits while it closes).
    kill_and_reap(rt);
    rt.closing_since_ms = now_ms;
    rt.stopped_for_oversized_line = true;
    return persist_session(rt.snap);
}

Status DriverSessionManager::handle_unreadable_line(Runtime& rt, const std::string& session_id, std::string_view line,
                                                   VendorLineFault fault, std::uint64_t turn_at_read,
                                                   std::uint64_t now_ms) {
    const std::vector<proto::OversizedLine> one{
        proto::OversizedLine{line.size(), std::string(line.substr(0, proto::kOversizedRedactBytes))}};
    return handle_oversized_lines(rt, session_id, rt.proc ? rt.proc->stdout_line_limit() : proto::kMaxVendorLineBytes,
                                  one, turn_at_read, now_ms, fault);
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
            if (!cut.tail.empty()) {
                transcript.append_text(cut.notice_index - 1, cut.tail);
                rt.output_checkpoint_before = transcript.stored_as();
            }
        } else if (cut.tail.find_first_not_of(" \t\r\n") != std::string::npos) {
            auto notice = transcript.begin() + cut.notice_index;
            const auto turn = notice == transcript.end() ? rt.snap.open_turn : notice->turn;
            // Said before the notice, so no later than it.
            const auto at_ms = notice == transcript.end() ? 0 : notice->at_ms;
            transcript.insert(notice, SessionSnapshot::TranscriptItem{
                SessionSnapshot::TranscriptItem::Kind::AiText, turn, std::move(cut.tail), cut.peer, at_ms});
            rt.output_checkpoint_before = transcript.stored_as();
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
      records_(store, SessionRecords::kPieceBytes, &last_now_ms_),
      host_(host),
      server_guid_(std::move(server_guid)),
      server_home_(std::move(server_home)),
      faults_(faults),
      usage_book_(store) {}

Status DriverSessionManager::open(store::Store& store, ProcessHost& host, std::string server_guid,
                                  std::string server_home, std::unique_ptr<DriverSessionManager>& out,
                                  DriverFaultToggles faults, std::uint64_t now_ms,
                                  const ReplaysOpeningGive& replays_opening_give) {
    if (server_guid.empty()) return Status::refused("server_guid must not be empty");
    std::unique_ptr<DriverSessionManager> mgr(
        new DriverSessionManager(store, host, std::move(server_guid), std::move(server_home), faults));
    Status rs = mgr->recover_from_store(nullptr, now_ms, replays_opening_give);
    if (!rs.is_ok()) return rs;
    out = std::move(mgr);
    return Status::ok();
}

Status DriverSessionManager::open_for_swap(store::Store& store, ProcessHost& host, std::string server_guid,
                                           std::string server_home,
                                           const std::map<std::string, HandoverProcessState>& live_handovers,
                                           std::unique_ptr<DriverSessionManager>& out,
                                           DriverFaultToggles faults, std::uint64_t now_ms,
                                           AdminAuthority admin_authority, GuardJudge guard_judge,
                                           const ReplaysOpeningGive& replays_opening_give) {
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
    // Adoption checks each driver's launch decision against the authority's answer now, and whether it would be
    // guarded, so both are set first.
    mgr->set_admin_authority(std::move(admin_authority));
    if (guard_judge) mgr->set_guard_judge(std::move(guard_judge));
    Status rs = mgr->recover_from_store(&live_handovers, now_ms, replays_opening_give);
    if (!rs.is_ok()) return rs;
    out = std::move(mgr);
    return Status::ok();
}

Status DriverSessionManager::persist_session(const SessionSnapshot& snap) {
    ++snap.revision;
    if (one_commit_ != nullptr) {
        one_commit_->insert(snap.config.session_id);
        return Status::ok();
    }
    return records_.commit(snap);
}

Status DriverSessionManager::checkpoint_output(Runtime& rt) {
    if (!rt.output_checkpoint_before) {
        if (rt.answer_checkpoint_owed != 0) {
            if (rt.snap.open_turn == rt.answer_checkpoint_owed && rt.snap.turn_answered) {
                if (Status saved = persist_session(rt.snap); !saved.is_ok()) {
                    return store_.failed() ? saved : Status::ok();
                }
            }
            rt.answer_checkpoint_owed = 0;
        }
        return Status::ok();
    }
    if (store_.failed()) return Status::failed("The store failed before the driver output could be checkpointed.");
    const auto& transcript = rt.snap.transcript;
    // Done, Error or another event in the read may already have committed the completed block.
    if (*rt.output_checkpoint_before == transcript.stored_as() || transcript.same() != transcript.size()) {
        if (Status ps = records_.commit(rt.snap); !ps.is_ok()) return ps;
    }
    rt.output_checkpoint_before.reset();
    rt.answer_checkpoint_owed = 0;
    return Status::ok();
}

Status DriverSessionManager::commit_sessions(const std::set<std::string>& ids) {
    std::vector<const SessionSnapshot*> snaps;
    for (const auto& id : ids) {
        if (const auto it = sessions_.find(id); it != sessions_.end()) snaps.push_back(&it->second.snap);
    }
    if (snaps.empty()) return Status::ok();
    Status all = records_.commit(snaps);
    if (all.is_ok() || store_.failed()) return all;
    // One of them is refused (too large), or all of them are too much for one commit: each is stored by itself, and what
    // is not stored then is the failure. A refused commit has changed nothing of what SessionRecords knows to be stored.
    all = Status::ok();
    for (const SessionSnapshot* snap : snaps) {
        const Status ps = records_.commit(*snap);
        if (store_.failed()) return ps;
        if (!ps.is_ok() && all.is_ok()) all = ps;
        if (!ps.is_ok()) log_line("nexus drivers[" + snap->config.session_id + "]: its record was not stored: " + ps.message());
    }
    return all;
}

Status DriverSessionManager::in_one_commit(const std::function<Status()>& work) {
    if (one_commit_ != nullptr) return work();
    std::set<std::string> changed;
    Status done;
    one_commit_error_ = Status::ok();
    {
        struct End {
            std::set<std::string>*& slot;
            ~End() { slot = nullptr; }
        } end{one_commit_};
        one_commit_ = &changed;
        done = work();
    }
    // What was changed before a failure is stored, as it was when each change had a commit of its own.
    const Status stored = commit_sessions(changed);
    if (!done.is_ok()) return done;
    return one_commit_error_.is_ok() ? stored : one_commit_error_;
}

Status DriverSessionManager::persist_session_given(const SessionSnapshot& snap, BusGivenAs as) {
    const Unspent give = unspent_give(snap.config.session_id);
    if (give.empty()) return persist_session(snap);
    Status st = records_.commit(snap, [&](store::Transaction& tx) -> Status {
        if (give.bus) {
            if (Status bs = put_bus_given(tx, *give.bus, as); !bs.is_ok()) return bs;
        }
        return give.person.empty() ? Status::ok() : put_person_given(tx, snap.config.session_id, give.person);
    });
    if (st.is_ok()) {
        if (give.bus) bus_give_.reset();
        if (!give.person.empty()) person_give_.clear();
    }
    return st;
}

DriverSessionManager::Unspent DriverSessionManager::unspent_give(const std::string& session_id) const {
    Unspent give;
    if (bus_give_session_ == session_id) give.bus = bus_give_;
    if (person_give_session_ == session_id) give.person = person_give_;
    return give;
}

Status DriverSessionManager::take_back_given(const SessionSnapshot& snap, const Unspent& give) {
    if (give.empty()) return persist_session(snap);
    Status st = records_.commit(snap, [&](store::Transaction& tx) -> Status {
        if (give.bus) {
            if (Status bs = erase_bus_given(tx, *give.bus); !bs.is_ok()) return bs;
        }
        return give.person.empty() ? Status::ok() : erase_person_given(tx, snap.config.session_id);
    });
    if (st.is_ok() && person_give_session_ == snap.config.session_id) person_give_ = give.person;
    return st;
}

void DriverSessionManager::person_gives(const std::string& session_id, const std::string& request) {
    person_give_session_ = session_id;
    person_give_ = request;
}

bool DriverSessionManager::person_gave(const std::string& session_id, const std::string& request) const {
    return !request.empty() && person_given(store_, session_id) == request;
}

namespace {
// Holds the bus's give for one call; spent by the first record that stores it, gone when the call returns.
struct BusGiveScope {
    std::optional<BusGive>& give;
    std::string& session;
    BusGiveScope(std::optional<BusGive>& g, std::string& s, const BusGive& value, const std::string& session_id)
        : give(g), session(s) {
        give = value;
        session = session_id;
    }
    ~BusGiveScope() {
        give.reset();
        session.clear();
    }
    BusGiveScope(const BusGiveScope&) = delete;
    BusGiveScope& operator=(const BusGiveScope&) = delete;
};
}  // namespace

Status DriverSessionManager::submit_bus_prompt(const std::string& session_id, std::string prompt, const BusGive& give,
                                               std::uint64_t* turn_out, bool is_peer,
                                               std::optional<std::vector<std::string>> bus_shown,
                                               bool* delivery_uncertain) {
    BusGiveScope scope(bus_give_, bus_give_session_, give, session_id);
    return submit_prompt(session_id, std::move(prompt), turn_out, is_peer, 0, std::move(bus_shown), delivery_uncertain);
}

void DriverSessionManager::leave_out_shown(const std::string& session_id, const std::vector<std::size_t>& before,
                                           std::vector<std::string>& shown, std::vector<std::string>* ids) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return;
    const auto& transcript = it->second.snap.transcript;
    const bool named = ids != nullptr && ids->size() == shown.size();
    std::vector<bool> has(shown.size(), false);
    if (named) {
        for (const auto& row : transcript) {
            if (row.kind != SessionSnapshot::TranscriptItem::Kind::Bus || row.source.empty()) continue;
            for (std::size_t i = 0; i < ids->size(); ++i) has[i] = has[i] || (*ids)[i] == row.source;
        }
    }
    // By its words only against entries that do not say whose they are.
    // From the last back, so that of two messages with the same words each needs an entry of its own.
    auto row = transcript.rbegin();
    std::map<std::string, std::size_t> spare;  // entries passed on the way and not yet matched
    for (auto place = before.rbegin(); place != before.rend(); ++place) {
        if (*place >= shown.size() || has[*place]) continue;
        const std::string text = scrub_text(shown[*place]);
        while (spare[text] == 0 && row != transcript.rend()) {
            if (row->kind == SessionSnapshot::TranscriptItem::Kind::Bus && (!named || row->source.empty())) ++spare[row->text];
            ++row;
        }
        if (spare[text] == 0) continue;
        --spare[text];
        has[*place] = true;
    }
    for (std::size_t i = shown.size(); i-- > 0;) {
        if (!has[i]) continue;
        shown.erase(shown.begin() + static_cast<std::ptrdiff_t>(i));
        if (named) ids->erase(ids->begin() + static_cast<std::ptrdiff_t>(i));
    }
}

Status DriverSessionManager::steer_bus_turn(const std::string& session_id, std::string text, const BusGive& give,
                                            std::optional<std::vector<std::string>> bus_shown, SteerFailure* failure) {
    BusGiveScope scope(bus_give_, bus_give_session_, give, session_id);
    return steer_open_turn(session_id, std::move(text), /*person=*/false, nullptr, 0, std::move(bus_shown), failure);
}

BusGiven DriverSessionManager::bus_given(std::uint64_t bus_session) const {
    return drivers::bus_given(store_, bus_session);
}

bool DriverSessionManager::has_queued_bus_attempt(std::uint64_t attempt) const {
    if (attempt == 0) return false;
    return std::any_of(sessions_.begin(), sessions_.end(), [attempt](const auto& item) {
        const auto& queue = item.second.snap.queue;
        return std::any_of(queue.begin(), queue.end(), [attempt](const auto& prompt) { return prompt.give == attempt; });
    });
}

std::vector<std::uint64_t> DriverSessionManager::cut_gives(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    return it == sessions_.end() ? std::vector<std::uint64_t>{} : it->second.snap.cut_gives;
}

std::vector<std::uint64_t> DriverSessionManager::unwritten_cut_gives(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    return it == sessions_.end() ? std::vector<std::uint64_t>{} : it->second.snap.unwritten_cut_gives;
}

Status DriverSessionManager::cut_gives_requeued(const std::string& session_id) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    auto& snap = it->second.snap;
    if (snap.cut_gives.empty() && snap.unwritten_cut_gives.empty()) return Status::ok();
    auto previous = std::exchange(snap.cut_gives, {});
    auto previous_unwritten = std::exchange(snap.unwritten_cut_gives, {});
    Status ps = persist_session(snap);
    if (!ps.is_ok()) {
        snap.cut_gives = std::move(previous);
        snap.unwritten_cut_gives = std::move(previous_unwritten);
    }
    return ps;
}

void DriverSessionManager::configure_adapter_context(Runtime& rt) {
    if (!rt.adapter) return;
    rt.adapter->set_served_tools_lookup([this, session_id = rt.snap.config.session_id]() -> std::set<std::string> {
        const auto it = sessions_.find(session_id);
        if (!served_tools_ || it == sessions_.end() || !it->second.snap.config.include_project_tools) return {};
        return served_tools_(it->second.snap.config);
    });
    if (rt.snap.config.harness == Harness::Codex && !rt.snap.vendor_session_id.empty())
        rt.adapter->bind_codex_thread(rt.snap.vendor_session_id);
    if (!rt.snap.vendor_session_id.empty()) rt.adapter->bind_loaded_session(rt.snap.vendor_session_id);
    rt.adapter->set_image_scope(
        CodexImageScope{rt.snap.config.project_dir, rt.snap.config.account_home, rt.snap.config.keep_out});
    rt.adapter->set_images_first(static_cast<bool>(image_fitter_));
    rt.adapter->set_ignore_manage_subagents_kill(faults_.ignore_manage_subagents_kill);
    rt.adapter->set_unbounded_queue_steers(faults_.unbounded_queue_steers);
    AgentParentContext ctx;
    ctx.model = rt.snap.config.model;
    ctx.effort = rt.snap.config.effort;
    if (rt.snap.config.harness == Harness::Antigravity && !rt.snap.config.account_home.empty()) {
        ctx.account_home = rt.snap.config.account_home;
        ctx.brain_dir = rt.snap.config.account_home + "/.gemini/antigravity-cli/brain";
    }
    rt.adapter->set_agent_parent_context(std::move(ctx));
}

bool DriverSessionManager::apply_credits_book_if_idle(SessionSnapshot& s, std::uint64_t now_ms) {
    if (s.config.account.empty() || s.credits.out()) return false;
    if (s.open_turn != 0 || s.child_count != 0) return false;
    const std::uint64_t book_reset = CreditsBook::until(store_, s.config.account, now_ms / 1000ULL);
    if (book_reset == 0) return false;
    s.credits.limit_reported(book_reset, s.config.account);
    s.credits.exhausted();
    return true;
}

void SessionSnapshot::disown_conversation() {
    if (vendor_session_id.empty()) return;
    vendor_session_id.clear();
    vendor_session_dir.clear();
    summary_owed = summary_owed || (next_turn > 1 && !transcript.empty());
    // What the conversation held: the harness's goal, and the standing instructions a new one is given again. A goal nexus
    // keeps itself goes on.
    if (goal_next_ms == 0) goal.clear();
    goal_clear_owed = false;
    instructions_carried = false;
}

void SessionSnapshot::cut_by_restart() {
    const bool was_open = open_turn != 0;
    durable_live = false;
    if (was_open) {
        cut_gives.insert(cut_gives.end(), turn_gives.begin(), turn_gives.end());
        unwritten_cut_gives.insert(unwritten_cut_gives.end(), unwritten_turn_gives.begin(), unwritten_turn_gives.end());
    }
    turn_gives.clear();
    unwritten_turn_gives.clear();
    open_turn = 0;
    stopped_open_turn = 0;
    take_queue_stopped_turn = 0;
    opening_give = 0;
    open_turn_is_peer = false;
    mcp_wait_active = false;
    mcp_wait_nonce.clear();
    mcp_wait_tool.clear();
    driver_alive = false;
    if (was_open || return_carried || return_owed == 0) ++return_owed;
    last_return_notice = "RETURNED: nexus-server restarted before your previous driver/turn ended; verify background work.";
    return_carried = false;
    owe_cut_instructions();
}

Status DriverSessionManager::recover_from_store(
    const std::map<std::string, HandoverProcessState>* live_handovers, std::uint64_t now_ms,
    const ReplaysOpeningGive& replays_opening_give) {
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
    for (auto& known : ModelCatalogStore::load_all(store_)) {
        auto of = std::make_pair(known.harness, known.account);
        catalogs_[std::move(of)] = std::move(known);
    }
    if (Status ss = records_.set_strays_aside(); !ss.is_ok()) return recover_failure(ss);
    std::uint64_t qseq = 1;
    std::set<std::string> recovered;  // what recovery changes, in one commit
    for (const auto& r : store_.list(std::string(kSessionKind))) {
        SessionSnapshot s;
        bool move_over = false;
        Status ds = records_.load(r, s, move_over);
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
                if (Status as = records_.set_aside(tx, r.key, qkey); !as.is_ok()) return as;
                return tx.put(std::string(kQuarantinedSessionKind), qkey, qpayload, store::SchemaVersion{1, 0, 1});
            });
            if (!qst.is_ok()) return recover_failure(qst);
            corrupt_sessions_.push_back(CorruptSessionRecord{r.key, ds.message(), qkey, now_ms});
            continue;
        }

        // Legacy writers omitted this field or wrote an empty string.
        bool mutated = move_over || s.global_id.empty();     // move_over: a record of an older build (session_record.h)
        if (s.global_id.empty()) s.global_id = expected_id;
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
                        s.last_driver_pid = adopted_proc->pid();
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
        bool self_timer_delivery_uncertain = false;
        if (!adopted_proc) {
            // Saved reply text belongs to the interrupted turn. A live handover keeps its stream open instead.
            if (!s.growing_text.empty()) {
                seal_reply(s, false);
                mutated = true;
            }
            // Written to a driver that is gone and never confirmed: written again.
            if (s.ended.turn != 0) {
                s.ended.resend(1);
                mutated = true;
            }
            const auto killed = rejected.find(s.config.session_id);
            if (killed != rejected.end()) {
                s.ended.note({"your previous driver (pid " + std::to_string(killed->second->pid()) +
                              "), and the sub-agents it ran in its harness: nexus killed it after a swap (its handover "
                              "was refused); outcome unknown"},
                             s.next_turn);
                mutated = true;
            } else if (s.durable_live) {
                s.ended.note({unseen_end_line()}, s.next_turn);
                mutated = true;
            }
        }
        // EndedWork / cut-turn recovery: an un-adopted driver started before crash with no observed exit MUST emit
        // an explicit RETURNED notice and never silently drop unconfirmed notices!
        // Cut at work, in a turn or with background work: the AI is told to go on, ahead of what waits, unless the person
        // had stopped it or such a word waits already (v1 Supervisor's constructor, supervisor.cpp:171-192).
        if (!adopted_proc) {
            const auto has_opener = [opening = s.opening_give](const auto& gives) {
                return std::find(gives.begin(), gives.end(), opening) != gives.end();
            };
            const bool opener_unwritten = has_opener(s.unwritten_turn_gives);
            // Replaying the opening mail continues the interrupted turn. Mail that arrived later does not.
            const bool replays_opener = s.open_turn_is_peer && s.opening_give != 0 &&
                (std::any_of(s.queue.begin(), s.queue.end(), [&](const auto& prompt) {
                     return prompt.give == s.opening_give;
                 }) || ((has_opener(s.turn_gives) || opener_unwritten) &&
                        replays_opening_give && replays_opening_give(s.opening_give, opener_unwritten)));
            // The person can lift the stop while this turn is still cancelling, including from another tab.
            const bool stopped_turn = s.open_turn != 0 && s.stopped_open_turn == s.open_turn;
            // The reply above is sealed. Finish any interrupted display on the
            // original turn before give_back_steers suppresses it on the next one.
            for (const auto& steer : s.pending_steers) {
                if (!steer.bus_shown) continue;
                for (auto& row : bus_rows(*steer.bus_shown, steer.bus_ids, s.open_turn, s.open_turn_is_peer)) s.transcript.push_back(std::move(row));
            }
            // The cold checkpoint converts unwritten steers and their opener into queue owners.
            // Moving the give with its body keeps an already accepted peer steer out of bus replay.
            auto steers = std::move(s.pending_steers);
            s.pending_steers.clear();
            (void)give_back_steers(s, stopped_turn || s.stopped_by_person, {}, std::move(steers), harness_holds_goals(s.config.harness));
            forget_queued_gives(s);
            // Only the cold path takes the prompt from its turn. A live handover still
            // owns the pending frame. The recovery commit moves it into the queue once.
            const bool deferred = !stopped_turn && (s.deferred_person_prompt || s.deferred_bus_prompt);
            if (deferred) {
                auto& opener = s.deferred_person_prompt ? s.deferred_person_prompt : s.deferred_bus_prompt;
                s.queue.push_front(std::move(*opener));
                opener.reset();
            } else if (!stopped_turn && s.deferred_write_turn != 0 && !s.turn_answered &&
                       (s.deferred_write_is_self_timer || !s.open_turn_is_peer)) {
                self_timer_delivery_uncertain = s.deferred_write_is_self_timer;
                s.transcript.push_back(SessionSnapshot::TranscriptItem{
                    SessionSnapshot::TranscriptItem::Kind::Notice, s.open_turn,
                    self_timer_delivery_uncertain
                        ? kUnconfirmedSelfTimer
                        : "Nexus restarted and could not confirm delivery of your prompt. It may have reached the AI. "
                          "Check its work before sending it again."});
            }
            s.deferred_write_turn = 0;
            s.deferred_write_is_self_timer = false;
            const bool interrupted = stopped_turn || (s.open_turn != 0 && s.take_queue_stopped_turn == s.open_turn);
            const bool cut_prompt = s.open_turn != 0 && !interrupted && !deferred && !replays_opener;
            const bool cut_children = s.child_count != 0 && !stopped_turn && !s.stopped_children && !faults_.forget_children;
            const bool login_cut = s.sign_in_go_on_owed &&
                std::none_of(s.queue.begin(), s.queue.end(), [](const auto& prompt) {
                    return !prompt.is_peer && !prompt.is_wake;
                });
            const bool cut = cut_prompt || cut_children ||
                             ((s.go_on_owed || login_cut) && !faults_.forget_go_on);
            // The request a limit cut is itself what goes on.
            const bool told = !s.queue.empty() && (s.queue.front().is_wake || s.queue.front().unfinished);
            if ((told ? faults_.go_on_twice : cut) && !s.await_person && stop_rule::opensByItself(s.stopped_by_person)) {
                s.queue.push_front(SessionSnapshot::QueuedPrompt::go_on(std::string(kInterruptedPrompt)));
                mutated = true;
            }
            mutated = mutated || s.child_count != 0 || s.go_on_owed || s.sign_in_go_on_owed;
            s.child_count = 0;
            s.stopped_children = false;
            s.go_on_owed = false;
            s.sign_in_go_on_owed = false;
        }
        const bool idle_live = s.durable_live && s.open_turn == 0;
        if (!adopted_proc && (s.durable_live || s.open_turn != 0)) {
            s.cut_by_restart();
            if (self_timer_delivery_uncertain) s.last_return_notice.append(" ").append(kUnconfirmedSelfTimer);
            if (faults_.drop_turn_return_on_crash) {
                s.return_owed = 0;
                s.last_return_notice.clear();
            }
            mutated = true;
        }
        if (!adopted_proc && s.last_driver_pid != 0 && !os_pid_is_alive(s.last_driver_pid)) {
            s.last_driver_pid = 0;
            mutated = true;
        }
        if (apply_credits_book_if_idle(s, now_ms)) {
            mutated = true;
        }
        // A new server's sessions are not down: what was cut goes on, what was idle is merely not running, and a failure
        // the last server saw is over (v1 keeps crashed_ in memory). Only a sign-in or a credits hold keeps one down.
        if (!adopted_proc) {
            const bool down = s.sign_in_held || s.credits.held_out(now_ms) || (faults_.idle_down && idle_live);
            mutated = mutated || s.driver_down != down;
            s.driver_down = down;
            // Nor is what the last server saw fail shown as failed now (v1 keeps crashed_ and turnErrored_ in memory).
            if (!s.sign_in_held && !s.credits.held_out(now_ms) && s.limit.waits != SessionSnapshot::Limit::Waits::Left &&
                (s.last_turn_errored || s.last_exit_status)) {
                s.last_turn_errored = false;
                s.last_error_code.clear();
                s.last_error_message.clear();
                s.last_exit_status.reset();
                mutated = true;
            }
        }
        if (adopted_proc || mutated) {
            ++s.revision;
            recovered.insert(s.config.session_id);
        }
        if (!s.config.binary.empty()) {
            updater_.use(std::string(harness_name(s.config.harness)), s.config.binary);
        }
        Runtime rt;
        if (adopted_proc) rt.started_key = live_handovers->at(s.config.session_id).launch_key;
        rt.snap = std::move(s);
        if (adopted_proc) rt.settings = {rt.snap.config.model, rt.snap.config.effort, {}, {}};
        rt.proc = std::move(adopted_proc);
        rt.work_owed = !rt.proc && !rt.snap.queue.empty() && !faults_.owed_never_starts;
        rt.stopped_for_oversized_line = false;  // a new driver: its lines are read
        rt.adapter = std::make_unique<HarnessAdapter>(rt.snap.config.harness);
        configure_adapter_context(rt);
        if (rt.proc) begin_hook_launch(rt);
        // A driver taken over live was started by start_driver under the launch decision it is kept for: as admin,
        // or (any other seat) walled by the engine, which a Claude launch is refused without. Either way a Claude
        // driver has its permission bypass, so its can_use_tool is answered as start_driver's would be (row 2.4).
        // A continuation installed below brings the old adapter, with the same answer in it.
        if (rt.proc) rt.adapter->set_claude_permission_bypass(rt.snap.config.harness == Harness::Claude);
        sessions_.emplace(rt.snap.config.session_id, std::move(rt));
    }
    if (Status ps = commit_sessions(recovered); !ps.is_ok()) return recover_failure(ps);
    if (live_handovers) {
        for (auto& [id, rt] : sessions_) {
            if (!rt.proc) continue;
            if (const auto& live = live_handovers->at(id).continuation) {
                live->install(rt);
                live->install_stderr(rt, make_turn_redactor());
                configure_adapter_context(rt);
            }
        }
    }
    // The jobs of a driver nexus ends here end with it, those its handover brought and those a look finds now.
    const auto end_refused = [&](const std::string& id, ProcessHandle& proc) {
        DriverJobs jobs;
        if (live_handovers != nullptr) {
            const auto held = live_handovers->find(id);
            if (held != live_handovers->end() && held->second.continuation) {
                jobs = std::exchange(held->second.continuation->jobs, DriverJobs{});
            }
        }
        std::vector<std::string> lines = end_jobs(id, proc, jobs, last_now_ms_);
        (void)proc.terminate(true);
        const auto it = sessions_.find(id);
        if (it == sessions_.end() || lines.empty()) return;
        it->second.snap.ended.note(std::move(lines), it->second.snap.next_turn);
        if (Status ps = persist_session(it->second.snap); !ps.is_ok()) {
            log_line("session " + id + ": what ended with its driver was not kept: " + ps.message());
        }
    };
    for (auto& [id, proc] : rejected) {
        if (!proc) continue;
        end_refused(id, *proc);
        proc.reset();
    }
    // A successful swap owns the whole handover. Stop any drivers left in the
    // map because their session was missing, quarantined, or could not adopt.
    if (live_handovers != nullptr) {
        for (const auto& [id, state] : *live_handovers) {
            if (state.held_process && *state.held_process) {
                end_refused(id, **state.held_process);
                state.held_process->reset();
            }
        }
    }
    // The usage book (usage_book.h): what it kept, less the sessions this manager no longer has.
    (void)usage_book_.load();
    std::set<std::string> kept_sessions;
    for (const auto& [id, rt] : sessions_) {
        (void)id;
        kept_sessions.insert(rt.snap.global_id);
    }
    (void)usage_book_.keep_sessions(kept_sessions);
    (void)usage_book_.flush();
    // The entries of a transcript whose writing or erasing was cut. Not worth a refusal: they are never read.
    if (Status ss = records_.sweep(); !ss.is_ok()) {
        log_line("nexus drivers: what a cut write left was not erased: " + ss.message());
    }
    // No drain here. poll_exit sweeps a child this swap SIGKILLed; close is what drains.
    return Status::ok();
}

Status DriverSessionManager::detach_session_for_handover(const std::string& session_id, HandoverProcessState& out) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (!rt.proc || !rt.snap.driver_alive) return Status::refused("session driver is not running");
    if (rt.codex_boot != Runtime::CodexBoot::Ready)
        return Status::refused("Codex driver is starting; retry handover after its thread is ready");
    if (rt.muse_model_req != 0) return Status::refused("the driver changes its model; retry handover after its answer");
    if (acp_settings_wait(rt))
        return Status::refused("the driver changes its setting; retry handover after its answer");
    if (rt.restart || rt.start_owed || rt.closing_since_ms.has_value())
        return Status::refused("cannot detach while the driver is closing or restarting");
    // Custom streams can depend on the predecessor's lifetime. Never flush a
    // partial word merely to make a swap possible.
    if (rt.turn_redactor && redactor_factory_)
        return Status::refused("cannot detach a custom redaction stream before its text block ends");
    // Row 2.12: the stderr read so far goes through this redactor first; one still holding input (a PEM block, a run
    // that may start a secret) would hand the rest of it to a fresh redactor mid-block.
    drain_stderr(rt, session_id);
    if (rt.stderr_tail && rt.stderr_tail->holding()) {
        // Held since a poll kStderrHoldHandoverMs or more before the last one (the clock is the polls' now_ms): the
        // driver is stopped, its redactor finishing what it held, never handed on mid-block. The successor starts a
        // new driver and is owed the stopped turn's return, as after any driver that dies mid-turn.
        // Added, never subtracted: a clock that steps back mid-hold reads as not overdue, as the close grace does.
        const bool overdue = rt.stderr_holding_since_ms &&
                             rt.stderr_seen_ms >= *rt.stderr_holding_since_ms + kStderrHoldHandoverMs;
        if (!overdue) {
            return Status::refused(
                "cannot detach while the driver's stderr redactor holds part of a block; retry when it ends");
        }
        look_at_jobs(rt);
        if (rt.proc) (void)rt.proc->terminate(true);
        drain_stderr(rt, session_id, true);
        Status cs = handle_driver_crash(session_id, "the handover stopped the driver: its stderr held part of a "
                                                    "block longer than the handover waits");
        if (!cs.is_ok()) return cs;
        return Status::refused("the driver's stderr redactor held part of a block past the handover's wait; the "
                               "driver was stopped, not handed over");
    }
    end_grok_batch(rt, grok_batch::EndKind::Stop, grok_batch::kDriverStopped);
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
        DriverJobs jobs;
        if (state.continuation) jobs = std::exchange(state.continuation->jobs, DriverJobs{});
        rt.snap.ended.note(end_jobs(session_id, *adopted, jobs, last_now_ms_), rt.snap.next_turn);
        if (rt.snap.ended.turn != 0) rt.snap.ended.resend(2);
        (void)adopted->terminate(true);
        adopted.reset();
        if (rt.snap.durable_live || rt.snap.open_turn != 0) {
            Status stopped = handle_driver_crash(session_id, "held driver stopped after its wall decision changed");
            if (!stopped.is_ok()) return stopped;
        } else if (Status ps = persist_session(rt.snap); !ps.is_ok()) {
            return ps;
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
    rt.settings = {rt.snap.config.model, rt.snap.config.effort, {}, {}};
    rt.proc = std::move(adopted);
    rt.stopped_for_oversized_line = false;  // a new driver: its lines are read
    begin_hook_launch(rt);
    rt.stderr_tail.reset();
    rt.stderr_holding_since_ms.reset();
    if (state.continuation) {
        state.continuation->install(rt);
        state.continuation->install_stderr(rt, make_turn_redactor());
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

Status DriverSessionManager::forget_conversations(const std::string& ai_name, Harness harness, const std::string& home) {
    for (auto& [id, rt] : sessions_) {
        if (rt.snap.config.ai_name != ai_name || rt.snap.config.harness != harness) continue;
        if (!rt.snap.config.account_home.empty() && rt.snap.config.account_home != home) continue;  // held elsewhere
        if (rt.proc != nullptr) return Status::conflict("session " + id + " has a running driver");
        if (rt.snap.vendor_session_id.empty()) continue;
        SessionSnapshot next = rt.snap;
        next.vendor_session_id.clear();
        next.vendor_session_dir.clear();
        next.summary_owed = next.summary_owed || (next.next_turn > 1 && !next.transcript.empty());  // as v1 (supervisor.cpp:2208)
        next.instructions_owed = false;  // the next start's conversation owes them as a new one does
        next.instructions_carried = false;
        if (Status ps = persist_session(next); !ps.is_ok()) return ps;
        rt.snap = std::move(next);
        rt.adapter = std::make_unique<HarnessAdapter>(harness);
        configure_adapter_context(rt);
    }
    return Status::ok();
}

std::set<std::string> DriverSessionManager::seats_with_live_processes() const {
    std::set<std::string> out;
    for (const auto& [sid, rt] : sessions_) {
        const std::string seat = !rt.snap.config.ai_name.empty() ? rt.snap.config.ai_name : sid;
        if (seat.empty()) continue;
        if ((rt.snap.driver_alive && rt.proc != nullptr) ||
            (rt.snap.last_driver_pid > 1 && os_pid_is_alive(rt.snap.last_driver_pid))) {
            out.insert(seat);
        }
    }
    return out;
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
    const bool leaves_account = restart && live.snap.config.account != cfg.account;
    if (leaves_account) end_for_account_change(live);
    else if (restart) stop_for_wall_change(live);
    if (it->second.snap.config.account != cfg.account ||
        it->second.snap.config.account_home != cfg.account_home) {
        if (it->second.snap.config.account != cfg.account) {
            // A switch of account takes the out away: the credits that ran out were the old account's. A start held for
            // them lifts (not a sign-in hold), and the limit's own "go on" goes no more: nothing is sent from here (v1
            // Supervisor::setAccount, supervisor.cpp:660-676).
            if (it->second.snap.credits.out()) {
                if (!it->second.snap.sign_in_held) it->second.snap.driver_down = false;
                it->second.snap.wake_pending = false;
            }
            const std::string& error = it->second.snap.last_error_code;
            const bool no_start = error == "driver_start" || error == "start_failed" || error == "no_credential";
            if (error == "usage-limit" || no_start) {  // the old account's, and over with it
                // A start refused on the old account is tried on the new one, for what waits.
                if (no_start && !it->second.snap.sign_in_held && !it->second.proc) {
                    it->second.snap.driver_down = false;
                    it->second.snap.starts_held = false;
                    it->second.snap.failed_starts = 0;
                }
                it->second.snap.last_turn_errored = false;
                it->second.snap.last_error_code.clear();
                it->second.snap.last_error_message.clear();
            }
            it->second.snap.credits.account_changed();
            // What waited for the old account's login asks for the new one's, at the next poll.
            it->second.reach = {};
            it->second.go_on_owed = false;
            it->second.snap.sign_in_go_on_owed = false;
            if (std::exchange(it->second.login_wait, false)) {
                it->second.start_owed = true;
                it->second.start_owed_since_ms.reset();
            }
        }
        if (it->second.snap.sign_in_held) {
            it->second.snap.sign_in_held = false;
            if (!it->second.snap.credits.out()) {
                it->second.snap.driver_down = false;
            }
        }
    }
    if (it->second.snap.config.harness != cfg.harness || !it->second.adapter) {
        it->second.adapter = std::make_unique<HarnessAdapter>(cfg.harness);
    }
    auto& former = it->second.snap.former_dirs;
    const std::string& was = it->second.snap.config.project_dir;
    former.erase(std::remove(former.begin(), former.end(), cfg.project_dir), former.end());
    if (!was.empty() && was != cfg.project_dir && std::find(former.begin(), former.end(), was) == former.end()) {
        former.push_back(was);
    }
    // A conversation whose directory is not recorded was held where the session worked until now.
    if (const std::string held_in = session_working_dir(it->second.snap.config);
        !held_in.empty() && held_in != session_working_dir(cfg) && !it->second.snap.vendor_session_id.empty() &&
        it->second.snap.vendor_session_dir.empty()) {
        it->second.snap.vendor_session_dir = held_in;
    }
    const bool other_account = it->second.snap.config.account != cfg.account;
    // The harness's conversation belongs to the account that held it: another is not asked to resume it. It starts afresh,
    // given a summary with its first prompt when anything was said (v1 supervisor.cpp:2183-2212). A login of the same account, renewed or new, changes nothing here.
    if (other_account || it->second.snap.config.harness != cfg.harness) {
        if (!it->second.snap.vendor_session_id.empty()) {
            log_line("nexus drivers[" + cfg.session_id + "]: another account's conversation is not resumed: a fresh one starts");
            it->second.adapter = std::make_unique<HarnessAdapter>(cfg.harness);
        }
        const bool request = it->second.snap.limit.request;
        it->second.snap.disown_conversation();
        if (request) owe_whole_summary(it->second.snap);
    }
    it->second.snap.config = cfg;
    if (other_account) {
        if (std::exchange(it->second.snap.limit, {}).request) start_what_waits(it->second);     // it goes on there
        // Whether an account may run past its limit is the account's, and the new one has said nothing yet. What the
        // credits book knows of it holds at once.
        it->second.snap.config.account_has_fallback = false;
        if (it->second.snap.meter) it->second.snap.meter->quota.clear();
        if (last_now_ms_ > 0) {
            (void)apply_credits_book_if_idle(it->second.snap, last_now_ms_);
            // Out until a time ahead: what waits goes at that reset, or behind the person's next prompt (v1
            // supervisor.cpp:205-220).
            if (it->second.snap.credits.held_out(last_now_ms_) && !it->second.proc) it->second.snap.driver_down = true;
        }
    }
    configure_adapter_context(it->second);
    if (!cfg.binary.empty()) {
        updater_.use(std::string(harness_name(cfg.harness)), cfg.binary);
    }
    Status ps = persist_session(it->second.snap);
    if (!ps.is_ok()) return ps;
    // The next account's starts for what waits, once the old one has gone.
    if (leaves_account) {
        start_what_waits(it->second);
        return Status::ok();
    }
    // The driver that ran under the old decision is gone; its replacement starts through the gates, or not at all.
    if (restart) return start_driver(cfg.session_id);
    return Status::ok();
}

const SessionSnapshot* DriverSessionManager::session(const std::string& session_id) const {
    auto it = sessions_.find(session_id);
    return it == sessions_.end() ? nullptr : &it->second.snap;
}

const HarnessAdapter* DriverSessionManager::adapter(const std::string& session_id) const {
    auto it = sessions_.find(session_id);
    return it == sessions_.end() ? nullptr : it->second.adapter.get();
}

std::vector<std::string> DriverSessionManager::written_dirs(std::string_view ai_name) const {
    std::vector<std::string> out;
    for (const auto& [id, rt] : sessions_) {
        if (rt.snap.config.ai_name != ai_name) continue;
        for (const std::string& dir : {rt.snap.config.project_dir, rt.snap.config.account_home}) {
            if (!dir.empty()) out.push_back(dir);
        }
        out.insert(out.end(), rt.snap.former_dirs.begin(), rt.snap.former_dirs.end());
    }
    return out;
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
    if (sessions_.find(session_id) == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    CommittedInstructionsResult res;
    Status rs = read_committed_instructions(req, res, git, realpath_fn);
    if (!rs.is_ok()) return rs;
    return apply_committed_instructions(session_id, res);
}

Status DriverSessionManager::apply_committed_instructions(const std::string& session_id,
                                                          const CommittedInstructionsResult& res) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;

    rt.committed_prompt = res.prompt_text;
    rt.snap.instructions_commit_sha = res.commit_sha;
    rt.snap.instructions_sha256 = res.sha256_hex;
    rt.snap.loaded_from_dirty_tree = false;

    // Taken at the next start, which composes the startup text and writes the room from it: a harness that runs now
    // keeps what it was given, as in v1.
    return persist_session(rt.snap);
}

#if !defined(NEXUS_DRIVERS_MOCK_HARNESS)
#define NEXUS_DRIVERS_MOCK_HARNESS 0
#endif

bool DriverSessionManager::mock_harness_allowed_in_build() noexcept { return NEXUS_DRIVERS_MOCK_HARNESS != 0; }

void DriverSessionManager::hold_all_starts(bool held) {
    const bool ends = all_starts_held_ && !held;
    all_starts_held_ = held;
    if (!ends) return;
    // A start somebody asked for meanwhile was refused by the hold and by nothing of the session's: what waits goes now, as
    // if it had not been asked for.
    for (auto& [id, rt] : sessions_) {
        if (rt.proc) continue;
        if (rt.start_refused) {
            rt.start_refused = false;
            rt.snap.driver_down = false;
            rt.snap.starts_held = false;
            rt.snap.failed_starts = 0;
        }
        rt.work_owed = !rt.snap.queue.empty() && !faults_.owed_never_starts;
    }
}

HarnessLaunchOptions DriverSessionManager::launch_options(const SessionConfig& config, const std::string& resume, bool admin) const {
    HarnessLaunchOptions lopts;
    lopts.harness = config.harness;
    lopts.binary = config.binary;
    lopts.account_home = config.account_home;
    lopts.resume_session = resume;
    lopts.model = config.model.empty() ? first_offered(catalog(config.harness, config.account)) : catalog_value(config);
    lopts.effort = config.effort;
    lopts.include_project_tools = config.include_project_tools;
    lopts.max_subagents = config.max_subagents;
    lopts.memory_off = config.memory_off;
    // One that needs the engine's wall is wrapped by it below, or does not start: with no wrapper it was refused before,
    // and a wrapper that fails returns before the spawn.
    const bool must_wall = requires_engine_wall(config.harness, admin);
    lopts.wall.admin = admin && !must_wall;
    lopts.walled_by_engine = must_wall;
    lopts.wall.limited = config.limited;
    lopts.wall.cwd = session_working_dir(config);
    lopts.wall.memory_dir = config.memory_dir;
    lopts.wall.read_dirs = config.read_dirs;
    lopts.wall.keep_out = config.keep_out;
    lopts.wall.deny_write = config.deny_write;
    if (config.net_tcp.has_value()) lopts.wall.net_tcp = *config.net_tcp;
    // The base environment, by harness (row 1.14): a Claude driver's names are read from the engine's environment by
    // name, never the engine's whole environment, and a walled one's PATH and SHELL name only directories its wall
    // reads; the rpc harnesses get v1's fixed PATH.
    {
        std::vector<std::string> reach = walled_system_reach_;
        if (lopts.harness == Harness::Codex) {
            reach.insert(reach.end(), walled_codex_sdk_reach_.begin(), walled_codex_sdk_reach_.end());
        }
        if (!config.project_dir.empty()) reach.push_back(config.project_dir);
        if (!config.account_home.empty()) reach.push_back(config.account_home);
        reach.insert(reach.end(), config.read_dirs.begin(), config.read_dirs.end());
        lopts.base_env = driver_base_env(config.harness, engine_env_, lopts.wall.admin, reach);
    }
    return lopts;
}

Status DriverSessionManager::check_wall(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    const SessionConfig& config = it->second.snap.config;
    const bool admin = seat_is_admin(config.ai_name);
    if (!requires_engine_wall(config.harness, admin)) return Status::ok();
    if (!has_wall()) return Status::refused("no wall is set");
    HarnessLaunchOptions lopts = launch_options(config, {}, admin);
    lopts.look_only = true;
    if (git_settings_source_) {
        if (Status gs = git_settings_source_(config, admin, true, lopts.wall.git); !gs.is_ok()) return gs;
    }
    HarnessLaunchSpec spec;
    if (Status ls = build_launch_spec(lopts, spec); !ls.is_ok()) return ls;
    std::vector<int> fds;
    const Status ws = wall_env_wrapper_ ? wall_env_wrapper_(config, lopts, spec.argv, fds, spec.env)
                                        : wall_wrapper_(config, lopts, spec.argv, fds);
#if !defined(_WIN32)
    for (const int fd : fds) {
        if (fd >= 3) ::close(fd);
    }
#endif
    return ws;
}

Status DriverSessionManager::start_driver(const std::string& session_id, std::vector<int> preserve_fds,
                                          std::optional<int> dial_fd) {
    if (closed_) return Status::refused("driver manager is closed and no wall is set");
    if (all_starts_held_) return Status::refused("no AI starts yet: this server was brought over from nexus v1 and waits for its person's word");
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    // What a start stores is stored before the process is there, so not with the rest of in_one_commit.
    struct CommitNow {
        std::set<std::string>*& slot;
        std::set<std::string>* const was;
        explicit CommitNow(std::set<std::string>*& s) : slot(s), was(std::exchange(s, nullptr)) {}
        ~CommitNow() { slot = was; }
    } commit_now(one_commit_);
    if (commit_now.was != nullptr) {
        if (Status cs = commit_sessions(std::exchange(*commit_now.was, {})); !cs.is_ok()) {
            if (one_commit_error_.is_ok()) one_commit_error_ = cs;
            if (store_.failed()) return cs;
        }
    }
    Runtime& rt = it->second;
    if (rt.snap.closed) return Status::refused("session " + session_id + " is closed");
    if (!reap_failed_codex_boot(rt)) return Status::refused("The driver is still stopping. Retry after it exits.");
    const bool admin = seat_is_admin(rt.snap.config.ai_name);
    const auto decision = launch_key(rt.snap.config, admin);
    const bool must_wall = requires_engine_wall(rt.snap.config.harness, admin);
    if (rt.snap.driver_alive && rt.proc != nullptr) {
        if (decision == rt.started_key && !start_refused(rt.snap.config) && !owes_unread_definition(rt)) return Status::ok();
        // Running under a decision that no longer holds (the authority demoted its AI, say), or handed over before its
        // first prompt with its definition left in the process before this one: stop it, start again.
        stop_for_wall_change(rt);
    }
    if (start_refusal_) {
        if (std::string why = start_refusal_(rt.snap.config); !why.empty()) return Status::refused(std::move(why));
    }

    // A Mock driver is never walled (it speaks the driver protocol itself, with no vendor CLI to wrap), and the host
    // may be the real OS host, so a non-admin Mock session would exec config.binary with the seat's full reach.
    // The admin seat is unwalled anyway; anyone else gets Mock only in a test build of this library, decided by a
    // compile flag the test targets choose, never by anything the session's config or store record carries.
    if (rt.snap.config.harness == Harness::Mock && !admin && !mock_harness_allowed_in_build()) {
        return Status::refused("mock harness refused for non-admin session " + session_id +
                               ": a Mock driver runs unwalled, so outside a test build only the admin seat may start one");
    }
    // Refuse before writing a room or spawning when this harness needs the engine wall.
    if (must_wall && !has_wall()) {
        const std::string seat = admin ? "admin" : "non-admin";
        return Status::refused("driver refused for " + seat + " session " + session_id +
                               ": no wall is set (the engine is not open, or is closing), and this driver "
                               "never runs unwalled");
    }

    // A prompt can shorten the old driver's grace. Even an accepted force
    // request can precede exit. Keep the prompt queued until a poll sees it gone.
    if (old_driver_ending(session_id)) {
        kill_old_drivers(session_id);
        poll_reaps(last_now_ms_);
        if (old_driver_ending(session_id)) {
            // Descriptors belong to this call and cannot be borrowed by a later poll.
            if (!preserve_fds.empty() || dial_fd)
                return Status::refused("The driver is still stopping. Retry after it exits.");
            if (!rt.start_owed) rt.start_owed_since_ms.reset();
            rt.start_owed = true;
            return Status::ok();
        }
    }
    rt.start_owed = false;
    // What the start needs first, before anything is written or spawned: it may wait for it, or be refused (start_gate.cpp).
    bool ready = false;
    if (Status gs = pass_start_gate(rt, ready); !gs.is_ok() || !ready) return gs;

    drop_session_of_other_dir(rt);
    const std::string tab_room = antigravity_tab_room(rt.snap.config);
    if (rt.snap.config.harness == Harness::Antigravity && rt.snap.config.include_project_tools && tab_room.empty()) {
        return Status::refused("Antigravity tab ID cannot name a private room");
    }
    const std::string first = first_offered(catalog(rt.snap.config.harness, rt.snap.config.account));
    HarnessLaunchOptions lopts = launch_options(rt.snap.config, rt.snap.vendor_session_id, admin);
    if (git_settings_source_) {
        if (Status gs = git_settings_source_(rt.snap.config, admin, false, lopts.wall.git); !gs.is_ok()) return gs;
    }
    release_runtime_seat_mcp(rt);

    std::optional<SeatMcpBinding> acquired_mcp;
    std::optional<SeatMcpBinding> acquired_child_mcp;
    struct AcquiredMcpGuard {
        DriverSessionManager* self;
        std::string sid;
        std::optional<SeatMcpBinding>& slot;
        bool is_child = false;
        bool committed = false;
        ~AcquiredMcpGuard() {
#if !defined(_WIN32)
            if (slot.has_value() && slot->owned_child_fd.has_value() && *slot->owned_child_fd >= 3) {
                ::close(*slot->owned_child_fd);
                slot->owned_child_fd.reset();
            }
#endif
            if (!committed && slot.has_value()) {
                if (self->seat_mcp_provider_.release) {
                    self->seat_mcp_provider_.release(sid, is_child);
                }
                slot.reset();
            }
        }
    };
    AcquiredMcpGuard mcp_guard{this, session_id, acquired_mcp, /*is_child=*/false, false};
    AcquiredMcpGuard child_mcp_guard{this, session_id, acquired_child_mcp, /*is_child=*/true, false};

    if (rt.snap.config.include_project_tools && seat_mcp_provider_.acquire && !dial_fd.has_value()) {
        SeatMcpBinding binding;
        Status mst = seat_mcp_provider_.acquire(rt.snap.config, admin, /*is_child=*/false, binding);
        if (!mst.is_ok()) return mst;
        lopts.wall.mcp_socket = binding.mcp_socket;
        lopts.wall.dial_fd = binding.dial_fd;
        lopts.wall.mcp_bridge_bin = binding.mcp_bridge_bin;
        lopts.claude_mcp_config = binding.claude_mcp_config_path;
        lopts.mcp_config_dir = binding.mcp_config_dir;
        if (binding.dial_fd.has_value()) {
            if (std::find(preserve_fds.begin(), preserve_fds.end(), *binding.dial_fd) == preserve_fds.end()) {
                preserve_fds.push_back(*binding.dial_fd);
            }
        }
        acquired_mcp = std::move(binding);

        // Antigravity (room/.agents/mcp_config.json for nexus-worker subagents) and Grok (GrokBatchRunner
        // child workers) carry a distinct child MCP channel in production, so provision is_child=true at start.
        if (rt.snap.config.harness == Harness::Antigravity || rt.snap.config.harness == Harness::Grok) {
            SeatMcpBinding child_binding;
            Status cmst = seat_mcp_provider_.acquire(rt.snap.config, admin, /*is_child=*/true, child_binding);
            if (!cmst.is_ok()) return cmst;
            lopts.wall.child_mcp_socket = child_binding.mcp_socket;
            lopts.wall.child_dial_fd = child_binding.dial_fd;
            if (child_binding.dial_fd.has_value()) {
                if (std::find(preserve_fds.begin(), preserve_fds.end(), *child_binding.dial_fd) ==
                    preserve_fds.end()) {
                    preserve_fds.push_back(*child_binding.dial_fd);
                }
            }
            acquired_child_mcp = std::move(child_binding);
        }
    } else if (dial_fd.has_value()) {
        // The caller owns the dial fd: it joins the kept fds before the wall's own (which WallFdCloser closes).
        lopts.wall.dial_fd = dial_fd;
        if (std::find(preserve_fds.begin(), preserve_fds.end(), *dial_fd) == preserve_fds.end()) {
            preserve_fds.push_back(*dial_fd);
        }
    }
    // Claude's sign-in on a descriptor (set_claude_token_source). This start owns the read end: the child keeps it
    // (preserve_fds, and the wall's kept fds), and this copy is closed when the start returns, spawned or not.
    struct TokenFd {
        int fd = -1;
        ~TokenFd() {
#if !defined(_WIN32)
            if (fd >= 0) ::close(fd);
#endif
        }
    } token_fd;
    if (rt.snap.config.harness == Harness::Claude && claude_token_source_) {
        Status ts = claude_token_source_(rt.snap.config, token_fd.fd);
        if (!ts.is_ok()) return ts;
        if (token_fd.fd >= 0) {
            lopts.claude_token_fd = token_fd.fd;
            preserve_fds.push_back(token_fd.fd);
        }
    }

    rt.antigravity_mcp_written = false;
    if (rt.snap.config.harness == Harness::Antigravity && !rt.snap.config.account_home.empty()) {
        // Remove a shared file left by an old launch before the vendor searches the tab's parent room.
        Status rms = remove_antigravity_mcp_config_nofol(rt.snap.config.account_home);
        if (!rms.is_ok()) return rms;
        if (!tab_room.empty()) rms = remove_antigravity_mcp_config_nofol(rt.snap.config.account_home, tab_room);
        if (!rms.is_ok()) return rms;
    }
    if (rt.snap.config.harness == Harness::Muse && !rt.snap.config.account_home.empty()) {
        // The account's catalog, for the room's per-model and per-effort child definitions (v1
        // muse_account.subagent_agents with worker_types): none read yet stages the roles alone, as v1 does.
        std::optional<std::vector<MuseChildModel>> child_models;
        if (const HarnessCatalog* known = catalog(Harness::Muse, rt.snap.config.account)) {
            std::vector<MuseChildModel> models;
            for (const auto& m : known->models)
                models.push_back(MuseChildModel{m.id, m.efforts, m.default_effort});
            child_models = std::move(models);
        }
        Status mws = write_muse_room(rt.snap.config.account_home, rt.snap.config.include_project_tools,
                                     child_models);
        if (!mws.is_ok()) return mws;
        if (!rt.snap.vendor_session_id.empty()) {
            const auto settle_until = std::chrono::steady_clock::now() + kMuseSettleBudget;
            bool gave_up = false;
            // What the same read saw (a turn count gone down, admissions never started) is the driver's log's
            // alone: neither is a spawn seen to fail (muse_resume_read.h).
            MuseResumeRead seen;
            (void)settle_muse_session_subagents(rt.snap.config.account_home, rt.snap.vendor_session_id,
                                                [settle_until, &gave_up] {
                                                    gave_up = std::chrono::steady_clock::now() >= settle_until;
                                                    return gave_up;
                                                }, &seen);
            for (const auto& line : muse_resume_log_lines(rt.snap.vendor_session_id, seen)) log_line(line);
            if (gave_up) {
                std::fprintf(stderr, "nexus-server: %s's Muse session tree is too large to settle; it resumes as it is\n",
                             rt.snap.config.ai_name.c_str());
            }
        }
    }
    // Row 1.16: the AI's memory must be one it may have (v1 refuses the start otherwise: memory.ts openMemoryDir,
    // memory.py open_memory_dir), checked against the person's login home; then its startup text, as v1 composes it.
    if (!admin && !rt.snap.config.memory_dir.empty() && !rt.snap.config.memory_off) {
        Status mv = open_memory_dir(rt.snap.config.memory_dir, server_home_, rt.snap.config.keep_out);
        if (!mv.is_ok()) return mv;
        OwnMemory own;
        mv = open_own_memory(written_dirs(rt.snap.config.ai_name), rt.snap.config.memory_dir, own);
        if (!mv.is_ok()) return mv;
#if !defined(_WIN32)
        if (own.fd >= 0) ::close(own.fd);
#endif
    }
    compose_startup_text(rt, admin);
    // Row 1.16: Grok's agent profiles and Antigravity's room, in the account home, as v1 writes them at each start
    // (rooms.h). After the text is composed: Antigravity's nexus-worker definition carries it.
    if (Status rs = write_start_room(rt.snap.config.harness, rt.snap.config.account_home, rt.snap.config.project_dir,
                                     rt.snap.config.include_project_tools, rt.standing_text, tab_room,
                                     grok_efforts(rt.snap.config));
        !rs.is_ok()) {
        return rs;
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

    if (must_wall) {
        const std::vector<std::string> bare = spec.argv;
        Status ws = wall_env_wrapper_
                        ? wall_env_wrapper_(rt.snap.config, lopts, spec.argv, preserve_fds, spec.env)
                        : wall_wrapper_(rt.snap.config, lopts, spec.argv, preserve_fds);
        if (!ws.is_ok()) return ws;
        // A successful wrapper must cover the command we are about to spawn.
        if (!wraps_command(bare, spec.argv)) {
            const std::string seat = admin ? "admin" : "non-admin";
            return Status::refused("driver refused for " + seat + " session " + session_id +
                                   ": the wall wrapper returned without wrapping the command");
        }
    }

    // EndedWork.tla StartDriver: commit durable_live BEFORE spawning the child process!
    rt.snap.durable_live = true;
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) return ps;

    std::unique_ptr<ProcessHandle> proc;
    Status sp = host_.spawn(spec, preserve_fds, proc);
    if (!sp.is_ok()) {
        rt.snap.durable_live = false;
        (void)persist_session(rt.snap);
        return sp;
    }

    mcp_guard.committed = true;
    child_mcp_guard.committed = true;
#if !defined(_WIN32)
    if (acquired_mcp.has_value() && acquired_mcp->owned_child_fd.has_value() && *acquired_mcp->owned_child_fd >= 3) {
        ::close(*acquired_mcp->owned_child_fd);
        acquired_mcp->owned_child_fd.reset();
    }
    // Grok's stays, until its driver ends: each worker of its batch is given it (grok_batches.cpp).
    if (acquired_child_mcp.has_value() && acquired_child_mcp->owned_child_fd.has_value() &&
        rt.snap.config.harness != Harness::Grok && *acquired_child_mcp->owned_child_fd >= 3) {
        ::close(*acquired_child_mcp->owned_child_fd);
        acquired_child_mcp->owned_child_fd.reset();
    }
#endif
    rt.seat_mcp = std::move(acquired_mcp);
    rt.child_seat_mcp = std::move(acquired_child_mcp);

    rt.proc = std::move(proc);
    rt.jobs = DriverJobs{};
    rt.ended_by_nexus = false;
    rt.host_spent_ended = false;
    // The shell guards (hook_calls.h): an admin Claude asks nexus before each tool call when a judge is set (v1.0.80's
    // rootHooks).
    rt.adapter->set_guard_hooks(guarded_launch(rt.snap.config, admin));
    begin_hook_launch(rt);
    // Claude's can_use_tool is answered as this launch's permission mode was given (row 2.4): allowed only with the
    // bypass, which an admin_seat or engine_wall launch carries (claude_turn_flags), else denied.
    rt.adapter->set_claude_permission_bypass(rt.snap.config.harness == Harness::Claude &&
                                             (admin || lopts.walled_by_engine));
    rt.stopped_for_oversized_line = false;  // a new driver: its lines are read
    rt.stderr_tail.reset();                 // and its stderr is its own (row 2.12)
    rt.stderr_holding_since_ms.reset();
    if (rt.restart) rt.restart->seen = false;
    rt.start_owed = false;
    rt.started_key = decision;
    rt.started_seq = ++login_seq_;
    ++rt.driver_number;
    rt.started_ms = last_now_ms_;
    // Grok and Antigravity are told the choice on the live session (session_settings.cpp): a fresh driver starts
    // knowing nothing in use, so its first turn tells it. Claude's launch flags carry both instead.
    if (rt.snap.config.harness == Harness::Grok || rt.snap.config.harness == Harness::Antigravity)
        rt.settings = {};
    else
        rt.settings = {rt.snap.config.model, rt.snap.config.effort, {}, {}};
    rt.settings.first = first;
    rt.settings.given = lopts.model;
    rt.closing_since_ms.reset();
    rt.closing_polls = 0;
    rt.snap.driver_alive = true;
    rt.snap.driver_down = false;
    rt.finished_since_start = false;
    rt.snap.last_driver_pid = rt.proc ? rt.proc->pid() : 0;
    if (rt.snap.last_driver_pid > 1) {
        (void)persist_session(rt.snap);
    }

    rt.codex_boot = Runtime::CodexBoot::Ready;
    rt.resuming = rt.snap.config.harness == Harness::Claude && !rt.snap.vendor_session_id.empty();
    if (rt.snap.config.harness == Harness::Codex) {
        rt.codex_boot = Runtime::CodexBoot::Initialize;
        rt.codex_boot_started_ms.reset();
        rt.codex_boot_req_id = rt.next_req_id++;
        Status ws = rt.proc->write_line(rt.adapter->encode_initialize(rt.codex_boot_req_id, rt.startup_context));
        if (!ws.is_ok()) return fail_codex_boot(rt, "Could not send Codex initialize. Restart the driver to retry.");
        return Status::ok();
    }
    if (rt.snap.config.harness == Harness::Muse) return start_muse_boot(rt);  // muse_host.cpp
    if (rt.snap.config.harness != Harness::Mock) {
        const std::string init_msg = rt.adapter->encode_initialize(rt.next_req_id++, rt.startup_context);
        if (!init_msg.empty()) {
            Status ws = rt.proc->write_line(init_msg);
            if (!ws.is_ok()) return end_unspoken_driver(rt, std::move(ws));
        }
        const grok_batch::McpCommand* mcp_cmd = rt.seat_mcp.has_value() ? &rt.seat_mcp->mcp_command : nullptr;
        const std::uint64_t open_id = rt.next_req_id++;
        // Row 1.16: Antigravity's instructions on the session it opens or loads; Grok's and Muse's owed to the first
        // prompt of a conversation the driver begins (none for one it resumes, which has them).
        const std::string open_msg = with_session_open_instructions(
            rt.snap.config.harness,
            rt.adapter->encode_session_open(open_id, session_working_dir(rt.snap.config), rt.snap.vendor_session_id,
                                            rt.snap.config.include_project_tools, model_given(rt),
                                            rt.snap.config.effort, mcp_cmd),
            rt.startup_context);
        rt.snap.instructions_owed = instructions_ride_first_prompt(rt.snap.config.harness) &&
                                    (rt.snap.vendor_session_id.empty() || rt.snap.instructions_owed);
        if (!open_msg.empty()) {
            Status ws = rt.proc->write_line(open_msg);
            if (!ws.is_ok()) return end_unspoken_driver(rt, std::move(ws));
            // Row 2.3: Grok, Antigravity and Muse boot as Codex does. No turn is written until the open answers with
            // the session id (v1 backends.py acp() 2218 and muse() 2880 await it before acp_prompt and muse_prompt).
            rt.codex_boot = Runtime::CodexBoot::OpenThread;
            rt.codex_boot_req_id = open_id;
            rt.codex_boot_started_ms.reset();
        }
        ask_catalog(rt);
    }
    return Status::ok();
}

Status DriverSessionManager::end_unspoken_driver(Runtime& rt, Status why) {
    // It ended, or closed its input, before its first line. Down, as after a failed Codex boot: its exit starts no
    // other by itself, or a program that ends at once would be started again at every exit for as long as a prompt waits.
    end_driver_now(rt, last_now_ms_);
    rt.proc.reset();
    reset_dead_driver(rt);
    rt.snap.driver_down = true;
    Status ps = persist_session(rt.snap);
    return ps.is_ok() ? why : ps;
}

bool DriverSessionManager::reap_failed_codex_boot(Runtime& rt) {
    if (!rt.codex_boot_reaping) return true;
    if (rt.proc && !rt.proc->poll_exit().exited) return false;
    rt.proc.reset();
    rt.codex_boot_reaping = false;
    return true;
}

void DriverSessionManager::count_failed_start(Runtime& rt, const std::string& why) const {
    // After kMaxFailedStarts in a row nexus starts it no more until the next prompt. A missing login is its own hold,
    // not a failed start; nor is a login the network kept from being asked about (sign_in.cpp ask_login_reach, login_cut).
    if (rt.finished_since_start || rt.snap.sign_in_held || rt.reach.cut || rt.reach.check != 0) return;
    if (++rt.snap.failed_starts < kMaxFailedStarts || rt.snap.starts_held || faults_.starts_never_held) return;
    rt.snap.starts_held = true;
    std::string last = scrub_text(why);
    while (!last.empty() && last.back() == '.') last.pop_back();
    // v1's words (supervisor.cpp:1915-1924).
    rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
        SessionSnapshot::TranscriptItem::Kind::Notice, 0,
        "nexus stopped starting " + rt.snap.config.ai_name + "'s driver after " +
            std::to_string(rt.snap.failed_starts) + " failed starts in a row. The last: " + last +
            ". Your next prompt to " + rt.snap.config.ai_name + " tries again."});
}

Status DriverSessionManager::start_for_turn(Runtime& rt) {
    const std::uint32_t before = rt.snap.failed_starts;
    Status ss = start_driver(rt.snap.config.session_id);
    // After a failed commit nothing more is kept: fail-stop.
    if (!ss.is_ok() && !rt.proc && !store_.failed()) {
        end_start_wait(rt);  // refused before the gate, an earlier wait of its start is over too: it is not refused twice
        hold_if_no_login(rt, ss);
    }
    rt.start_refused = !ss.is_ok() && !store_.failed() && start_was_refused(rt, ss);
    rt.start_failed = !ss.is_ok() && !store_.failed() && !rt.start_refused;
    if (rt.start_refused) {
        // Down, as after a refusal that came later (start_gate.cpp refuse_start): what waits is tried again when what it
        // lacked has changed, or at the next prompt or message.
        if (!rt.proc) rt.snap.driver_down = true;
        return ss;
    }
    // A boot that failed inside the start has counted itself (fail_codex_boot).
    if (rt.start_failed && !rt.proc && rt.snap.failed_starts == before) start_did_fail(rt, ss);
    return ss;
}

void DriverSessionManager::start_did_fail(Runtime& rt, const Status& why) {
    rt.finished_since_start = false;
    count_failed_start(rt, why.message());
    owe_recovery(rt, false, last_now_ms_);  // what it leaves shown is cleared (v1 abandon)
    retry_failed_start(rt);
    // There was no process whose end says what failed.
    rt.snap.last_turn_errored = true;
    rt.snap.last_error_code = "start_failed";
    rt.snap.last_error_message = scrub_text(why.message());
    (void)persist_session(rt.snap);
}

Status DriverSessionManager::start_for_message(const std::string& session_id) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (rt.snap.starts_held) {
        rt.snap.starts_held = false;
        rt.snap.failed_starts = 0;
    }
    const bool was_down = std::exchange(rt.snap.driver_down, false);
    end_refused_driver(rt);  // one that runs on a refused or replaced login is not what the message needs
    if (Status as = apply_settings(rt); !as.is_ok()) return as;
    Status ss = start_for_turn(rt);
    if (!ss.is_ok() && was_down) rt.snap.driver_down = true;
    return ss;
}

Status DriverSessionManager::fail_codex_boot(Runtime& rt, std::string reason) {
    count_failed_start(rt, reason);
    end_driver_now(rt, last_now_ms_);
    reset_dead_driver(rt);
    // The POSIX handle destructor does not wait. Close drains a child it SIGKILLed and left unreaped.
    rt.codex_boot_reaping = rt.proc != nullptr;
    (void)reap_failed_codex_boot(rt);
    rt.snap.driver_down = true;
    rt.snap.last_turn_errored = true;
    // v1 reports a failed boot as the harness error (driver.py:1888-1899); Codex keeps its own code.
    rt.snap.last_error_code = rt.snap.config.harness == Harness::Codex ? "codex_startup" : "harness";
    rt.snap.last_error_message = scrub_text(reason);  // it may quote the harness
    Status ps = persist_session(rt.snap);
    // A harness that would not start is tried again after the recovery's wait (v1: its driver fails the turn, and a fresh
    // one follows), at the next poll once those are spent; kMaxFailedStarts in a row end it either way.
    start_what_waits(rt);
    // Not when the network cut it: its login is asked about again by itself, or it was given up for good (sign_in.cpp): that
    // failure stands until the next prompt.
    const bool given_up = rt.reach.said > kMaxCutsSaid;
    if (given_up) rt.work_owed = false;
    if (!rt.snap.sign_in_held && !rt.recovery.spent() && !network_cut(rt) && !given_up) {
        owe_recovery(rt, false, last_now_ms_);
        if (rt.recovery.owed) rt.work_owed = false;
    }
    if (rt.restart) fail_pending_restart(rt.snap.config.ai_name, reason);
    return ps.is_ok() ? Status::failed(std::move(reason)) : ps;
}

namespace {

std::string lowered(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return out;
}

// v1's words for a session the harness no longer has (drivers/rpc/nexus_rpc/driver.py:546-551).
bool session_was_lost(std::string_view words) {
    const std::string detail = lowered(words);
    for (const char* s : {"not found", "unknown session", "no rollout found", "does not exist"}) {
        if (detail.find(s) != std::string::npos) return true;
    }
    return false;
}

}  // namespace

Status DriverSessionManager::reopen_lost_session(Runtime& rt, std::uint64_t now_ms) {
    rt.snap.vendor_session_id.clear();
    rt.snap.vendor_session_dir.clear();
    rt.snap.summary_owed = rt.snap.summary_owed || (rt.snap.next_turn > 1 && !rt.snap.transcript.empty());
    // A new conversation has none of the standing instructions: on its open, or owed to its first prompt (row 1.16).
    if (rt.startup_context.empty()) compose_startup_text(rt, seat_is_admin(rt.snap.config.ai_name));
    rt.snap.instructions_owed = instructions_ride_first_prompt(rt.snap.config.harness);
    rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
        SessionSnapshot::TranscriptItem::Kind::Notice, 0,
        "The harness could not find the saved conversation. A new one is started."});
    if (Status ps = persist_session(rt.snap); !ps.is_ok()) {
        (void)fail_codex_boot(rt, "Could not save the new conversation. Restart the driver to retry.");
        return ps;
    }
    rt.codex_boot = Runtime::CodexBoot::OpenThread;
    rt.codex_boot_started_ms = now_ms;
    rt.codex_boot_req_id = rt.next_req_id++;
    rt.adapter->set_command_clock(now_ms);
    const grok_batch::McpCommand* mcp_cmd = rt.seat_mcp.has_value() ? &rt.seat_mcp->mcp_command : nullptr;
    const std::string line = with_session_open_instructions(
        rt.snap.config.harness,
        rt.adapter->encode_session_open(rt.codex_boot_req_id, session_working_dir(rt.snap.config), "",
                                        rt.snap.config.include_project_tools, model_given(rt),
                                        rt.snap.config.effort, mcp_cmd),
        rt.startup_context);
    if (Status ws = rt.proc->write_line(line); !ws.is_ok())
        return fail_codex_boot(rt, "Could not open a new conversation. Restart the driver to retry.");
    return Status::ok();
}

Status DriverSessionManager::advance_codex_boot(Runtime& rt, std::string_view line, std::uint64_t now_ms) {
    if (rt.closing_since_ms) return Status::ok();
    if (rt.snap.config.harness != Harness::Codex) {
        // Row 2.3: Grok, Antigravity and Muse while their session opens. An ACP notification is dropped, as v1 drops
        // every one during the open but Grok's model list (capture_replay, backends.py:2197-2202): on a load it is the
        // conversation's replay, and Muse's while it loads is too. An answer, a request the agent waits on, or a
        // notification of a new Muse session goes to the adapter as ever. The open's own answer ends the boot, with the session id the adapter bound from it, or as a
        // failed boot; a session the harness lost is opened anew.
        JsonValue doc;
        if (!parse_vendor_json(line, doc, proto::kMaxVendorLineBytes, proto::kMaxVendorLineValues).is_ok() ||
            !doc.is_object()) {
            return Status::ok();
        }
        const std::string asked = doc.get_str("method").value_or("");
        const bool loading = !rt.snap.vendor_session_id.empty();
        if (rt.snap.config.harness == Harness::Muse && rt.codex_boot != Runtime::CodexBoot::OpenThread &&
            asked.empty() && doc.get_u64("id") == rt.codex_boot_req_id) {
            return advance_muse_boot(rt, doc, now_ms);  // muse_host.cpp: what comes before its open and after it
        }
        const bool replays = rt.snap.config.harness != Harness::Muse ||
                             (loading && rt.codex_boot == Runtime::CodexBoot::OpenThread);
        if (!asked.empty() && !doc.get("id") && replays &&
            !(rt.snap.config.harness == Harness::Grok && asked == "_x.ai/models/update") &&
            !(rt.snap.config.harness == Harness::Muse && asked == "mcpServer/forfeited")) {  // no replay (tool_link.h)
            return Status::ok();
        }
        const std::string method = open_method(rt.snap.config.harness, loading);
        const bool open_answer = asked.empty() && doc.get_u64("id") == rt.codex_boot_req_id;
        const JsonValue* result = doc.get("result");
        if (open_answer && (doc.get("error") || !result || !result->is_object())) {
            const JsonValue* err = doc.get("error");
            const std::string words = err ? err->get_str("message").value_or("") : std::string();
            if (loading && session_was_lost(words)) return reopen_lost_session(rt, now_ms);
            // v1's test of an open refused for want of a login (login_words.h, driver.py:540-582), or of one whose network
            // failed, which keeps the login.
            if (const auto login = err ? rpc_login_refusal(method, *err, std::nullopt) : std::nullopt) {
                return boot_login_refused(rt, *login, now_ms);
            }
            return fail_codex_boot(rt, refused_words(method, err));
        }
        std::vector<proto::DriverMessage> evs;
        const Status fed = rt.adapter->feed_vendor_line(line, 0, evs, now_ms, false, rt.snap.stopped_children);
        write_agent_replies(rt.snap.config.session_id, *rt.adapter, rt.proc.get(),
                            [this](std::string_view said) { return scrub_text(said); });
        if (fed.is_ok()) {
            for (const auto& ev : evs) {
                Status as = apply_driver_message(rt, ev, now_ms);
                if (!as.is_ok()) return as;
            }
        }
        // An account check that failed while the session opened ended this driver (sign_in.cpp end_unchecked_driver).
        if (!rt.proc || rt.codex_boot_reaping) return Status::ok();
        if (!open_answer) {
            // An earlier call's answer: the open's own time starts now, as each of v1's calls has its own.
            // (Muse's calls have none ahead of them; an answer to an approval of nexus's says nothing of the step.)
            if (asked.empty() && rt.snap.config.harness != Harness::Muse) rt.codex_boot_started_ms = now_ms;
            return Status::ok();
        }
        if (rt.adapter->vendor_session_id().empty() || rt.snap.vendor_session_id.empty()) {
            return fail_codex_boot(rt, "The harness answered " + method + " with no session id.");
        }
        if (rt.snap.config.harness == Harness::Muse) return settle_muse_boot(rt, *result, now_ms);
        rt.codex_boot = Runtime::CodexBoot::Ready;
        // Antigravity's room names the nexus tools again as soon as its session is open: a load may rewrite the file.
        if (rt.snap.config.harness == Harness::Antigravity && rt.snap.config.include_project_tools &&
            !rt.antigravity_mcp_written) {
            write_antigravity_seat_mcp_config(rt);
        }
        return Status::ok();
    }
    JsonValue doc;
    if (!parse_vendor_json(line, doc, proto::kMaxVendorLineBytes, proto::kMaxVendorLineValues).is_ok()) return Status::ok();
    // It can say so before it answers the thread's open.
    std::vector<proto::DriverMessage> failed;
    if (rt.adapter->take_codex_tools_failure(doc, 0, failed)) return apply_driver_message(rt, failed.front(), now_ms);
    if (doc.get("method") || doc.get_u64("id") != rt.codex_boot_req_id) return Status::ok();
    const auto* result = doc.get("result");
    const bool initializing = rt.codex_boot == Runtime::CodexBoot::Initialize;
    if (rt.codex_boot == Runtime::CodexBoot::ReadAccount) {
        Status as = codex_account_answered(rt, doc, now_ms);  // sign_in.cpp
        if (!as.is_ok() || rt.codex_boot != Runtime::CodexBoot::ReadAccount) return as;
        rt.codex_boot = Runtime::CodexBoot::OpenThread;
        rt.codex_boot_started_ms = now_ms;
        rt.codex_boot_req_id = rt.next_req_id++;
        const grok_batch::McpCommand* mcp_cmd = rt.seat_mcp.has_value() ? &rt.seat_mcp->mcp_command : nullptr;
        // Row 1.16: Codex's standing instructions are the thread's developerInstructions, new or resumed.
        Status ws = rt.proc->write_line(with_session_open_instructions(
            Harness::Codex,
            rt.adapter->encode_session_open(rt.codex_boot_req_id, rt.snap.config.project_dir,
                                            rt.snap.vendor_session_id, rt.snap.config.include_project_tools,
                                            model_given(rt), rt.snap.config.effort, mcp_cmd),
            rt.startup_context));
        if (!ws.is_ok()) return fail_codex_boot(rt, "Could not open a Codex thread. Restart the driver to retry.");
        return Status::ok();
    }
    if (doc.get("error") || !result || !result->is_object()) {
        const JsonValue* err = doc.get("error");
        if (!initializing && !rt.snap.vendor_session_id.empty() && err &&
            session_was_lost(err->get_str("message").value_or(""))) {
            return reopen_lost_session(rt, now_ms);
        }
        return fail_codex_boot(rt, initializing
            ? "Codex initialize failed. Restart the driver to retry."
            : "Codex thread open failed. Restart the driver to retry.");
    }
    if (initializing) {
        Status ws = rt.proc->write_line(rt.adapter->encode_initialized());
        if (!ws.is_ok()) return fail_codex_boot(rt, "Could not send Codex initialized. Restart the driver to retry.");
        rt.codex_boot = Runtime::CodexBoot::ReadAccount;
        rt.codex_boot_started_ms = now_ms;
        rt.codex_boot_req_id = rt.next_req_id++;
        ws = rt.proc->write_line(rt.adapter->encode_account_read(rt.codex_boot_req_id));
        if (!ws.is_ok()) return fail_codex_boot(rt, "Could not read the Codex account. Restart the driver to retry.");
        return Status::ok();
    }
    const auto* thread = result->get("thread");
    const auto id = thread ? thread->get_str("id").value_or("") : "";
    if (id.empty() || (!rt.snap.vendor_session_id.empty() && id != rt.snap.vendor_session_id)) {
        return fail_codex_boot(rt, "Codex returned an invalid thread ID. Restart the driver to retry.");
    }
    auto previous_id = std::exchange(rt.snap.vendor_session_id, id);
    rt.snap.vendor_session_dir = session_working_dir(rt.snap.config);
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) {
        rt.snap.vendor_session_id = std::move(previous_id);
        (void)fail_codex_boot(rt, "Could not save the Codex thread. Restart the driver to retry.");
        return ps;
    }
    rt.adapter->bind_codex_thread(rt.snap.vendor_session_id);
    // The thread result never reaches feed_vendor_line. A name that cannot be stored is logged there and does not
    // fail the open.
    if (thread != nullptr && thread->is_object()) {
        std::vector<proto::DriverMessage> named;
        rt.adapter->take_codex_thread_name(*thread, named);
        for (const auto& ev : named) (void)apply_driver_message(rt, ev, now_ms);
    }
    rt.codex_boot = Runtime::CodexBoot::Ready;
    // The goal the thread holds already. One that cannot be asked is not worth the driver (v1 backends.py:1789, optional).
    (void)rt.proc->write_line(rt.adapter->encode_goal_query());
    ask_catalog(rt);
    return Status::ok();
}

void DriverSessionManager::drop_session_of_other_dir(Runtime& rt) {
    SessionSnapshot& s = rt.snap;
    const std::string works_in = session_working_dir(s.config);
    if (s.vendor_session_id.empty() || s.vendor_session_dir.empty() || s.vendor_session_dir == works_in) {
        return;
    }
    std::error_code a, b;
    const auto was = std::filesystem::canonical(s.vendor_session_dir, a);
    const auto now = std::filesystem::canonical(works_in, b);
    if (!a && !b && was == now) return;  // two spellings of one directory
    log_line("nexus drivers[" + s.config.session_id + "]: " + s.config.ai_name + " now works in " +
             works_in + ", and its conversation was held in " + s.vendor_session_dir +
             ", where it cannot be resumed from here: it starts afresh, given a summary with the next prompt");
    s.vendor_session_id.clear();
    s.vendor_session_dir.clear();
    s.summary_owed = s.summary_owed || (s.next_turn > 1 && !s.transcript.empty());
    rt.adapter = std::make_unique<HarnessAdapter>(s.config.harness);
    configure_adapter_context(rt);
}

void DriverSessionManager::lose_conversation(Runtime& rt) {
    SessionSnapshot& s = rt.snap;
    log_line("nexus drivers[" + s.config.session_id + "]: the harness does not have " + s.config.ai_name +
             "'s conversation " + s.vendor_session_id + ": it starts afresh, given a summary with the next prompt");
    s.vendor_session_id.clear();
    s.vendor_session_dir.clear();
    s.summary_owed = s.summary_owed || (s.next_turn > 1 && !s.transcript.empty());
    rt.resuming = false;
    rt.conversation_lost = true;
    if (s.open_turn == 0 || s.open_turn_is_wake || s.stopped_by_person) return;  // a wake has no prompt for the new one
    // What was written into the turn, and what was not yet, behind the prompt that opened it (give_back.h).
    rt.adapter->withdraw_untaken_steers();
    (void)give_back_steers(s, false, rt.adapter->take_untaken_steers(), std::move(s.pending_steers),
                           harness_holds_goals(s.config.harness));
    s.pending_steers.clear();
    s.in_flight_steers.clear();
    s.untaken_steers.clear();
    s.queue.push_front({scrub_text(rt.open_prompt), s.open_turn_is_peer, false, true});
    s.queue.front().command = rt.settings.command_turn == s.open_turn;
    s.queue.front().unfinished = s.turn_request && s.turn_request->unfinished;
    // It keeps the give the bus knows it by: the queue has it, and nothing is unknown of it.
    s.queue.front().give = std::exchange(s.opening_give, 0);
    forget_queued_gives(s);
    take_back_ended_notice(rt);
    s.open_turn = 0;
    s.open_turn_is_peer = false;
    s.return_carried = false;  // one it was given is owed still
}

bool DriverSessionManager::resume_refused(const Runtime& rt, std::string_view line, bool from_stderr) const {
    // v1.0.80 drivers/claude/src/driver.ts:509. On stdout only as the error of a turn that never was.
    return rt.resuming && line.find("No conversation found with session ID") != std::string_view::npos &&
           (from_stderr || line.find("\"is_error\":true") != std::string_view::npos);
}

std::string DriverSessionManager::turn_prompt(const Runtime& rt, std::string_view prompt, bool is_peer, bool shown,
                                              const TurnWords& with, std::string_view source) const {
    // What became of the last driver's background work, ahead of everything else (v1 Supervisor's send).
    std::string full_prompt = with.ended_work ? rt.snap.ended.block() : std::string();
    if (with.returned) {
        const std::string repeat = rt.snap.return_sent_count > 0 ? " (possibly repeated)" : "";
        if (!full_prompt.empty()) full_prompt.pop_back();  // one block of nexus's own words before the prompt, not two
        full_prompt += "[" + rt.snap.last_return_notice + repeat + "]\n\n";
    }
    full_prompt += with.away;
    full_prompt += rt.snap.note_owed;
    // The conversation so far, as it was put together when it was left behind, or else as it is now.
    if (with.summary) {
        full_prompt += rt.snap.summary_text.empty()
                           ? fresh_session_summary(rt.snap.config.ai_name, rt.snap.transcript, prompt, is_peer, shown, source)
                           : rt.snap.summary_text;
    }
    if (with.unfinished) full_prompt += kUnfinished;
    full_prompt += prompt;
    return full_prompt;
}

std::string DriverSessionManager::turn_line(const Runtime& rt, const std::string& full_prompt, std::uint64_t turn,
                                            std::uint64_t p0_req_id, bool is_wake, bool is_peer) const {
    if (rt.snap.config.harness == Harness::Mock) {
        return proto::encode_server_message(proto::Send{turn, full_prompt, is_wake, false, is_peer});
    }
    const std::string line = rt.adapter->encode_turn_start(p0_req_id, turn, rt.snap.vendor_session_id, full_prompt,
                                                           model_given(rt), rt.snap.config.effort);
    return rt.snap.instructions_owed
               ? with_first_prompt_instructions(rt.snap.config.harness, line, rt.startup_context)
               : line;
}

bool DriverSessionManager::queued_prompt_fits(const Runtime& rt, std::string_view prompt, bool is_peer) const {
    // Recovery notices that would make the line too large can wait for a later turn; what the AI is told of its account or
    // its conversation goes with this one.
    const std::string line = turn_line(rt, rt.snap.note_owed + rt.snap.summary_text + std::string(prompt), proto::kMaxTurn,
                                       proto::kMaxInteger, false, is_peer);
    return line.size() + pictures_to_come(rt, prompt) <= max_write_line_bytes(rt.snap.config.harness);
}

bool DriverSessionManager::unwritten_work_fits(const Runtime& rt) const {
    if (rt.snap.pending_steers.empty() && !rt.snap.deferred_person_prompt && !rt.snap.deferred_bus_prompt &&
        rt.unsent_peer_text.empty()) return true;

    std::vector<SessionSnapshot::QueuedPrompt> unwritten;
    const auto append = [&](const SessionSnapshot::PendingSteer& steer) {
        unwritten.push_back({scrub_text(steer.text), !steer.person, false, false, shown_already(steer)});
        unwritten.back().give = steer.give;
    };
    // Deferred openers with durable bodies already occupy their space in the serialized head.
    if (!rt.unsent_peer_text.empty()) {
        unwritten.push_back({rt.unsent_peer_text, true, false, true});
        unwritten.back().give = rt.unsent_peer_give;
        unwritten.back().replay_order = rt.unsent_peer_replay_order;
    }
    for (const auto& steer : rt.snap.pending_steers) {
        if (steer.queued_person_parts == 0) append(steer);
    }
    return serialize_session(rt.snap, false, unwritten, /*save_pending_steers=*/false).size() <= store::kMaxValueBytes;
}

Status DriverSessionManager::open_turn_internal(Runtime& rt, std::string prompt, bool is_wake,
                                                std::uint64_t now_ms, std::uint64_t* turn_out,
                                                bool is_peer, const SessionSnapshot::QueuedPrompt* queued,
                                                bool adopt, bool* queue_restored, bool* delivery_uncertain) {
    (void)now_ms;
    if (rt.snap.open_turn != 0 && !faults_.allow_overlapping_turns) {
        return Status::conflict("OneTurn invariant: session already has open turn " +
                                std::to_string(rt.snap.open_turn));
    }
    if (rt.closing_since_ms) return Status::refused("driver is closing; retry after it exits");
    if (rt.snap.driver_down || rt.snap.sign_in_held) {
        return Status::refused("cannot open turn while driver is down or held for sign-in");
    }
    if (rt.snap.limit.waits != SessionSnapshot::Limit::Waits::No && !faults_.wake_while_throttled) return Status::refused("held at a usage limit");
    end_refused_driver(rt, adopt);  // sign_in.cpp: a turn never opens on a driver that holds a refused login
    if (!adopt) replace_host_without_tools(rt);
    // The harness's own turn runs already: a setting waits for the next turn, never ending the driver under it.
    if (!adopt) {
        if (Status as = apply_settings(rt); !as.is_ok()) return as;
    }
    // start_driver also re-decides a live driver: one started under a decision that no longer holds is restarted.
    // One that runs and may not start any more (tab_start.h) gets no other turn: start_driver stops it and says why.
    if (!rt.snap.driver_alive || rt.proc == nullptr || launch_key(rt.snap.config) != rt.started_key ||
        start_refused(rt.snap.config) || owes_unread_definition(rt)) {
        // The harness's own turn is gone with the driver that ran it: there is nothing to adopt in a fresh one.
        if (adopt) return Status::refused("the harness's own turn ended with its driver");
        // After kMaxFailedStarts in a row nothing starts it until a prompt (submit_prompt) tries again.
        if (rt.snap.starts_held) {
            return Status::refused("nexus stopped starting this driver after " + std::to_string(rt.snap.failed_starts) +
                                   " failed starts in a row; the next prompt tries again");
        }
        Status ss = start_for_turn(rt);
        if (!ss.is_ok()) return ss;
    }

    const Unspent unspent = unspent_give(rt.snap.config.session_id);
    const auto& give = unspent.bus;
    const bool timer_only = give ? !give->contains_mail : queued && queued->timer_only;
    const std::uint64_t attempt = give ? (give->contains_mail ? give->attempt : 0) : (queued ? queued->give : 0);
    const auto replay_order = give ? give->replay_order : (queued ? queued->replay_order : 0);
    const bool shown = queued != nullptr && queued->shown;
    const bool command = queued != nullptr && queued->command;
    const bool boots = rt.start_owed || rt.codex_boot != Runtime::CodexBoot::Ready || waits_to_start(rt);
    // The pictures it names are read and fitted first (prompt_images.cpp): until then it is the queue's first, and what
    // waits stays behind it (v1 driver.ts and backends.py with_images, before the prompt is written).
    bool pictures = false;
    if (!boots && !adopt && !is_wake && !command && names_incoming(prompt)) {
        prompt = scrub_text(prompt);
        pictures = !images_ready(rt, prompt);
    }
    if (boots || pictures) {
        if (give && give->must_write_now) return Status::refused(std::string(kSplitBeforeQueue));
        std::string scrubbed = scrub_text(prompt);
        if (!queued_prompt_fits(rt, scrubbed, is_peer)) return Status::refused(std::string(kPromptLineTooLarge));
        // A wake goes ahead of what waits, as where nothing boots (v1 Supervisor::putFirst, supervisor.cpp:2760).
        SessionSnapshot::QueuedPrompt waits{std::move(scrubbed), is_peer, is_wake};
        if (queued != nullptr) {
            waits.shown = queued->shown;
            waits.command = queued->command;
            waits.unfinished = queued->unfinished;
            waits.restored_opener = queued->restored_opener;
            waits.bus_shown = queued->bus_shown;
            waits.bus_ids = queued->bus_ids;
            waits.source = queued->source;
            waits.resumes_stopped_session = queued->resumes_stopped_session;
        }
        waits.goes_on = queued != nullptr ? queued->goes_on : is_wake;
        waits.give = attempt;
        waits.timer_only = timer_only;
        waits.replay_order = replay_order;
        auto at = (is_wake || waits.resumes_stopped_session) ? rt.snap.queue.begin() : rt.snap.queue.end();
        if (pictures && queued != nullptr) {
            at = rt.snap.queue.begin();     // where it was
        } else if (waits.restored_opener) {
            at = rt.snap.queue.begin();
            if (at != rt.snap.queue.end() && at->is_wake) ++at;
        } else if (waits.replay_order != 0) {
            at = replay_queue_position(rt.snap.queue, waits.replay_order, /*restoring=*/true);
        }
        const auto inserted = rt.snap.queue.insert(at, std::move(waits));
        if (turn_out) *turn_out = 0;
        Status ps = persist_session_given(rt.snap, BusGivenAs::Queued);
        if (!ps.is_ok()) rt.snap.queue.erase(inserted);
        return ps;
    }
    if (command && rt.snap.config.harness == Harness::Codex) {
        if (turn_out) *turn_out = 0;
        return write_codex_goal(rt, prompt, shown);
    }

    // Whether the transcript has the prompt's entry already, so that a summary leaves it out.
    const bool entered = queued != nullptr && (queued->shown || (queued->bus_shown && queued->bus_shown->empty()));
    const std::string_view source = queued != nullptr ? std::string_view(queued->source) : std::string_view();
    // An own turn of the harness is written nothing, and a command nothing beside itself.
    const bool alone = adopt || command;
    TurnWords with{rt.snap.ended.owed() && !alone, rt.snap.return_owed > 0 && !alone, rt.snap.summary_owed && !alone,
                   queued != nullptr && queued->unfinished && !queued->is_wake && !queued->command, {}};
    // The person's prompt, and nexus's own word to go on, has the return summary; a wake of the harness's own keeps it for the
    // next (v1 src/server/supervisor.cpp:2403), and a message's turn has it from the bus.
    const bool harness_wake = is_wake && (queued == nullptr || !queued->goes_on || prompt == rt.snap.held_wake);  // one kept is still its own
    const bool summed = !is_peer && !harness_wake && !alone && !give &&
                        !(queued != nullptr && queued->bus_shown) && !prompt.empty();
    if (summed && return_summary_) with.away = scrub_text(return_summary_(rt.snap.config.session_id));
    const bool none_away = with.away.empty();
    std::string full_prompt = command ? prompt : turn_prompt(rt, prompt, is_peer, entered, with, source);
    // A command is read as one only when it is the whole of the prompt: the instructions wait for the next.
    const bool instructions_wait = command && std::exchange(rt.snap.instructions_owed, false);
    const std::uint64_t turn = rt.snap.next_turn;
    const std::uint64_t p0_req_id = (rt.snap.config.harness == Harness::Mock) ? 0ULL : rt.next_req_id;
    // A driver handed over by a swap still owing its instructions was composed by the process before this one.
    if (rt.snap.instructions_owed && rt.startup_context.empty()) {
        compose_startup_text(rt, seat_is_admin(rt.snap.config.ai_name));
    }
    rt.unsent_prompt.clear();
    rt.unsent_peer_text.clear();
    rt.unsent_peer_give = 0;
    rt.unsent_peer_replay_order = 0;
    rt.snap.deferred_person_prompt.reset();
    rt.snap.deferred_bus_prompt.reset();
    std::string line = adopt ? std::string() : turn_line(rt, full_prompt, turn, p0_req_id, is_wake, is_peer);
    // What makes it too large is still owed: the prompt goes, and each of nexus's own words waits for a smaller one.
    for (bool TurnWords::*word : {&TurnWords::ended_work, &TurnWords::returned, &TurnWords::summary, &TurnWords::unfinished}) {
        if (!(with.*word) || line.size() <= max_write_line_bytes(rt.snap.config.harness)) continue;
        with.*word = false;
        full_prompt = turn_prompt(rt, prompt, is_peer, entered, with, source);
        line = turn_line(rt, full_prompt, turn, p0_req_id, is_wake, is_peer);
    }
    if (!with.away.empty() && line.size() > max_write_line_bytes(rt.snap.config.harness)) {
        with.away.clear();
        full_prompt = turn_prompt(rt, prompt, is_peer, entered, with, source);
        line = turn_line(rt, full_prompt, turn, p0_req_id, is_wake, is_peer);
    }
    if (line.size() > max_write_line_bytes(rt.snap.config.harness)) {
        rt.snap.instructions_owed = rt.snap.instructions_owed || instructions_wait;
        return Status::refused(std::string(kPromptLineTooLarge));
    }
    // A slash command is the harness's own and opens no turn that reads what rides. A line written later may never be.
    TurnRider rider;
    const auto first = prompt.find_first_not_of(" \t\r\n");
    const bool written_later = !adopt && (rt.adapter->own_turn_running() || muse_model_changed(rt) || acp_settings_wait(rt));
    if (turn_rider_ && !alone && !written_later && (first == std::string::npos ? is_wake : prompt[first] != '/')) {
        rider = turn_rider_(rt.snap.config.ai_name, rt.snap.config.session_id);
    }
    if (!rider.text.empty()) {
        std::string with_rider = turn_line(rt, full_prompt + rider.text, turn, p0_req_id, is_wake, is_peer);
        if (with_rider.size() <= max_write_line_bytes(rt.snap.config.harness)) {
            line = std::move(with_rider);
            full_prompt += rider.text;
        } else {
            rider = {};
        }
    }

    // Narrow O(1) rollback snapshot (never copies transcript vector) + adapter turn-context snapshot.
    const bool prev_instructions_owed = rt.snap.instructions_owed || instructions_wait;
    const bool prev_summary_carried = rt.snap.summary_carried;
    const bool prev_instructions_carried = rt.snap.instructions_carried;
    const bool prev_return_carried = rt.snap.return_carried;
    const auto prev_return_sent_count = rt.snap.return_sent_count;
    const std::uint64_t prev_ended_turn = rt.snap.ended.turn;
    const std::uint64_t prev_next_turn = rt.snap.next_turn;
    const std::uint64_t prev_open_turn = rt.snap.open_turn;
    const auto prev_opening_give = rt.snap.opening_give;
    const auto prev_deferred_write_turn = rt.snap.deferred_write_turn;
    const bool prev_deferred_write_is_self_timer = rt.snap.deferred_write_is_self_timer;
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
    const bool prev_go_on_owed = rt.snap.go_on_owed;
    const bool prev_sign_in_go_on_owed = rt.snap.sign_in_go_on_owed;
    const bool prev_wake_pending = rt.snap.wake_pending;
    std::string prev_held_wake = rt.snap.held_wake;
    const std::size_t prev_transcript_size = rt.snap.transcript.size();
    const std::uint64_t prev_req_id = rt.next_req_id;
    const HarnessAdapter::TurnContextSnapshot prev_adapter_ctx = rt.adapter->snapshot_turn_context();
    // The previous turn's steer lists (Done keeps delivered and refused between turns) are moved aside, not
    // copied, and moved back on rollback.
    const auto previous_gives = rt.snap.turn_gives;
    const auto previous_unwritten = rt.snap.unwritten_turn_gives;
    std::deque<SessionSnapshot::PendingSteer> prev_pending_steers = std::move(rt.snap.pending_steers);
    std::vector<std::uint64_t> prev_in_flight_steers = std::move(rt.snap.in_flight_steers);
    std::vector<std::uint64_t> prev_untaken_steers = std::move(rt.snap.untaken_steers);
    std::vector<std::uint64_t> prev_delivered_steers = std::move(rt.snap.delivered_steers);
    std::vector<std::uint64_t> prev_refused_steers = std::move(rt.snap.refused_steers);
    std::string prev_last_error_code = std::move(rt.snap.last_error_code);
    std::string prev_last_error_message = std::move(rt.snap.last_error_message);

    auto restore_in_memory = [&]() {
        rt.snap.instructions_owed = prev_instructions_owed;
        rt.snap.summary_carried = prev_summary_carried;
        rt.snap.instructions_carried = prev_instructions_carried;
        rt.snap.return_carried = prev_return_carried;
        rt.snap.return_sent_count = prev_return_sent_count;
        rt.snap.ended.turn = prev_ended_turn;
        rt.snap.note_carried = 0;
        rt.snap.told_turn = 0;
        rt.snap.next_turn = prev_next_turn;
        rt.snap.open_turn = prev_open_turn;
        rt.snap.opening_give = prev_opening_give;
        rt.snap.deferred_write_turn = prev_deferred_write_turn;
        rt.snap.deferred_write_is_self_timer = prev_deferred_write_is_self_timer;
        rt.snap.deferred_person_prompt.reset();
        rt.snap.deferred_bus_prompt.reset();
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
        rt.snap.go_on_owed = prev_go_on_owed;
        rt.snap.sign_in_go_on_owed = prev_sign_in_go_on_owed;
        rt.snap.wake_pending = prev_wake_pending;
        rt.snap.held_wake = std::move(prev_held_wake);
        rt.snap.transcript.resize(prev_transcript_size);
        rt.next_req_id = prev_req_id;
        rt.adapter->restore_turn_context(prev_adapter_ctx);
        rt.snap.turn_gives = previous_gives;
        rt.snap.unwritten_turn_gives = previous_unwritten;
        rt.snap.pending_steers = std::move(prev_pending_steers);
        rt.snap.in_flight_steers = std::move(prev_in_flight_steers);
        rt.snap.untaken_steers = std::move(prev_untaken_steers);
        rt.snap.delivered_steers = std::move(prev_delivered_steers);
        rt.snap.refused_steers = std::move(prev_refused_steers);
    };

    rt.snap.return_carried = with.returned;
    if (with.returned) ++rt.snap.return_sent_count;
    if (with.ended_work) rt.snap.ended.turn = turn;  // kept until the driver speaks of this turn
    rt.snap.instructions_carried = rt.snap.instructions_owed;  // they ride this prompt, and its record says so
    rt.snap.instructions_owed = instructions_wait;
    // Neither a command's line has them nor the harness's own turn, which is written nothing.
    // They are owed until the driver speaks of this turn (apply_driver_message). A summary that made the line too large is
    // not among them.
    rt.snap.summary_carried = with.summary;
    const bool tells = !alone && (with.summary || !rt.snap.note_owed.empty());
    rt.snap.note_carried = tells ? rt.snap.note_owed.size() : 0;
    rt.snap.told_turn = tells ? turn : 0;
    rt.settings.command_turn = command ? turn : 0;
    if (command) note_goal_command(rt, turn, prompt);
    if (command && prompt == kGoalClear) rt.goal_clear_tried = true;
    if (!command && !is_peer && !is_wake) rt.goal_clear_tried = false;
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
    rt.open_prompt = prompt;
    flush_turn_redactor(rt);
    rt.turn_redactor = make_turn_redactor();
    rt.snap.growing_continuing = false;
    rt.snap.pending_steers.clear();
    rt.snap.peer_steers_sent.clear();
    rt.snap.in_flight_steers.clear();
    rt.snap.untaken_steers.clear();
    rt.snap.delivered_steers.clear();
    rt.snap.refused_steers.clear();
    rt.snap.concurrent_steer_sent = false;
    rt.snap.mcp_wait_active = false;
    rt.snap.mcp_wait_nonce.clear();
    rt.snap.mcp_wait_tool.clear();
    rt.adapter->set_ignore_manage_subagents_kill(faults_.ignore_manage_subagents_kill);
    rt.adapter->set_unbounded_queue_steers(faults_.unbounded_queue_steers);
    rt.adapter->begin_turn_context(p0_req_id, full_prompt, is_wake, is_peer, now_ms);
    if (queued != nullptr && queued->bus_shown) {
        // Another AI's message is a Bus entry of its own (v1 Hub::deliverBus), one for each the turn was given.
        for (auto& row : bus_rows(*queued->bus_shown, queued->bus_ids, turn, is_peer)) rt.snap.transcript.push_back(std::move(row));
    }
    bool remember_prompt_name = false;
    if (!is_wake && !shown && !prompt.empty() && !rt.take.entry_shown &&
        !(queued != nullptr && queued->bus_shown)) {
        const std::string named_prompt = scrub_text(prompt);
        rt.snap.transcript.push_back(
            SessionSnapshot::TranscriptItem{SessionSnapshot::TranscriptItem::Kind::UserPrompt, turn, named_prompt, is_peer});
        const bool goal_line = !rt.snap.goal.empty() && named_prompt == rt.snap.goal;
        remember_prompt_name = !is_peer && !command && !goal_line;
        if (goal_line && !is_peer) {
            // The lines already there are read first. Decided, with no name, only when they give none.
            if (!note_first_person_name(store_, rt.snap, "").is_ok() ||
                !sync::note_prompt_line_decided(store_, rt.snap.config.session_id).is_ok()) {
                std::fprintf(stderr, "nexus drivers[%s]: could not keep the prompt session name\n",
                             rt.snap.config.session_id.c_str());
            }
        }
    }
    const auto keep_prompt_name = [&]() {
        if (!remember_prompt_name) return;
        remember_prompt_name = false;
        if (!note_first_person_name(store_, rt.snap, scrub_text(prompt)).is_ok()) {
            std::fprintf(stderr, "nexus drivers[%s]: could not keep the prompt session name\n",
                         rt.snap.config.session_id.c_str());
        }
    };
    if (!adopt) images_given(rt, full_prompt, turn);
    rt.snap.go_on_owed = false;  // a turn opens: what was owed is settled (v1 writeNext)
    rt.snap.sign_in_go_on_owed = false;
    if (is_wake) rt.snap.wake_pending = false;
    // A held wake is settled by whatever turn opens: the driver gives that turn what it held (v1 supervisor.cpp:2441-2443).
    if (!rt.snap.held_wake.empty()) {
        rt.snap.held_wake.clear();
        rt.snap.wake_pending = false;
    }

    // The session record this open will store, built before the write: a record over the store's limit could
    // never be stored, so the open is refused before a byte reaches the driver (never sent, then rolled back).
    const bool prompt_waits = !adopt && rt.adapter->prompt_waits();
    const bool model_waits = !adopt && muse_model_changed(rt);
    // The ACP setting's answer is still owed: like the two waits above, the prompt below is held in
    // unsent_prompt, not written (session_settings.cpp), so its give is unwritten until push_pending_steers
    // writes it (record_peer_write), and a must-write-now bus give cannot open here at all.
    const bool acp_waits = !adopt && acp_settings_wait(rt);
    // Only now, after settings, replacement and the adapter's turn transition, do we know
    // whether the line will go to the driver immediately. No durable take or write yet.
    if (give && give->must_write_now && (prompt_waits || model_waits || acp_waits)) {
        restore_in_memory();
        return Status::refused(std::string(kSplitBeforeQueue));
    }
    const bool person_prompt = !is_peer && !is_wake && attempt == 0 &&
                               !prompt.empty() && !(queued && queued->bus_shown);
    // The open commit is also the immediate write intent. A cold open cannot
    // distinguish a cut before the write from one after the driver took it.
    rt.snap.deferred_write_turn = person_prompt && !adopt && !prompt_waits && !model_waits && !acp_waits ? turn : 0;
    rt.snap.deferred_write_is_self_timer = false;
    // Imported mail and standalone delivery notices have no bus attempt to replay.
    // Their display has already been recorded above. Keep only the pending write.
    const bool queue_owned_peer = is_peer && !is_wake && !timer_only && attempt == 0 && !prompt.empty();
    if ((prompt_waits || model_waits || acp_waits) && (timer_only || queue_owned_peer)) {
        rt.snap.deferred_bus_prompt = SessionSnapshot::QueuedPrompt{scrub_text(prompt), is_peer, is_wake, true};
        rt.snap.deferred_bus_prompt->timer_only = timer_only;
        rt.snap.deferred_bus_prompt->unfinished = queued && queued->unfinished;
        rt.snap.deferred_bus_prompt->restored_opener = queue_owned_peer && !timer_only;
        if (!queued_prompt_fits(rt, rt.snap.deferred_bus_prompt->text, is_peer)) {
            restore_in_memory();
            return Status::refused(std::string(kPromptLineTooLarge));
        }
    } else if ((prompt_waits || model_waits || acp_waits) && person_prompt) {
        rt.snap.deferred_person_prompt = SessionSnapshot::QueuedPrompt{scrub_text(prompt), false, false, true};
        rt.snap.deferred_person_prompt->command = queued && queued->command;
        rt.snap.deferred_person_prompt->source = source;
        rt.snap.deferred_person_prompt->unfinished = queued && queued->unfinished;
        rt.snap.deferred_person_prompt->restored_opener = true;
        rt.snap.deferred_person_prompt->resumes_stopped_session = queued && queued->resumes_stopped_session;
        if (!queued_prompt_fits(rt, rt.snap.deferred_person_prompt->text, false)) {
            restore_in_memory();
            return Status::refused(std::string(kPromptLineTooLarge));
        }
    }
    rt.snap.turn_request.reset();
    if (!adopt && !prompt.empty() && !rt.snap.deferred_person_prompt && !rt.snap.deferred_bus_prompt) {
        rt.snap.turn_request = SessionSnapshot::QueuedPrompt{scrub_text(prompt), is_peer, is_wake, true};
        rt.snap.turn_request->command = command;
        rt.snap.turn_request->timer_only = timer_only;
        rt.snap.turn_request->unfinished = queued != nullptr && queued->unfinished;
    }
    rt.snap.turn_gives.clear();
    rt.snap.unwritten_turn_gives.clear();
    rt.snap.opening_give = 0;
    if (attempt != 0 && !faults_.forget_turn_gives) {
        rt.snap.opening_give = attempt;
        auto& gives = prompt_waits || model_waits || acp_waits ? rt.snap.unwritten_turn_gives : rt.snap.turn_gives;
        gives.push_back(attempt);
    }
    if (encode_session_head(rt.snap).size() > store::kMaxValueBytes) {
        // Its entry has the words as well: a limit takes them from there.
        rt.snap.turn_request.reset();
        if (encode_session_head(rt.snap).size() > store::kMaxValueBytes) {
            restore_in_memory();
            return Status::refused(std::string(kSessionRecordTooLarge));
        }
    }

    // Store the open turn BEFORE its line is written to the driver (row 3.8, DRV-1): a prompt reaches the harness
    // only once the store has recorded it, so a failed commit leaves nothing sent, the driver running and the caller
    // told (the bus sends it again later, once). If the write then fails the session is stored again as it was before,
    // so a turn that never reached the driver is not left open in the store (zero phantom open turn on
    // restart, unless that second commit fails too: then recovery's open-turn path owes the RETURNED for it).
    const auto ownership = rt.snap.deferred_bus_prompt ? BusGivenAs::Queued : BusGivenAs::Sending;
    Status ps = persist_session_given(rt.snap, ownership);
    if (!ps.is_ok()) {
        restore_in_memory();
        return ps;
    }

    rt.return_unwritten.reset();
    if (summed && (none_away || !with.away.empty())) rt.return_unwritten = with.away;

    if (rt.snap.config.harness == Harness::Antigravity &&
        rt.snap.config.include_project_tools &&
        !rt.antigravity_mcp_written) {
        write_antigravity_seat_mcp_config(rt);
    }

    rt.prompt_write_buffered_end = 0;
    // The turn is open: a failure of it is owed anew.
    const Recovery prev_recovery = rt.recovery;
    rt.recovery.settle();
    Status ws = Status::ok();
    std::string uncertain_write;
    try {
        // Claude in a turn of its own would fold the prompt into it: the prompt goes at that turn's result
        // (push_pending_steers), and the steers of this turn after it.
        if (prompt_waits) {
            rt.unsent_prompt = line;
        } else if (model_waits) {
            ws = send_muse_model(rt, line);  // muse_host.cpp: the prompt goes at its answer
        } else if (acp_waits) {
            // The setting's answer is still owed: the prompt waits in unsent_prompt, and the answer or the 45 s
            // limit releases or ends the turn (session_settings.cpp). A peer's words are kept by the deferred
            // prompt above, not here too, or mail would replay twice.
            rt.unsent_prompt = line;
        } else if (!adopt) {
            const auto written = rt.proc->write_line_with_evidence(line);
            ws = written.status;
            if (person_prompt && ws.is_ok()) rt.prompt_write_buffered_end = written.buffered_end;
            if (ws.is_ok()) return_written(rt);
            if (!ws.is_ok() && !written.definitely_unwritten) {
                uncertain_write = "The driver reported a write failure: " + ws.message();
            }
        }
        // A harness's own turn running too does not lift the setting's 45 s limit.
        if (acp_waits) rt.settings.since_ms = now_ms;
        if (ws.is_ok() && !rt.unsent_prompt.empty()) {
            if (!rt.snap.deferred_bus_prompt && (is_peer || attempt != 0)) {
                rt.unsent_peer_text = scrub_text(prompt);
                rt.unsent_peer_give = attempt;
                rt.unsent_peer_replay_order = replay_order;
            }
        }
    } catch (const std::exception& error) {
        uncertain_write = std::string("The driver threw while submitting this turn: ") + error.what();
    } catch (...) {
        uncertain_write = "The driver threw while submitting this turn.";
    }
    if (!uncertain_write.empty() && model_waits) {
        // Only the settings request could have reached Muse. The timer or person opener
        // is already in the snapshot. Give crash recovery the peer opener too.
        if (!rt.snap.deferred_bus_prompt && (is_peer || attempt != 0)) {
            rt.unsent_peer_text = scrub_text(prompt);
            rt.unsent_peer_give = attempt;
            rt.unsent_peer_replay_order = replay_order;
        }
        if (turn_out) *turn_out = 0;
        Status saved = recover_muse_model_write(rt);
        // The open already owns the bus attempt. Let the bus reconcile that receipt
        // instead of submitting a second copy if the recovery checkpoint fails.
        if (!saved.is_ok() && delivery_uncertain) *delivery_uncertain = true;
        keep_prompt_name();
        return saved;
    }
    if (!uncertain_write.empty()) {
        // The frame may have reached the process. Consume the turn and stop that process so
        // it cannot answer this prompt after a new one has opened.
        rt.snap.driver_down = true;
        rt.snap.driver_alive = false;
        end_driver_now(rt, now_ms > 0 ? now_ms : last_now_ms_);
        rt.proc.reset();
        rt.snap.durable_live = false;
        start_what_waits(rt);
        proto::Error error;
        error.code = proto::ErrorCode::Harness;
        error.turn = turn;
        error.cause = "Delivery could not be confirmed. Check the transcript before retrying. " + uncertain_write;
        if (turn_out) *turn_out = turn;
        if (delivery_uncertain) *delivery_uncertain = true;
        // Its Error closes the turn and commits; a failed commit is returned as it is (fail-stop), never retried.
        keep_prompt_name();
        return apply_driver_message(rt, error, now_ms);
    }
    if (!ws.is_ok()) {
        // Never sent: the store goes back to the record it held, and memory with it.
        restore_in_memory();
        rt.recovery = prev_recovery;
        if (queued != nullptr && queue_restored != nullptr) {
            // The queue already owns this prompt. Restore it before closing the
            // turn durably so a crash cannot lose it between commits.
            rt.snap.queue.push_front(*queued);
            *queue_restored = true;
        }
        if (Status rs = take_back_given(rt.snap, unspent); !rs.is_ok()) {
            return Status::failed(ws.message() + "; the open turn it stored could not be taken back: " + rs.message());
        }
        rt.prompt_unwritten = true;
        return ws;
    }

    rt.work_owed = false;
    rt.jobs.finished.clear();  // the harness is alive to tell the AI of those itself
    rt.snap.tool.clear();
    if (rider.taken) rider.taken();
    if (turn_out) *turn_out = turn;
    rt.reach.cut = false;   // it finds out for itself; `tries` stays until a turn is answered (sign_in.cpp)
    rt.go_on_owed = false;  // any turn that opens settles the "go on" a refused login owed (sign_in.cpp)
    // This prompt crossed a turn Claude had begun itself: that turn ends first, inside this one.
    keep_prompt_name();
    return adopt ? Status::ok() : replay_own_lines(rt, rt.adapter->take_crossed_lines(), now_ms);
}

Status DriverSessionManager::drain_queue_internal(Runtime& rt, std::uint64_t now_ms,
                                                  std::uint64_t* turn_out) {
    if (now_ms > 0) last_now_ms_ = now_ms;
    const std::uint64_t effective_now = (now_ms > 0) ? now_ms : last_now_ms_;
    if (Status es = end_stopped_driver(rt, effective_now); !es.is_ok()) return es;
    // The queue's oldest prompt leaves it before the open, so the open persists the queue without it. An open that
    // fails (a write, a driver down) puts it back at the front, as it was, so a queued prompt is never lost; it is
    // tried again at the next event. A prompt whose line is over the cap can never be sent: it leaves the queue
    // with a notice the person sees, and the next one is tried, so it never holds up the prompts behind it.
    while (true) {
        settle_take(rt);
        // Its pictures are being read: it goes when they are, and what waits stays behind it (prompt_images.cpp).
        if (rt.images_job != 0 && !rt.snap.queue.empty() && rt.snap.queue.front().text == rt.images_prompt) return Status::ok();
        // What waits goes first; then a held wake, when nothing holds it any more (v1 Supervisor::tick).
        // With nothing waiting the account they chose is taken here too: a message another AI sends in this same tick asks
        // the holds of the account it goes to.
        if (rt.snap.queue.empty()) {
            if (Status as = apply_next_account(rt, effective_now); !as.is_ok()) return as;
            if (rt.snap.queue.empty()) return send_held_wake(rt, effective_now);
        }
        const auto at_limit = [&rt] { return rt.snap.limit.waits != SessionSnapshot::Limit::Waits::No; };
        if (rt.closing_since_ms || rt.snap.open_turn != 0 || rt.snap.driver_down || rt.snap.sign_in_held ||
            rt.snap.starts_held || !stop_rule::opensByItself(rt.snap.stopped_by_person) ||
            (at_limit() && !rt.snap.next_account)) {
            return Status::ok();
        }
        // The account they chose first: what the queue holds may be meant for one harness alone (session_account.cpp).
        if (rt.snap.next_account) {
            if (Status as = apply_next_account(rt, effective_now); !as.is_ok()) return as;
            if (rt.snap.queue.empty() || rt.snap.driver_down || at_limit()) return Status::ok();
        }
        if (!rt.muse_refused_model.empty() && rt.muse_refused_model == rt.snap.config.model) return Status::ok();
        if (held_for_sign_in(rt) && !person_first_while_signed_out(rt)) return Status::ok();
        // Only automated/peer sends are gated by can_auto_send; a person's prompt is never blocked by it, out of
        // credits or not (v1 supervisor.cpp:867). Out with no reset time holds nothing: what goes is the check.
        // Nor does it wait behind what the hold keeps: in v1 a held message or wake is never in the line the
        // person's prompt joins (supervisor.cpp:867, 1489-1497), so the first of the person's prompts goes now.
        // What a limit cut is let go on as the check, whoever's it was (limit_moves.cpp).
        bool persons = rt.snap.queue.front().unfinished || (!rt.snap.queue.front().is_peer && !rt.snap.queue.front().is_wake);
        // await_person is not a stop: the person may open, mail from another AI may not.
        if (rt.snap.await_person && !persons) return Status::ok();
        if (!persons && !rt.snap.credits.can_auto_send(effective_now, rt.snap.config.harness,
                                                       rt.snap.config.account_has_fallback)) {
            const auto first = std::find_if(rt.snap.queue.begin(), rt.snap.queue.end(),
                                            [](const SessionSnapshot::QueuedPrompt& q) { return !q.is_peer && !q.is_wake; });
            if (first == rt.snap.queue.end()) return Status::ok();
            SessionSnapshot::QueuedPrompt mine = std::move(*first);
            rt.snap.queue.erase(first);
            rt.snap.queue.push_front(std::move(mine));
            persons = true;
        }
        // Its provider cannot be reached: what waits goes when it can (sign_in.cpp login_reached). A start asks the gate.
        if (turn_waits_for_network(rt)) return Status::ok();
        // First: a driver that was given the clear and then refused for its login has not carried it out.
        end_refused_driver(rt);
        // The goal the person's stop ended is cleared in the harness right before their next prompt, as its own command,
        // once to a driver before each prompt: until the harness has carried it out it is owed before the one after too.
        // Another AI's message does not wait for it; a wake to go on does, or the AI would go on with that goal.
        if (rt.snap.goal_clear_owed && !rt.goal_clear_tried && (persons || rt.snap.queue.front().goes_on) &&
            !(rt.snap.queue.front().command && rt.snap.queue.front().text == kGoalClear)) {
            SessionSnapshot::QueuedPrompt clear{std::string(kGoalClear), false, false, true};
            clear.command = true;
            clear.resumes_stopped_session = true;   // and nothing replayed at a start goes before it
            rt.snap.queue.push_front(std::move(clear));
        }
        // The driver starts before the prompt leaves the queue: a start stores the session, and what it stores must
        // still have the prompt, so that neither a refused start nor a server that dies here can lose it. The prompt also
        // stays at the front while a start waits for what it needs (start_gate.cpp).
        replace_host_without_tools(rt);
        // One put back to the harness's default needs a fresh driver, and a turn of the harness's own is in its way: that
        // turn is shown first, as the wake's it is, and what waits goes on the fresh driver after it.
        if (own_turn_before_new_driver(rt)) {
            if (rt.adapter->held_own_turn_lines().empty()) return Status::ok();
            return adopt_own_turn(rt, rt.snap.held_wake.empty() ? std::string(kInterruptedPrompt) : rt.snap.held_wake, effective_now);
        }
        if (Status as = apply_settings(rt); !as.is_ok()) return as;
        if (boots_before_prompt(rt.snap.config.harness) || !rt.snap.driver_alive || rt.proc == nullptr ||
            launch_key(rt.snap.config) != rt.started_key || start_refused(rt.snap.config) || owes_unread_definition(rt)) {
            Status ss = start_for_turn(rt);
            if (!ss.is_ok()) {
                // Refused, it is said here, whichever event tried the queue, and waits. Failed, it is tried again by itself
                // (start_gate.cpp).
                if (rt.start_refused) (void)say_refused_wait(rt, ss);
                return ss;
            }
            if (rt.start_owed || rt.codex_boot != Runtime::CodexBoot::Ready || waits_to_start(rt)) return Status::ok();
        }
        before_queued_open(rt);
        // Pop in memory BEFORE open_turn_internal's single persist_session() so open_turn and the
        // popped queue commit atomically (zero duplicate-send crash window); restore on failure.
        SessionSnapshot::QueuedPrompt next_p = std::move(rt.snap.queue.front());
        rt.snap.queue.pop_front();
        const auto next_turn = rt.snap.next_turn;
        bool queue_restored = false;
        Status os = open_turn_internal(rt, next_p.text, next_p.is_wake, effective_now, turn_out, next_p.is_peer,
                                       &next_p, /*adopt=*/false, &queue_restored);
        // One that waits for its pictures is the queue's first again: it has not opened.
        const bool opened = os.is_ok() && (rt.snap.open_turn != 0 || next_p.command);
        after_queued_open(rt, opened);
        if (os.is_ok() && next_p.command && rt.snap.open_turn == 0) continue;     // Codex takes it outside any turn
        if (opened && persons) settle_held_wakes(rt, effective_now);
        // An uncertain write consumes the turn even if its error cannot be stored. A
        // proven zero-byte write has already restored the prompt as part of its rollback.
        if (os.is_ok() || rt.snap.next_turn != next_turn || queue_restored) return os;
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
            if (Status ps = persist_session(rt.snap); !ps.is_ok()) return ps;
            continue;
        }
        rt.snap.queue.push_front(std::move(next_p));
        if (store_.failed()) return os;  // fail-stop: nothing more after a failed commit
        if (!rt.proc && !faults_.strand_failed_start) start_what_waits(rt);  // tried again by the polls
        // An open can commit before it fails (start_driver stores the session with the queue as it stands, without
        // this prompt), so the queue is stored again with it.
        if (Status ps = persist_session(rt.snap); !ps.is_ok()) return ps;
        return os;
    }
}

void DriverSessionManager::say_start_refused(Runtime& rt, const Status& why) {
    const std::string reason = scrub_text(why.message());
    std::string words = start_refused_words_ ? start_refused_words_(reason) : std::string();
    rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{SessionSnapshot::TranscriptItem::Kind::Notice, 0,
                                                                 words.empty() ? reason : std::move(words)});
    // A hold (a sign-in, credits) has recorded its own error already. A start that was tried and refused is one, unless
    // the start recorded itself (Codex's bootstrap).
    if (!rt.start_refused || rt.snap.last_error_message == reason) return;
    rt.snap.last_turn_errored = true;
    rt.snap.last_error_code = "driver_start";
    rt.snap.last_error_message = reason;
}

Status DriverSessionManager::keep_refused_prompt(Runtime& rt, std::string_view prompt, bool first, const Status& why) {
    std::string scrubbed = scrub_text(prompt);
    if (!queued_prompt_fits(rt, scrubbed, false)) return Status::refused(std::string(kPromptLineTooLarge));
    const bool stopped = rt.snap.stopped_by_person;
    const bool await = rt.snap.await_person;
    const bool errored = rt.snap.last_turn_errored;
    const std::string code = rt.snap.last_error_code;
    const std::string message = rt.snap.last_error_message;
    SessionSnapshot::QueuedPrompt kept{std::move(scrubbed), false, false, rt.sending.shown};
    kept.command = rt.sending.command;
    kept.resumes_stopped_session = stopped || await || (ai_stopped_ && ai_stopped_(rt.snap.config.ai_name));
    if (first) rt.snap.queue.push_front(std::move(kept));
    else rt.snap.queue.push_back(std::move(kept));
    rt.snap.stopped_by_person = false;
    rt.snap.await_person = false;
    // A start that failed is tried again by itself, and said once it is held (count_failed_start); only a refusal is said.
    const std::size_t entries = rt.snap.transcript.size();
    // A driver that died before it read a word of it is no refusal either: its end is what is said.
    if (rt.start_failed) {
        retry_failed_start(rt);
    } else if (!rt.prompt_unwritten) {
        say_start_refused(rt, why);
    } else if (auto& mine = first ? rt.snap.queue.front() : rt.snap.queue.back(); !mine.shown) {
        // In the conversation at once, as v1 has it: a stop takes it out of the queue, and the words are still there.
        // Codex takes a goal command outside any turn.
        const bool no_turn = mine.command && rt.snap.config.harness == Harness::Codex;
        rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{SessionSnapshot::TranscriptItem::Kind::UserPrompt,
                                                                     no_turn ? 0 : rt.snap.next_turn, mine.text});
        mine.shown = true;
        if (!mine.command && mine.text != rt.snap.goal && !note_first_person_name(store_, rt.snap, mine.text).is_ok()) {
            std::fprintf(stderr, "nexus drivers[%s]: could not keep the prompt session name\n",
                         rt.snap.config.session_id.c_str());
        }
    }
    Status ps = persist_session_given(rt.snap, BusGivenAs::Queued);
    if (!ps.is_ok()) {
        if (first) rt.snap.queue.pop_front();
        else rt.snap.queue.pop_back();
        rt.snap.transcript.resize(entries);
        rt.snap.stopped_by_person = stopped;
        rt.snap.await_person = await;
        rt.snap.last_turn_errored = errored;
        rt.snap.last_error_code = code;
        rt.snap.last_error_message = message;
    }
    return ps;
}

Status DriverSessionManager::submit_prompt(const std::string& session_id, std::string prompt,
                                           std::uint64_t* turn_out, bool is_peer, std::uint64_t now_ms,
                                           std::optional<std::vector<std::string>> bus_shown,
                                           bool* delivery_uncertain) {
    if (delivery_uncertain) *delivery_uncertain = false;
    const bool owed = !is_peer && owes_go_on(session_id);
    Status st = submit_prompt_internal(session_id, std::move(prompt), turn_out, is_peer, now_ms,
                                       std::move(bus_shown), delivery_uncertain);
    if (owed && !st.is_ok()) sessions_.find(session_id)->second.go_on_owed = true;  // not taken: it replaces nothing
    // The person's prompt is the end of a restart that was still starting (AppRestart.tla DoPrompt).
    if (st.is_ok() && !is_peer) clear_pending_restart(sessions_.find(session_id)->second.snap.config.ai_name);
    return st;
}

Status DriverSessionManager::submit_prompt_internal(const std::string& session_id, std::string prompt,
                                                    std::uint64_t* turn_out, bool is_peer, std::uint64_t now_ms,
                                                    std::optional<std::vector<std::string>> bus_shown,
                                                    bool* delivery_uncertain) {
    if (!is_peer && prompt.empty()) return Status::refused("prompt is empty");
    if (now_ms > 0) last_now_ms_ = now_ms;
    const std::uint64_t effective_now = (now_ms > 0) ? now_ms : last_now_ms_;
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    // Nothing is kept for one that is closed: it would go when the session is next loaded (v1 Hub::apply, "is closed").
    if (rt.snap.closed) return Status::refused("session " + session_id + " is closed");
    if (Status es = end_stopped_driver(rt, effective_now); !es.is_ok()) return es;
    if (bus_shown) {
        for (auto& shown : *bus_shown) shown = scrub_text(shown);
    }

    // Left at a limit, this is one of the things that may have changed: the request goes on, once, and this behind it. Another
    // AI's message is refused as before while a reset is known to be ahead, and changes nothing for a stopped AI.
    struct AtLimit {
        Runtime& rt;
        SessionSnapshot::Limit was;
        std::size_t queued;
        ~AtLimit() {
            // Refused, and nothing of it kept: as it was.
            if (was.waits == SessionSnapshot::Limit::Waits::Left && rt.snap.open_turn == 0 && rt.snap.queue.size() == queued) rt.snap.limit = was;
        }
    } at_limit{rt, rt.snap.limit, rt.snap.queue.size()};
    const bool left = rt.snap.limit.waits == SessionSnapshot::Limit::Waits::Left;
    if (left && [&] { const auto g = unspent_give(session_id).bus; return g && (!g->contains_mail || g->attempt == 0); }()) return Status::refused("held at a usage limit: a timer waits");
    if (!is_peer || (!rt.snap.stopped_by_person && !rt.snap.await_person && !(ai_stopped_ && ai_stopped_(rt.snap.config.ai_name)) &&
                     !held_for_sign_in(rt) &&
                     rt.snap.credits.can_auto_send(effective_now, rt.snap.config.harness, rt.snap.config.account_has_fallback))) {
        (void)release_limit(rt.snap);
    }
    // Held for a login: another AI's prompt is not taken, so its sender keeps it, as v1 keeps it on the bus until the
    // account signs in (holdReason, hub.cpp:2091-2095). sign_in.cpp.
    if (is_peer && held_for_sign_in(rt)) return Status::refused(std::string(kHeldForSignIn));
    // The person's: it lifts the session's own hold, and a fresh driver starts for it (sign_in.cpp).
    if (!is_peer) {
        rt.muse_refused_model.clear();
        lift_hold_for_person(rt);
    }
    if (is_peer && turn_waits_for_network(rt)) return Status::refused(std::string(kNetworkCut));
    // The person's prompt tries at once, on the login as it is, and goes ahead of what waited for a better one; it takes
    // the place of the "go on" that a refused login owed.
    const bool owed = !is_peer && std::exchange(rt.go_on_owed, false);
    if (!is_peer && rt.reach.cut) end_login_cut(rt);
    const auto give = unspent_give(session_id).bus;
    const bool timer_only = give && !give->contains_mail;
    const auto attempt = give && give->contains_mail ? give->attempt : 0;

    if (give && give->must_write_now && (give->replay_order != 0 || rt.snap.stopped_by_person ||
                                        rt.snap.await_person || rt.closing_since_ms ||
                                        rt.snap.open_turn != 0 || !rt.snap.queue.empty() || own_turn_before_new_driver(rt))) {
        return Status::refused(std::string(kSplitBeforeQueue));
    }
    if (is_peer && give && give->replay_order != 0 && !rt.snap.stopped_by_person && !rt.snap.await_person) {
        std::string scrubbed = scrub_text(prompt);
        if (!queued_prompt_fits(rt, scrubbed, true)) return Status::refused(std::string(kPromptLineTooLarge));
        SessionSnapshot::QueuedPrompt replay{std::move(scrubbed), true, false, false, std::move(bus_shown)};
        replay.give = attempt;
        replay.replay_order = give->replay_order;
        replay.bus_ids = give->ids;
        const auto at = replay_queue_position(rt.snap.queue, replay.replay_order, /*restoring=*/false);
        const auto inserted = rt.snap.queue.insert(at, std::move(replay));
        if (turn_out) *turn_out = 0;
        Status ps = unwritten_work_fits(rt) ? persist_session_given(rt.snap, BusGivenAs::Queued)
                                           : Status::refused(std::string(kSessionRecordTooLarge));
        if (!ps.is_ok()) {
            rt.snap.queue.erase(inserted);
            return ps;
        }
        // Acceptance gives this queue the only copy. Existing driver readiness and account gates govern draining it.
        if (give->stage_replay || rt.snap.driver_down) rt.work_owed = true;
        else (void)drain_queue_internal(rt, effective_now);
        return Status::ok();
    }

    // A new prompt tries a held start again from a count of 0 (v1 supervisor.cpp:927-932).
    if (rt.snap.starts_held) {
        rt.snap.starts_held = false;
        rt.snap.failed_starts = 0;
    }

    // Stopped by the person (stop_rule.h): another AI's prompt waits in the queue, held, until the person prompts;
    // the person's prompt ends the stop and goes first, ahead of everything that waited (v1 #1272, #1295).
    bool person_first = owed && !persons_wait(rt);
    const bool lifts_ai_stop = !is_peer && ai_stopped_ && ai_stopped_(rt.snap.config.ai_name);
    if (rt.snap.stopped_by_person || rt.snap.await_person || lifts_ai_stop) {
        if (is_peer) {
            std::string scrubbed = scrub_text(prompt);
            if (!queued_prompt_fits(rt, scrubbed, is_peer)) return Status::refused(std::string(kPromptLineTooLarge));
            rt.snap.queue.push_back(SessionSnapshot::QueuedPrompt{std::move(scrubbed), is_peer, false, false, bus_shown});
            rt.snap.queue.back().give = attempt;
            rt.snap.queue.back().timer_only = timer_only;
            if (give) rt.snap.queue.back().bus_ids = give->ids;
            if (turn_out) *turn_out = 0;
            Status ps = unwritten_work_fits(rt) ? persist_session_given(rt.snap, BusGivenAs::Queued)
                                               : Status::refused(std::string(kSessionRecordTooLarge));
            if (!ps.is_ok()) rt.snap.queue.pop_back();
            return ps;
        }
        person_first = true;
        if (rt.closing_since_ms || (rt.snap.open_turn != 0 && !faults_.allow_overlapping_turns)) {
            // The stopped turn has not closed yet: the person's prompt is the next to open.
            std::string scrubbed = scrub_text(prompt);
            if (!queued_prompt_fits(rt, scrubbed, is_peer)) {
                return Status::refused(std::string(kPromptLineTooLarge));
            }
            const bool was_stopped = rt.snap.stopped_by_person;
            const bool was_await = rt.snap.await_person;
            rt.snap.stopped_by_person = false;
            rt.snap.await_person = false;
            SessionSnapshot::QueuedPrompt mine{std::move(scrubbed), false, false, rt.sending.shown};
            mine.command = rt.sending.command;
            mine.resumes_stopped_session = true;
            rt.snap.queue.push_front(std::move(mine));
            if (turn_out) *turn_out = 0;
            Status ps = unwritten_work_fits(rt) ? persist_session_given(rt.snap, BusGivenAs::Queued)
                                               : Status::refused(std::string(kSessionRecordTooLarge));
            if (!ps.is_ok()) {
                rt.snap.queue.pop_front();
                rt.snap.stopped_by_person = was_stopped;
                rt.snap.await_person = was_await;
            }
            return ps;
        }
    }

    // With a turn open, the prompt goes behind the queue; one that could never be sent is refused now, before it
    // is queued. A failed persist takes it back out, so a prompt the caller is told failed is never sent later. So does one
    // that comes while the server chooses what the session goes on on.
    if (rt.closing_since_ms || (rt.snap.open_turn != 0 && !faults_.allow_overlapping_turns) || rt.snap.limit.waits != SessionSnapshot::Limit::Waits::No) {
        std::string scrubbed = scrub_text(prompt);
        if (!queued_prompt_fits(rt, scrubbed, is_peer)) return Status::refused(std::string(kPromptLineTooLarge));
        SessionSnapshot::QueuedPrompt later{std::move(scrubbed), is_peer, false, rt.sending.shown, bus_shown};
        later.command = rt.sending.command;
        later.give = attempt;
        later.timer_only = timer_only;
        if (give) later.bus_ids = give->ids;
        rt.snap.queue.push_back(std::move(later));
        if (turn_out) *turn_out = 0;
        Status ps = unwritten_work_fits(rt) ? persist_session_given(rt.snap, BusGivenAs::Queued)
                                           : Status::refused(std::string(kSessionRecordTooLarge));
        if (!ps.is_ok()) rt.snap.queue.pop_back();
        return ps;
    }
    // A person's own prompt starts a down driver. Credits never refuse it, held or not, with or without fallback
    // credits, nor does a 0% window: it is the check, and the harness's own answer is what the person sees (v1
    // supervisor.cpp:867 and 927-932; only an admin start is refused while out, can_admin_start). A sign-in hold
    // still refuses it here.
    // Refused, it is kept in the queue all the same (keep_refused_prompt).
    bool cleared_down = false;
    rt.start_refused = false;
    rt.start_failed = false;
    rt.prompt_unwritten = false;
    if (!is_peer && rt.snap.driver_down) {
        if (rt.snap.sign_in_held) {
            if (turn_out) *turn_out = 0;
            return keep_refused_prompt(rt, prompt, person_first,
                                       Status::refused("Account needs a sign-in, which only the person can perform."));
        }
        rt.snap.driver_down = false;
        cleared_down = true;
    }
    // Another AI's message starts a driver that is merely not running (v1 Supervisor::startDriver,
    // supervisor.cpp:2173): one down after a crash, or out of credits with no reset time ahead, is started for it.
    // A hold (peer_start.h: signed out, out of credits until a time ahead) keeps it down; the bus holds the message.
    if (is_peer && rt.snap.driver_down) {
        if (peer_start(rt.snap, held_for_sign_in(rt), effective_now).hold != PeerHold::None) {
            return Status::refused("held: the driver is down and its account cannot take another AI's message now");
        }
        rt.snap.driver_down = false;
        cleared_down = true;
    }
    // A goal their stop ended is cleared in the harness right before this prompt: the queue's drain sees to that.
    const bool clears_first = !is_peer && rt.snap.goal_clear_owed;
    if (clears_first || own_turn_before_new_driver(rt) || (!rt.snap.queue.empty() && (!person_first || starts_before_prompt(session_id)))) {
        // A Codex bootstrap may need to queue this prompt until the thread is ready. Put the
        // person who resumed a stopped session ahead of held work even across that wait.
        std::string scrubbed = scrub_text(prompt);
        if (!queued_prompt_fits(rt, scrubbed, is_peer)) {
            if (cleared_down) rt.snap.driver_down = true;
            return Status::refused(std::string(kPromptLineTooLarge));
        }
        SessionSnapshot::QueuedPrompt queued{std::move(scrubbed), is_peer, false, rt.sending.shown, bus_shown};
        queued.command = rt.sending.command;
        queued.give = attempt;
        queued.timer_only = timer_only;
        if (give) queued.bus_ids = give->ids;
        const bool was_stopped = rt.snap.stopped_by_person;
        const bool was_await = rt.snap.await_person;
        if (person_first) {
            rt.snap.stopped_by_person = false;
            rt.snap.await_person = false;
            queued.resumes_stopped_session = true;
            rt.snap.queue.push_front(std::move(queued));
        } else {
            rt.snap.queue.push_back(std::move(queued));
        }
        if (turn_out) *turn_out = 0;
        Status ps = persist_session_given(rt.snap, BusGivenAs::Queued);
        if (!ps.is_ok()) {
            if (person_first) {
                rt.snap.queue.pop_front();
                rt.snap.stopped_by_person = was_stopped;
                rt.snap.await_person = was_await;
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
    const bool was_stopped = rt.snap.stopped_by_person;
    const bool was_await = rt.snap.await_person;
    if (person_first) {
        rt.snap.stopped_by_person = false;
        rt.snap.await_person = false;
    }
    const std::string kept = is_peer ? std::string() : prompt;
    SessionSnapshot::QueuedPrompt shown{{}, is_peer, false, rt.sending.shown, std::move(bus_shown)};
    shown.command = rt.sending.command;
    if (give) shown.bus_ids = give->ids;
    shown.resumes_stopped_session = person_first;
    Status os = open_turn_internal(rt, std::move(prompt), false, effective_now, turn_out, is_peer, &shown,
                                   /*adopt=*/false, /*queue_restored=*/nullptr, delivery_uncertain);
    if (os.is_ok() && !is_peer) settle_held_wakes(rt, effective_now);
    if (!os.is_ok() && !is_peer && (rt.start_refused || rt.start_failed || rt.prompt_unwritten) && rt.snap.open_turn == 0 &&
        rt.snap.next_turn == previous_turn) {
        // No driver would start, for whatever reason, or the one there was had died and read none of it: what the person
        // wrote is taken all the same. It waits at the front
        // of the queue, is shown there, and goes with the next driver that starts. An AI's prompt stays its sender's.
        if (cleared_down && rt.start_refused) rt.snap.driver_down = true;
        rt.snap.stopped_by_person = was_stopped;
        rt.snap.await_person = was_await;
        Status ks = keep_refused_prompt(rt, kept, true, os);
        // Refused after all (too large): the start may have stored the session with the stop lifted.
        if (!ks.is_ok() && !store_.failed()) (void)persist_session(rt.snap);
        if (turn_out) *turn_out = 0;
        return ks;
    }
    if (person_first && !os.is_ok() && rt.snap.next_turn == previous_turn) {
        rt.snap.stopped_by_person = was_stopped;
        rt.snap.await_person = was_await;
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
    rt.snap.untaken_steers = rt.adapter->untaken_steers();
    rt.snap.delivered_steers = rt.adapter->delivered_steers();
    rt.snap.refused_steers.assign(rt.adapter->refused_steers().begin(), rt.adapter->refused_steers().end());
    rt.snap.concurrent_steer_sent = rt.adapter->concurrent_steer_sent();
}

Status DriverSessionManager::record_peer_write(Runtime& rt, std::uint64_t give) {
    auto& waiting = rt.snap.unwritten_turn_gives;
    const auto it = std::find(waiting.begin(), waiting.end(), give);
    if (it == waiting.end()) return Status::ok();
    // Store the change before crossing into the driver. After a crash it might have read the frame.
    waiting.erase(it);
    rt.snap.turn_gives.push_back(give);
    Status ps = records_.commit(rt.snap);
    if (!ps.is_ok()) {
        rt.snap.turn_gives.pop_back();
        waiting.push_back(give);
    }
    return ps;
}

Status DriverSessionManager::recover_muse_model_write(Runtime& rt) {
    take_back_ended_notice(rt);
    Status saved = handle_driver_crash(rt.snap.config.session_id, "Muse stopped before the prompt was sent");
    if (!saved.is_ok()) {
        // The old process is gone. Checkpoint its queued opener before draining.
        rt.output_checkpoint_before = rt.snap.transcript.stored_as();
        start_what_waits(rt);
    }
    return saved;
}

Status DriverSessionManager::push_pending_steers(Runtime& rt, std::uint64_t now_ms, std::uint64_t* uncertain_steer) {
    if (rt.snap.open_turn == 0 || !rt.proc) return Status::ok();
    if (rt.closing_since_ms || (rt.adapter && rt.adapter->end_waits())) {
        if (rt.adapter) sync_steer_tracking(rt);
        return Status::ok();  // it is over in the harness: what comes now is the next turn's
    }
    if (opener_waits(rt)) return Status::ok();  // the turn has not begun: Muse's model (muse_host.cpp) or the
                                                // Grok/Antigravity setting (session_settings.cpp) is unanswered
    // A Grok/Antigravity setting held while the harness ran its own turn goes when that turn has ended, ahead of
    // the prompt that waits for its answer (session_settings.cpp), whatever an earlier turn was told. It is the
    // choice the turn opened on: one made since waits for the next turn.
    if (!rt.unsent_prompt.empty() && std::exchange(rt.settings.held_back, false)) {
        if (Status as = apply_settings(rt); !as.is_ok()) return as;
        if (opener_waits(rt)) {
            // A setting first sent after the harness's own turn starts its 45 s wait now: with no start
            // time the deadline never fires (session_settings.cpp).
            if (acp_settings_wait(rt)) rt.settings.since_ms = now_ms != 0 ? now_ms : last_now_ms_;
            return Status::ok();  // sent above: the prompt waits for its answer
        }
    }
    if (!rt.unsent_prompt.empty()) {
        // The turn's own prompt first, once Claude's own turn has ended.
        if (rt.adapter->prompt_waits()) return Status::ok();
        if (muse_model_changed(rt)) {
            // A model request does not send the prompt. Its answer will try this block again.
            try {
                if (send_muse_model(rt, std::exchange(rt.unsent_prompt, {})).is_ok()) return Status::ok();
            } catch (...) {
                // Even a partial settings write leaves the prompt unwritten.
            }
            return recover_muse_model_write(rt);
        }
        if (Status ps = record_peer_write(rt, rt.unsent_peer_give); !ps.is_ok()) return ps;

        // A throw or an ambiguous write must not leave an exact retry on the exit path.
        auto person = std::exchange(rt.snap.deferred_person_prompt, std::nullopt);
        auto bus_prompt = std::exchange(rt.snap.deferred_bus_prompt, std::nullopt);
        if (person || bus_prompt) {
            // A refused intent leaves the frame pending. After a committed intent a crash
            // cannot distinguish a write from a cut immediately before the syscall.
            // Claude's own output may already have appeared on this turn. It cannot
            // acknowledge a prompt we have yet to write.
            const bool previously_answered = std::exchange(rt.snap.turn_answered, false);
            rt.snap.turn_request = person ? person : bus_prompt;
            rt.snap.deferred_write_turn = rt.snap.open_turn;
            // The bus may already have finished this occurrence while it waited here.
            rt.snap.deferred_write_is_self_timer = bus_prompt && bus_prompt->timer_only;
            if (Status ps = records_.commit(rt.snap); !ps.is_ok()) {
                rt.snap.turn_answered = previously_answered;
                rt.snap.turn_request.reset();
                rt.snap.deferred_write_turn = 0;
                rt.snap.deferred_write_is_self_timer = false;
                rt.snap.deferred_person_prompt = std::move(person);
                rt.snap.deferred_bus_prompt = std::move(bus_prompt);
                return ps;
            }
        }
        const auto prompt = std::exchange(rt.unsent_prompt, {});
        auto peer = std::exchange(rt.unsent_peer_text, {});
        const auto give = std::exchange(rt.unsent_peer_give, 0);
        const auto replay_order = std::exchange(rt.unsent_peer_replay_order, 0);
        // The committed give already covers a server cut. Fence results from this read too.
        if (give != 0) rt.snap.deferred_write_turn = rt.snap.open_turn;
        ProcessWriteResult written;
        try {
            written = rt.proc->write_line_with_evidence(prompt);
        } catch (...) {
            written.status = Status::failed("The driver threw while writing its deferred prompt.");
        }
        if ((person || rt.snap.deferred_write_is_self_timer) && written.status.is_ok())
            rt.prompt_write_buffered_end = written.buffered_end;
        if (written.status.is_ok()) return_written(rt);
        if (!written.status.is_ok()) {
            if (!written.definitely_unwritten || (!person && !bus_prompt && peer.empty())) {
                if (person) rt.uncertain_person_turn = rt.snap.open_turn;
                // Do not send younger steers while the old host is being reaped, even in this read.
                rt.closing_since_ms = now_ms > 0 ? now_ms : last_now_ms_;
                kill_and_reap(rt);
                // Keep a peer's committed give. Only a server cut can replay it,
                // with the warning that the previous turn may have read it.
                return Status::ok();
            }
            // The harness accepted no bytes. Close it now: reset_dead_driver puts the already
            // shown opener ahead of unwritten steers and clears the turn's receipts in one commit.
            rt.snap.turn_request.reset();
            rt.snap.deferred_write_turn = 0;
            rt.snap.deferred_write_is_self_timer = false;
            rt.snap.deferred_person_prompt = std::move(person);
            rt.snap.deferred_bus_prompt = std::move(bus_prompt);
            rt.unsent_peer_text = std::move(peer);
            rt.unsent_peer_give = give;
            rt.unsent_peer_replay_order = replay_order;
            take_back_ended_notice(rt);
            Status saved = handle_driver_crash(rt.snap.config.session_id, "the driver refused its first prompt write");
            if (!saved.is_ok()) {
                // The process is gone. Retry the resulting snapshot before another poll can drain it.
                rt.output_checkpoint_before = rt.snap.transcript.stored_as();
                start_what_waits(rt);
            }
            return saved;
        }
    }
    // The prompt is refused and only the reason is awaited: nothing more goes into it. The turn's end gives it back.
    if (rt.adapter->grok_refusal_waits()) {
        sync_steer_tracking(rt);
        return Status::ok();
    }
    const bool mcp_busy = rt.snap.mcp_wait_active || rt.adapter->has_active_mcp_call();
    if (rt.adapter->queues_steers() && !faults_.unbounded_queue_steers && mcp_busy) {
        rt.adapter->set_has_pending_steers(!rt.snap.pending_steers.empty());
        sync_steer_tracking(rt);
        return Status::ok();
    }
    bool refused_any = false;
    while (!rt.snap.pending_steers.empty() && rt.adapter->can_dispatch_queued_steer(now_ms, rt.snap.open_turn)) {
        SessionSnapshot::PendingSteer& ps = rt.snap.pending_steers.front();
        // Read and fitted first: those behind it wait, so the order holds (v1 driver.ts pushSteers).
        if (!steer_images_ready(rt, ps.text)) break;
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
            forget_turn_give(rt.snap, ps.give);
            rt.adapter->forget_unsent_steer(refused_id);
            rt.adapter->mark_steer_refused(refused_id);
            rt.snap.pending_steers.pop_front();
            rt.adapter->set_has_pending_steers(!rt.snap.pending_steers.empty());
            rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
                SessionSnapshot::TranscriptItem::Kind::Notice, rt.snap.open_turn,
                "A steer was not sent: its line is over this harness's limit of " +
                    std::to_string(max_write_line_bytes(rt.snap.config.harness)) + " bytes."});
            refused_any = true;
            continue;
        }
        auto recovery_text = std::exchange(ps.recovery_text, std::nullopt);
        std::deque<SessionSnapshot::QueuedPrompt> originals;
        for (std::size_t i = 0; i < ps.queued_person_parts; ++i) {
            originals.push_back(std::move(rt.snap.queue.front()));
            rt.snap.queue.pop_front();
        }
        const std::size_t transcript_before = rt.snap.transcript.size();
        const std::string person_named = ps.queued_person_entry;
        if (!ps.queued_person_entry.empty()) {
            // A cut after write intent may not replay the steer. Keep the person's text in that same commit.
            rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
                SessionSnapshot::TranscriptItem::Kind::UserPrompt, rt.snap.open_turn, ps.queued_person_entry, false});
        }
        const auto restore_originals = [&] {
            rt.snap.transcript.resize(transcript_before);
            rt.snap.queue.insert(rt.snap.queue.begin(), std::make_move_iterator(originals.begin()),
                                 std::make_move_iterator(originals.end()));
        };
        const bool owned_give = std::find(rt.snap.unwritten_turn_gives.begin(), rt.snap.unwritten_turn_gives.end(),
                                          ps.give) != rt.snap.unwritten_turn_gives.end();
        const Status saved = owned_give ? record_peer_write(rt, ps.give)
                                       : (recovery_text || !originals.empty() ? records_.commit(rt.snap) : Status::ok());
        if (!saved.is_ok()) {
            restore_originals();
            ps.recovery_text = std::move(recovery_text);
            rt.adapter->forget_unsent_steer(ps.steer_id);
            return saved;
        }
        ProcessWriteResult written;
        try {
            written = rt.proc->write_line_with_evidence(line);
        } catch (...) {
            written.status = Status::failed("The driver threw while writing a steer.");
        }
        if (!written.status.is_ok()) {
            const auto id = ps.steer_id;
            rt.adapter->forget_unsent_steer(id);
            if (written.definitely_unwritten) {
                restore_originals();
                ps.recovery_text = std::move(recovery_text);
                if (owned_give) {
                    forget_turn_give(rt.snap, ps.give);
                    rt.snap.unwritten_turn_gives.push_back(ps.give);
                }
                if (Status restored = records_.commit(rt.snap); !restored.is_ok()) {
                    rt.output_checkpoint_before = rt.snap.transcript.stored_as();
                    return restored;
                }
                return written.status;
            }
            if (!person_named.empty() &&
                !note_first_person_name(store_, rt.snap, person_named).is_ok()) {
                std::fprintf(stderr, "nexus drivers[%s]: could not keep the prompt session name\n",
                             rt.snap.config.session_id.c_str());
            }
            // Some bytes may have been accepted. Retire that host without retrying this frame.
            rt.snap.pending_steers.pop_front();
            rt.adapter->set_has_pending_steers(!rt.snap.pending_steers.empty());
            sync_steer_tracking(rt);
            if (uncertain_steer) *uncertain_steer = id;
            rt.closing_since_ms = now_ms > 0 ? now_ms : last_now_ms_;
            kill_and_reap(rt);
            // Leave the committed peer give on the cut turn. Only a server cut
            // may replay it, with a warning that the driver might have read it.
            return Status::ok();
        }
        if (!person_named.empty() &&
            !note_first_person_name(store_, rt.snap, person_named).is_ok()) {
            std::fprintf(stderr, "nexus drivers[%s]: could not keep the prompt session name\n",
                         rt.snap.config.session_id.c_str());
        }
        rt.jobs.finished.clear();  // as at a prompt: the harness is alive to tell the AI of those
        const std::uint64_t dispatched_id = ps.steer_id;
        const bool dispatched_person = ps.person;
        if (!dispatched_person) rt.snap.peer_steers_sent.push_back(ps);
        if (names_incoming(ps.text)) {
            const std::size_t before = rt.snap.transcript.size();
            images_given(rt, ps.text, rt.snap.open_turn);
            refused_any = refused_any || rt.snap.transcript.size() != before;
        }
        rt.snap.pending_steers.pop_front();
        if (rt.snap.config.harness != Harness::Mock) ++rt.next_req_id;
        rt.adapter->set_has_pending_steers(!rt.snap.pending_steers.empty());
        if (dispatched_person && rt.snap.open_turn_is_peer) {
            // Keep the part before the person's intervention on the peer side of the boundary.
            const auto before = rt.snap.transcript.size();
            seal_growing_internal(rt, true);
            if (rt.turn_redactor && rt.turn_redactor->mark_cut()) {
                rt.notice_cuts.push_back({rt.snap.transcript.size(), rt.snap.transcript.size() != before, {}, true});
            }
            rt.snap.open_turn_is_peer = false;
        }
        rt.adapter->on_steer_dispatched(dispatched_id, dispatched_person);
        if (rt.adapter->queues_steers() && !faults_.unbounded_queue_steers) {
            break; // Strictly one session/prompt steer at a time on Antigravity!
        }
    }
    rt.adapter->set_has_pending_steers(!rt.snap.pending_steers.empty());
    sync_steer_tracking(rt);
    if (refused_any) return persist_session(rt.snap);
    return Status::ok();
}

Status DriverSessionManager::steer_open_turn(const std::string& session_id, std::string text, bool person,
                                             std::string* yield_notice_out, std::uint64_t now_ms,
                                             std::optional<std::vector<std::string>> bus_shown,
                                             SteerFailure* failure, std::size_t queued_person_parts,
                                             std::string queued_person_entry) {
    if (failure) *failure = SteerFailure::Other;
    const auto refuse_size = [&] {
        if (failure) *failure = SteerFailure::TooLarge;
        return Status::refused(std::string(kSteerLineTooLarge));
    };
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
    // Signed out likewise: the person's own turn may be open on the account, another AI's words wait for the login (v1
    // Hub::holdReason, hub.cpp:2091-2095, asked before any delivery).
    if (!person && held_for_sign_in(rt)) return Status::refused(std::string(kHeldForSignIn));
    // Held for credits, nothing but the person's own words go to the account: the person's turn opens while held, and
    // another AI's message does not steer into it (v1 Drivers::preparePrompt refuses a send not the person's before it
    // steers, drivers.cpp:1268-1277).
    if (now_ms > 0) last_now_ms_ = now_ms;
    if (!person && !faults_.peer_steer_while_held &&
        !rt.snap.credits.can_auto_send(now_ms > 0 ? now_ms : last_now_ms_, rt.snap.config.harness,
                                       rt.snap.config.account_has_fallback)) {
        return Status::refused("held for credits: another AI's message waits for the reset");
    }
    if (text.size() > max_write_line_bytes(rt.snap.config.harness)) {
        return refuse_size();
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
        if (probe.size() + pictures_to_come(rt, text) > max_write_line_bytes(rt.snap.config.harness)) {
            return refuse_size();
        }
    }
    if (bus_shown) {
        for (auto& shown : *bus_shown) shown = scrub_text(shown);
    }
    const bool mcp_busy = rt.snap.mcp_wait_active || rt.adapter->has_active_mcp_call();
    const bool preempt = person && harness_queues(rt.snap.config.harness) && mcp_busy;
    const bool waits = !rt.snap.pending_steers.empty() || !rt.unsent_prompt.empty() || opener_waits(rt) ||
                       (rt.adapter->queues_steers() && !faults_.unbounded_queue_steers && mcp_busy && !preempt) ||
                       !rt.adapter->can_dispatch_queued_steer(now_ms > 0 ? now_ms : last_now_ms_, rt.snap.open_turn);
    if (queued_person_parts != 0 && (waits || queued_person_parts > rt.snap.queue.size())) {
        return Status::refused("the queued prompts are not ready to steer");
    }
    if (waits && !queued_prompt_fits(rt, scrub_text(text), !person)) {
        return refuse_size();
    }

    rt.snap.last_steer_sent_cancel = false;
    // Row 3.8, DRV-2: everything this steer changes in the session's record is staged in memory and committed
    // BEFORE any line of it (the MCP yield, the stop, the steer) is written to the driver. A failed commit puts
    // memory back, writes nothing and tells the caller, so a refused steer never reached the harness (the bus sends
    // a peer's again later, once). The rollback copies are the few fields the preempt changes.
    const bool prev_mcp_wait_active = rt.snap.mcp_wait_active;
    const std::string prev_mcp_wait_nonce = rt.snap.mcp_wait_nonce;
    const std::string prev_mcp_wait_tool = rt.snap.mcp_wait_tool;
    const std::uint32_t prev_mcp_preempt_count = rt.snap.mcp_preempt_count;
    const std::string prev_last_mcp_yield_notice = rt.snap.last_mcp_yield_notice;
    std::string notice;
    std::string bus_yield;
    if (preempt) {
        const std::string tool = !rt.snap.mcp_wait_tool.empty()
                                     ? rt.snap.mcp_wait_tool
                                     : (rt.adapter->has_active_mcp_call() ? rt.adapter->active_mcp_title() : "mcp");
        notice = std::string("PREEMPTED: live user steer arrived") +
                 (rt.snap.open_turn_is_peer ? " during peer turn" : "") +
                 "; yielding blocked MCP tool wait (" + tool + ") without cancelling turn/subagents.";
        if (!rt.snap.mcp_wait_nonce.empty()) {
            bus_yield = proto::encode_server_message(proto::BusResult{rt.snap.mcp_wait_nonce, "", notice});
        }
        rt.snap.mcp_wait_active = false;
        rt.snap.mcp_wait_nonce.clear();
        rt.snap.mcp_wait_tool.clear();
        ++rt.snap.mcp_preempt_count;
        notice = scrub_text(notice);
        rt.snap.last_mcp_yield_notice = notice;
    }
    const std::uint64_t sid = rt.next_steer_id++;
    const Unspent unspent = unspent_give(session_id);
    const auto& give = unspent.bus;
    const std::uint64_t attempt = give && give->contains_mail ? give->attempt : 0;
    if (attempt != 0 && !faults_.forget_turn_gives && !faults_.forget_steer_gives) {
        rt.snap.unwritten_turn_gives.push_back(attempt);
    }
    std::optional<std::string> recovery_text;
    if (queued_person_parts == 0) recovery_text = scrub_text(text);
    rt.snap.pending_steers.push_back(SessionSnapshot::PendingSteer{
        sid, std::move(text), person, bus_shown, attempt, std::move(recovery_text), queued_person_parts,
        std::move(queued_person_entry), give ? give->ids : std::vector<std::string>{}});
    const auto drop_this_steer = [&rt, sid]() {
        auto& q = rt.snap.pending_steers;
        const std::size_t before = q.size();
        q.erase(std::remove_if(q.begin(), q.end(),
                               [sid](const SessionSnapshot::PendingSteer& p) { return p.steer_id == sid; }),
                q.end());
        rt.adapter->set_has_pending_steers(!q.empty());
        return q.size() != before;  // false: it had left the queue, so it was written (or refused)
    };
    const auto unstage = [&]() {
        rt.snap.pending_steers.pop_back();
        forget_turn_give(rt.snap, attempt);
        rt.next_steer_id = sid;
        rt.snap.mcp_wait_active = prev_mcp_wait_active;
        rt.snap.mcp_wait_nonce = prev_mcp_wait_nonce;
        rt.snap.mcp_wait_tool = prev_mcp_wait_tool;
        rt.snap.mcp_preempt_count = prev_mcp_preempt_count;
        rt.snap.last_mcp_yield_notice = prev_last_mcp_yield_notice;
    };
    if (waits && !unwritten_work_fits(rt)) {
        unstage();
        return Status::refused(std::string(kSessionRecordTooLarge));
    }
    if (Status cs = persist_session_given(rt.snap, BusGivenAs::Sending); !cs.is_ok()) {
        unstage();
        return cs;
    }

    if (preempt) {
        if (!bus_yield.empty()) {
            Status bs = rt.proc->write_line(bus_yield);
            if (!bs.is_ok()) {
                // Nothing reached the driver: the yield it stored is taken back, in memory and in the store.
                unstage();
                if (Status rs = take_back_given(rt.snap, unspent); !rs.is_ok()) {
                    return Status::failed(bs.message() + "; the yield it stored could not be taken back: " +
                                          rs.message());
                }
                return bs;
            }
        }
        rt.adapter->note_mcp_preempted();
        if (yield_notice_out) *yield_notice_out = notice;

        if (faults_.send_cancel_on_person_preempt) {
            rt.snap.last_steer_sent_cancel = true;
            const std::string stop_line =
                rt.adapter->encode_stop(rt.next_req_id++, rt.snap.open_turn, rt.snap.vendor_session_id);
            Status ws = rt.proc->write_line(stop_line);
            if (!ws.is_ok()) {
                drop_this_steer();
                return ws;
            }
            rt.snap.child_count = 0;
            rt.snap.stopped_children = false;
            rt.snap.child_labels.clear();
            rt.snap.child_models.clear();
            rt.snap.child_efforts.clear();
            rt.snap.child_programs.clear();
        }
    }

    rt.adapter->set_has_pending_steers(true);
    const bool peer_before_dispatch = rt.snap.open_turn_is_peer;
    std::uint64_t uncertain_steer = 0;
    Status ds = push_pending_steers(rt, now_ms, &uncertain_steer);
    if (failure && uncertain_steer == sid) *failure = SteerFailure::Uncertain;
    if (!ds.is_ok()) {
        // The caller is told this steer failed, so it must not stay pending for a later push to deliver.
        const bool never_sent = drop_this_steer();
        if (never_sent) {
            forget_turn_give(rt.snap, attempt);
            // It is given again, so the store must not go on saying the driver has it (bus_given.h).
            if (Status rs = take_back_given(rt.snap, unspent); !rs.is_ok()) {
                return Status::failed(ds.message() + "; the steer it stored could not be taken back: " + rs.message());
            }
        }
        return ds;
    }
    if (rt.adapter->refused_steers().count(sid) != 0) {
        // Its line was over the cap when written (a pasted image grew since the check above): never sent.
        if (Status ps = take_back_given(rt.snap, unspent); !ps.is_ok()) return ps;
        return refuse_size();
    }
    // The person's is read when the tool call the AI is in ends: now (v1 driver.py preempt_person_steer).
    if (person && end_calls_) (void)end_calls_(session_id);
    // The steer is in the driver (or waits behind the one in flight, as before). Its dispatch changes the record only
    // when a person's steer ends a peer's part of the turn (the reply sealed before it), or when it is another AI's
    // message the person sees. A refusal to save that display does not undo the bus take.
    const bool shows = bus_shown && !bus_shown->empty();
    if (!shows && rt.snap.open_turn_is_peer == peer_before_dispatch) return Status::ok();
    if (shows) {
        // Another AI's message taken into the turn stands below what the AI had said (v1 Hub::deliverBus).
        append_items_internal(rt, bus_rows(*bus_shown, give ? give->ids : std::vector<std::string>{}, rt.snap.open_turn,
                                           rt.snap.open_turn_is_peer));
        // If this steer still waits, persist its shown marker with the entries above.
        auto& pending = rt.snap.pending_steers;
        if (!pending.empty() && pending.back().steer_id == sid) pending.back().bus_shown->clear();
    }
    Status saved = persist_session(rt.snap);
    if (!saved.is_ok() && !store_.failed() && shows && attempt != 0) {
        rt.output_checkpoint_before = rt.snap.transcript.stored_as();
        return Status::ok();
    }
    return saved;
}

bool DriverSessionManager::person_waits_behind_turn(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return false;
    const Runtime& rt = it->second;
    if (!harness_queues(rt.snap.config.harness) || rt.snap.open_turn == 0) return false;
    const auto& queue = rt.snap.queue;
    if (std::any_of(queue.begin(), queue.end(), [](const auto& q) { return !q.is_peer && !q.is_wake; })) return true;
    const auto& steers = rt.snap.pending_steers;
    return std::any_of(steers.begin(), steers.end(), [&rt](const auto& s) {
        return s.person && (!rt.adapter || rt.adapter->refused_steers().count(s.steer_id) == 0);
    });
}

bool DriverSessionManager::turn_waits_on(const std::string& session_id, std::uint64_t turn) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return false;
    const Runtime& rt = it->second;
    switch (rt.snap.config.harness) {
        case Harness::Claude: return false;
        case Harness::Codex: return turn == rt.snap.open_turn && rt.adapter && rt.adapter->in_own_call();
        case Harness::Muse: return turn == rt.snap.open_turn;
        case Harness::Antigravity:
        case Harness::Grok:
        case Harness::Mock: return true;
    }
    return true;
}

Status DriverSessionManager::stop_and_clear_queue(const std::string& session_id) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    // Commit the removal before interrupting. Done can immediately drain the queue.
    if (!rt.snap.queue.empty() || rt.snap.wake_pending || !rt.snap.held_wake.empty() ||
        rt.snap.deferred_person_prompt || rt.snap.deferred_bus_prompt || !rt.snap.pending_steers.empty()) {
        auto person = std::exchange(rt.snap.deferred_person_prompt, std::nullopt);
        auto bus_prompt = std::exchange(rt.snap.deferred_bus_prompt, std::nullopt);
        decltype(rt.snap.queue) saved;
        saved.swap(rt.snap.queue);
        auto steers = std::move(rt.snap.pending_steers);
        rt.snap.pending_steers.clear();
        const bool wake = rt.snap.wake_pending;
        std::string held = std::move(rt.snap.held_wake);
        rt.snap.wake_pending = false;
        rt.snap.held_wake.clear();
        Status status = persist_session(rt.snap);
        if (!status.is_ok()) {
            saved.swap(rt.snap.queue);
            rt.snap.pending_steers = std::move(steers);
            rt.snap.deferred_person_prompt = std::move(person);
            rt.snap.deferred_bus_prompt = std::move(bus_prompt);
            rt.snap.wake_pending = wake;
            rt.snap.held_wake = std::move(held);
            return status;
        }
    }
    rt.snap.pending_steers.clear();
    if (rt.adapter) rt.adapter->set_has_pending_steers(false);
    rt.take = {};
    forget_images(rt);
    rt.discard_steers_for_turn = rt.snap.open_turn;
    return stop_open_turn(session_id);
}

Status DriverSessionManager::blank_slate(const std::string& session_id, DriverBlankSlate* out) {
    return blank_slate_internal(session_id, out, /*restarting=*/false);
}

Status DriverSessionManager::blank_slate_internal(const std::string& session_id, DriverBlankSlate* out, bool restarting) {
    if (out) *out = DriverBlankSlate{};
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    DriverBlankSlate rep;
    const bool was_stopped = rt.snap.stopped_by_person;
    const bool was_await = rt.snap.await_person;
    const bool wake_pending = rt.snap.wake_pending;
    const auto stopped_open_turn = std::exchange(rt.snap.stopped_open_turn, rt.snap.open_turn);
    const bool stopped_children = std::exchange(rt.snap.stopped_children, rt.snap.child_count != 0);
    const bool go_on_owed = std::exchange(rt.snap.go_on_owed, false);
    const bool sign_in_go_on_owed = std::exchange(rt.snap.sign_in_go_on_owed, false);
    std::string held_wake = std::move(rt.snap.held_wake);
    auto previous_queue = std::move(rt.snap.queue);
    auto previous_steers = std::move(rt.snap.pending_steers);
    // The stop first: nothing below, and nothing after, opens a turn until the person prompts. A restart still
    // starting is taken back: its fresh driver, once seen, must not end this stop.
    rt.restart.reset();
    rt.start_owed = false;
    rt.snap.stopped_by_person = true;
    rt.snap.await_person = false;
    end_start_wait(rt);  // and one that still waits for what it needs
    // What waits: another AI's prompt is kept (held); the person's queued prompts, wakes and the driver's own wake
    // are dropped (stop_rule.h keptByStop). Steers not yet written into the stopped turn: the person's are dropped,
    // another AI's are kept as its prompts, behind the queue.
    std::deque<SessionSnapshot::QueuedPrompt> kept;
    if (rt.snap.deferred_bus_prompt && !rt.snap.deferred_bus_prompt->timer_only && !rt.snap.deferred_bus_prompt->unfinished)
        kept.push_back(*rt.snap.deferred_bus_prompt);
    give_back_unsent_peer(rt.unsent_peer_text, rt.unsent_peer_give, kept, rt.unsent_peer_replay_order);
    const auto previous_limit = std::exchange(rt.snap.limit, {});
    for (const auto& q : previous_queue) {
        // A request that a limit cut was begun: a stop ends it, whoever's it was (v1 supervisor.cpp:1034).
        if (!q.unfinished && stop_rule::keptByStop(q.is_peer && !q.is_wake && !q.timer_only)) {
            kept.push_back(q);
        } else {
            ++rep.prompts_dropped;
        }
    }
    for (const auto& st : previous_steers) {
        if (stop_rule::keptByStop(!st.person)) {
            kept.push_back(SessionSnapshot::QueuedPrompt{st.text, true, false, false, shown_already(st)});
            kept.back().give = st.give;
        } else {
            ++rep.steers_dropped;
        }
    }
    const auto previous_gives = rt.snap.turn_gives;
    const auto previous_unwritten = rt.snap.unwritten_turn_gives;
    rep.peer_prompts_kept = kept.size();
    rt.snap.queue = std::move(kept);
    if (!faults_.stop_keeps_gives) forget_queued_gives(rt.snap);
    rt.snap.pending_steers.clear();
    rt.snap.wake_pending = false;
    const std::string previous_goal = rt.snap.goal;
    const auto previous_goal_next = rt.snap.goal_next_ms;
    const bool previous_clear_owed = rt.snap.goal_clear_owed;
    end_goal_on_stop(rt);
    rt.snap.held_wake.clear();
    Status ps = persist_session(rt.snap);
    // A restart always ends this driver, even when its stop could not be recorded.
    // Keep the stopped queue for that reset and the subsequent failure checkpoint.
    if (!ps.is_ok() && !restarting) {
        rt.snap.goal = previous_goal;
        rt.snap.goal_next_ms = previous_goal_next;
        rt.snap.goal_clear_owed = previous_clear_owed;
        rt.snap.limit = previous_limit;
        rt.snap.stopped_by_person = was_stopped;
        rt.snap.await_person = was_await;
        rt.snap.stopped_open_turn = stopped_open_turn;
        rt.snap.stopped_children = stopped_children;
        rt.snap.queue = std::move(previous_queue);
        rt.snap.pending_steers = std::move(previous_steers);
        rt.snap.turn_gives = previous_gives;
        rt.snap.unwritten_turn_gives = previous_unwritten;
        rt.snap.wake_pending = wake_pending;
        rt.snap.go_on_owed = go_on_owed;
        rt.snap.sign_in_go_on_owed = sign_in_go_on_owed;
        rt.snap.held_wake = std::move(held_wake);
        return ps;
    }
    // Codex takes its clear outside any turn, so its goal ends with the stop.
    if (rt.snap.goal_clear_owed && rt.snap.config.harness == Harness::Codex && rt.proc && rt.adapter && !rt.closing_since_ms &&
        rt.codex_boot == Runtime::CodexBoot::Ready) {
        (void)rt.proc->write_line(rt.adapter->encode_goal_command(kGoalClear));
        rt.goal_clear_tried = true;
    }
    rt.recovery.work = false;  // a recovery still owed tells the AI nothing to go on (v1 blankSlate)
    end_grok_batch(rt, grok_batch::EndKind::Stop, grok_batch::kStoppedByUser);
    rt.go_on_owed = false;  // cancel the sign-in retry only once the stop survives rollback
    if (rt.adapter) {
        rt.adapter->set_has_pending_steers(false);
        rt.adapter->stop_child_results(rt.snap.open_turn);
    }
    rt.take = {};
    forget_images(rt);
    rt.discard_steers_for_turn = rt.snap.open_turn;
    // What runs: the open turn, and the sub-agents it started, are stopped at the harness (its interrupt). The
    // harness reports the turn's end and its children's count, as for any stop.
    // One that has already exited cannot take the stop line; one that will not take it is ended with its children, so
    // that nothing it ran goes on (AppRestart.tla DoStop).
    const bool own_turn = rt.adapter && rt.adapter->own_turn_running();
    if (rt.adapter && rt.snap.open_turn == 0) rt.adapter->quell_own_turn();
    drop_unsent_prompt(rt);
    if (!ps.is_ok()) return ps;  // restart_driver ends it directly and reports the original failure
    // The open turn has not begun in Muse: a turn that runs there is Muse's own, dropped and stopped as on any stopped AI.
    if (rt.muse_model_req != 0) rt.adapter->quell_own_turn();
    if (rt.snap.child_count == 0 && opener_waits(rt) && !own_turn) {
        rep.turn_stopped = true;  // nothing runs in Muse yet (drop_unsent_prompt), or for the ACP setting either
    } else if ((rt.snap.open_turn != 0 || rt.snap.child_count > 0 || own_turn) && rt.proc && rt.adapter && !rt.closing_since_ms &&
        !rt.proc->poll_exit().exited) {
        // Background children can outlive the turn. The Mock protocol requires a positive turn ID.
        auto turn = rt.snap.open_turn;
        if (turn == 0 && rt.snap.config.harness == Harness::Mock && rt.snap.next_turn > 1)
            turn = rt.snap.next_turn - 1;
        rt.adapter->note_stop(rt.snap.open_turn);
        const std::string line = rt.adapter->encode_stop(rt.next_req_id++, turn, rt.snap.vendor_session_id);
        rep.turn_stopped = true;
        arm_stop_deadline(rt);
        if (!rt.proc->write_line(line).is_ok()) {
            end_driver_by_person(rt, last_now_ms_,
                                 rt.snap.open_turn == 0
                                     ? ""
                                     : "This turn was ended by the stop: its driver would not take the stop, so it was "
                                       "ended with its child agents before the turn's end.");
            ps = persist_session(rt.snap);
        }
    }
    if (out) *out = rep;
    if (!restarting && ps.is_ok() && rt.proc && stop_ends_driver(rt.snap.config.harness)) {
        rt.end_after_stop = true;
        ps = end_stopped_driver(rt, last_now_ms_);  // now, or once the stopped turn has ended
    }
    return ps;
}

Status DriverSessionManager::end_stop_by_person(const std::string& session_id, std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (!rt.snap.stopped_by_person && !rt.snap.await_person) return Status::ok();
    const bool was_stopped = rt.snap.stopped_by_person;
    const bool was_await = rt.snap.await_person;
    rt.snap.stopped_by_person = false;
    rt.snap.await_person = false;
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) {
        rt.snap.stopped_by_person = was_stopped;
        rt.snap.await_person = was_await;
        return ps;
    }
    // It is the end of a restart that was still starting, as the person's prompt is (AppRestart.tla DoEnter).
    clear_pending_restart(rt.snap.config.ai_name);
    // What was held goes now, in order: the queue, then a held wake.
    if (!rt.snap.queue.empty()) rt.start_refused = false;
    // With no driver up the polls start it.
    if (!rt.proc) start_what_waits(rt);
    Status ds = drain_queue_internal(rt, now_ms);
    if (!ds.is_ok() && (rt.start_refused || rt.start_failed)) return Status::ok();  // the stop has ended; what waited waits for a driver
    if (!ds.is_ok()) return ds;
    if (rt.snap.open_turn == 0 && rt.snap.wake_pending && !rt.snap.driver_down && !rt.snap.sign_in_held) {
        Status ws = send_automated_wake(session_id, "Automated wake: the person prompted; resuming held work.", now_ms);
        return !ws.is_ok() && (rt.start_refused || rt.start_failed) ? Status::ok() : ws;  // still owed, as the queue is
    }
    return Status::ok();
}

Status DriverSessionManager::clear_session_context(const std::string& session_id, std::uint64_t declared_before) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& current = it->second;
    Runtime fresh;
    fresh.snap.global_id = current.snap.global_id;
    fresh.snap.declared_before = std::max(current.snap.declared_before, declared_before);
    fresh.snap.config = current.snap.config;
    fresh.snap.former_dirs = current.snap.former_dirs;
    fresh.snap.next_account = current.snap.next_account;
    fresh.snap.account_request = current.snap.account_request;
    fresh.snap.account_pinned = current.snap.account_pinned;
    if (current.snap.goal_next_ms != 0) {       // nexus's own to keep; one the harness held went with its conversation
        fresh.snap.goal = current.snap.goal;
        fresh.snap.goal_next_ms = current.snap.goal_next_ms;
    }
    fresh.snap.next_turn = current.snap.next_turn;
    fresh.snap.revision = current.snap.revision + 1;
    fresh.snap.sign_in_held = current.snap.sign_in_held;
    fresh.snap.stopped_by_person = current.snap.stopped_by_person;
    fresh.snap.await_person = current.snap.await_person;
    fresh.snap.credits = current.snap.credits;
    // Counts friends read go on: a new conversation is no end of a driver and no word of one.
    fresh.snap.heard = current.snap.heard;
    fresh.snap.driver_ends = current.snap.driver_ends;
    fresh.snap.last_end = current.snap.last_end;
    fresh.recovery = current.recovery;  // the recoveries run count on; the one owed was for what is cleared
    fresh.recovery.settle();
    // Nothing that waited goes on: no prompt, another AI's included, no steer and no wake (v1 Supervisor::resetContext,
    // supervisor.cpp:597-611). What the bus still holds is the bus's.
    // A new conversation of the same AI: its committed definition is still what its next start is composed from.
    fresh.committed_prompt = current.committed_prompt;
    fresh.snap.instructions_commit_sha = current.snap.instructions_commit_sha;
    fresh.snap.instructions_sha256 = current.snap.instructions_sha256;
    fresh.adapter = std::make_unique<HarnessAdapter>(fresh.snap.config.harness);
    configure_adapter_context(fresh);

    // One the harness held is not carried: it went with the conversation that ends.
    // Commit the fresh context before retiring the old process. A failed write leaves the
    // running turn and queue intact, and late replies cannot enter the new transcript.
    // What is owed of ended work goes with it, and so does the mark of the driver about to end: a server that dies
    // before the second commit owes its "unknown".
    fresh.snap.ended = current.snap.ended;
    if (fresh.snap.ended.turn != 0) fresh.snap.ended.resend(2);
    fresh.snap.durable_live = current.proc != nullptr;
    const auto saved = persist_session(fresh.snap);
    if (!saved.is_ok()) return saved;
    (void)usage_book_.session_cleared(fresh.snap.global_id); // v1 supervisor.cpp:612-615
    (void)usage_book_.flush();
    end_driver_now(current, last_now_ms_);
    release_runtime_seat_mcp(current);
    // What became of the old driver's work is said in the fresh context too.
    const bool had_driver = current.proc != nullptr;
    fresh.snap.ended = std::move(current.snap.ended);
    fresh.snap.durable_live = false;
    // A clear ends one of the fresh drivers the whole AI is waiting for. Keep
    // the restart's reply address until the failure reaches the requesting tab.
    fresh.restart = std::move(current.restart);
    current = std::move(fresh);
    if (current.restart) {
        fail_pending_restart(current.snap.config.ai_name, "a conversation was cleared during the restart");
    }
    return had_driver ? persist_session(current.snap) : Status::ok();
}

Status DriverSessionManager::stop_open_turn(const std::string& session_id) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    return stop_open_turn(it->second).status;
}

ProcessWriteResult DriverSessionManager::stop_open_turn(Runtime& rt) {
    if (rt.snap.open_turn == 0 || !rt.proc) return {Status::ok()};
    end_grok_batch(rt, grok_batch::EndKind::Stop, grok_batch::kStoppedByUser);  // v1 grok_batch.py turn_end
    // Even a closing driver still owns the prompt until its exit is observed.
    auto person = std::exchange(rt.snap.deferred_person_prompt, std::nullopt);
    auto bus_prompt = std::exchange(rt.snap.deferred_bus_prompt, std::nullopt);
    if (person || bus_prompt) {
        if (Status ps = persist_session(rt.snap); !ps.is_ok()) {
            rt.snap.deferred_person_prompt = std::move(person);
            rt.snap.deferred_bus_prompt = std::move(bus_prompt);
            return {ps, true};
        }
    }
    if (rt.closing_since_ms) return {Status::ok()};
    drop_unsent_prompt(rt);
    rt.adapter->note_stop(rt.snap.open_turn);
    if (rt.muse_model_req != 0) {
        const bool own_turn = rt.adapter->own_turn_running();
        rt.adapter->quell_own_turn();
        if (!own_turn) return {Status::ok()};  // nothing runs in Muse yet
    }
    if (acp_settings_wait(rt)) return {Status::ok()};  // or for the ACP setting (session_settings.cpp)
    arm_stop_deadline(rt);
    const std::string line = rt.adapter->encode_stop(rt.next_req_id++, rt.snap.open_turn, rt.snap.vendor_session_id);
    return rt.proc->write_line_with_evidence(line);
}

Status DriverSessionManager::send_automated_wake(const std::string& session_id, std::string prompt,
                                                 std::uint64_t now_ms, std::uint64_t* turn_out) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;

    // Row 3.8: a held wake is told "held" only once the store keeps it pending; a failed commit is returned as it is
    // (fail-stop), with memory as stored.
    const bool prev_wake_pending = rt.snap.wake_pending;
    const auto hold_wake = [&]() {
        rt.snap.wake_pending = true;
        Status ps = persist_session(rt.snap);
        if (!ps.is_ok()) rt.snap.wake_pending = prev_wake_pending;
        return ps;
    };
    if (rt.snap.await_person || !stop_rule::opensByItself(rt.snap.stopped_by_person)) {
        // Held, never lost: it goes once the person has prompted (v1 #1272: no recovery, limit or harness wake opens
        // a turn of a stopped AI).
        if (Status ps = hold_wake(); !ps.is_ok()) return ps;
        return Status::refused("stopped by the person: the wake is held until the person prompts");
    }
    // Not taken, so its sender keeps it until the account signs in (v1 Hub::deliverNote, hub.cpp:1900-1912: NotNow).
    if (held_for_sign_in(rt)) return Status::refused(std::string(kHeldForSignIn));
    if (!faults_.wake_while_throttled &&
        !rt.snap.credits.can_auto_send(now_ms, rt.snap.config.harness, rt.snap.config.account_has_fallback)) {
        if (Status ps = hold_wake(); !ps.is_ok()) return ps;
        return Status::refused("OutOfCredits hold active before reset_at; refusing automated wake");
    }
    if (rt.snap.open_turn != 0 || turn_waits_for_network(rt) ||
        (rt.snap.limit.waits != SessionSnapshot::Limit::Waits::No && !faults_.wake_while_throttled)) return hold_wake();
    // The wake lifts the down mark with its open, in one commit; an open that fails before or at its commit puts it
    // back, as the store still has it. The out itself stays until a turn answers.
    const bool prev_driver_down = rt.snap.driver_down;
    rt.snap.driver_down = false;
    const std::uint64_t next_turn = rt.snap.next_turn;
    Status os = open_go_on(rt, std::move(prompt), now_ms, turn_out);
    if (!os.is_ok() && rt.snap.next_turn == next_turn) {
        rt.snap.driver_down = prev_driver_down;
    }
    return os;
}

Status DriverSessionManager::take_driver_wake(Runtime& rt, std::string prompt, std::uint64_t now_ms,
                                               bool stopped_child) {
    // Dropped, as v1's wakeable() refuses it: the person has the AI stopped (stop_rule.h) or goes first after a
    // /restart, its account is signed out,
    // its driver is going, or a turn is open or prompts wait (the driver gives that turn what it held).
    const bool adopts = rt.adapter && rt.adapter->adopts_own_turn();
    const bool stopped = stopped_child || !stop_rule::opensByItself(rt.snap.stopped_by_person) || rt.snap.await_person;
    // At a limit what waits is the refused request, for longer than a moment: the wake is kept, as through a credits hold.
    const bool at_limit = rt.snap.limit.waits != SessionSnapshot::Limit::Waits::No;
    if (stopped || held_for_sign_in(rt) || rt.closing_since_ms || rt.snap.open_turn != 0 || (!rt.snap.queue.empty() && !at_limit)) {
        if (adopts && (stopped || !rt.adapter->keeps_own_turn_untaken())) rt.adapter->quell_own_turn();
        // The person stopped the AI: a turn its harness begins itself is stopped too (v1 driver.ts stopOwn).
        if (adopts && stopped && rt.proc && !rt.closing_since_ms && rt.adapter->own_turn_running()) {
            const auto line = rt.adapter->encode_stop(rt.next_req_id++, 0, rt.snap.vendor_session_id);
            if (!rt.proc->write_line(line).is_ok()) {
                // A cancelled handover can otherwise wait forever for its result.
                end_driver_by_person(rt, now_ms, "");
                start_what_waits(rt);
                return persist_session(rt.snap);
            }
        }
        return Status::ok();
    }
    // Kept through a credits hold (a usage limit's reset time, a stated wait): it goes once the hold ends.
    if (at_limit || !rt.snap.credits.can_auto_send(now_ms, rt.snap.config.harness, rt.snap.config.account_has_fallback)) {
        if (prompt.empty()) return Status::ok();
        const bool was_pending = rt.snap.wake_pending;
        std::string was_held = std::move(rt.snap.held_wake);
        rt.snap.held_wake = std::move(prompt);
        rt.snap.wake_pending = true;
        Status ps = persist_session(rt.snap);
        if (!ps.is_ok()) {
            rt.snap.held_wake = std::move(was_held);
            rt.snap.wake_pending = was_pending;
        }
        return ps;
    }
    // Nor from a driver whose login was refused, which the next turn ends: what it says is the refused turn's end.
    if (rt.snap.driver_down || rt.refused_login) {
        if (adopts) rt.adapter->quell_own_turn();
        return Status::ok();
    }
    const std::string kept = prompt;
    bool adoption_refused = false;
    Status os = adopts ? adopt_own_turn(rt, std::move(prompt), now_ms, &adoption_refused)
                       : open_turn_internal(rt, std::move(prompt), true, now_ms, nullptr);
    if (os.is_ok() || os.message() == kPromptLineTooLarge || os.message() == kSessionRecordTooLarge) return os;
    // A write that failed was this event's one try: the wake is kept and sent at a later poll, never lost.
    if (rt.snap.open_turn == 0 && !kept.empty() && !store_.failed()) {
        rt.snap.held_wake = kept;
        rt.snap.wake_pending = true;
        Status saved = persist_session(rt.snap);
        // Muse can buffer the rest of this read behind the restored start.
        if (adoption_refused) return saved;
    }
    return os;
}

Status DriverSessionManager::adopt_own_turn(Runtime& rt, std::string prompt, std::uint64_t now_ms,
                                           bool* adoption_refused) {
    // Claude's own turn is the wake's turn: opened with nothing written, then given the lines it has said so far
    // (v1 driver.ts send() with wake:true, :1693-1707). Taken before the open, which starts the adapter's turn afresh.
    const bool running = rt.adapter->own_turn_running();
    const HarnessAdapter::TurnContextSnapshot before = rt.adapter->snapshot_turn_context();
    std::vector<std::string> held = rt.adapter->take_own_turn_lines();
    Status os = open_turn_internal(rt, std::move(prompt), true, now_ms, nullptr, false, nullptr, /*adopt=*/true);
    if (!os.is_ok()) {
        if (store_.failed() || os.message() == kSessionRecordTooLarge) {
            // It never opens: the lines go, and the wake with them.
            rt.adapter->drop_taken_own_turn(running);
            rt.snap.held_wake.clear();
            rt.snap.wake_pending = false;
            if (!store_.failed()) (void)persist_session(rt.snap);
        } else if (rt.snap.open_turn == 0) {
            rt.adapter->restore_turn_context(before);  // as it was: a later poll adopts it
            if (adoption_refused && rt.snap.config.harness == Harness::Muse && os.code() == Status::Code::Refused)
                *adoption_refused = true;
        }
        return os;
    }
    rt.settings.codex_command.clear();  // Codex works at the goal: the turn has it
    return replay_own_lines(rt, held, now_ms);
}

Status DriverSessionManager::replay_own_lines(Runtime& rt, const std::vector<std::string>& lines, std::uint64_t now_ms) {
    for (const auto& held_line : lines) {
        if (rt.snap.open_turn == 0) break;
        std::vector<proto::DriverMessage> evs;
        if (!rt.adapter->feed_vendor_line(held_line, rt.snap.open_turn, evs, now_ms, false, rt.snap.stopped_children).is_ok()) continue;
        for (const auto& ev : evs) {
            Status as = apply_driver_message(rt, ev, now_ms);
            if (!as.is_ok()) return as;
        }
    }
    return checkpoint_output(rt);
}

void DriverSessionManager::give_back_unsent_peer(std::string text, std::uint64_t give,
                                                 std::deque<SessionSnapshot::QueuedPrompt>& queue,
                                                 std::uint64_t order) {
    if (text.empty()) return;
    SessionSnapshot::QueuedPrompt prompt{std::move(text), true, false, true};
    prompt.give = give;
    prompt.replay_order = order;
    auto at = order == 0 ? queue.begin() : replay_queue_position(queue, order, /*restoring=*/true);
    queue.insert(at, std::move(prompt));
}

void DriverSessionManager::drop_unsent_prompt(Runtime& rt) {
    rt.snap.deferred_person_prompt.reset();
    rt.snap.deferred_bus_prompt.reset();
    rt.unsent_peer_text.clear();
    rt.unsent_peer_give = 0;
    rt.unsent_peer_replay_order = 0;
    if (rt.unsent_prompt.empty()) return;
    rt.unsent_prompt.clear();
    take_back_ended_notice(rt);
    if (opener_waits(rt)) return;  // no turn of theirs runs yet: the waited-for answer ends the open one
    if (rt.adapter) rt.adapter->own_turn_ends_open_turn();
}

bool DriverSessionManager::requeue_deferred_person_prompt(Runtime& rt) {
    if (!rt.snap.deferred_person_prompt || rt.snap.open_turn == 0 || rt.snap.stopped_by_person || turn_stopping(rt)) {
        return false;
    }
    rt.snap.queue.push_front(*rt.snap.deferred_person_prompt);
    return true;
}

bool DriverSessionManager::requeue_deferred_bus_prompt(Runtime& rt) {
    if (!rt.snap.deferred_bus_prompt || rt.snap.open_turn == 0 || rt.snap.stopped_by_person || turn_stopping(rt)) {
        return false;
    }
    rt.snap.queue.push_front(*rt.snap.deferred_bus_prompt);
    return true;
}

Status DriverSessionManager::send_held_wake(Runtime& rt, std::uint64_t now_ms) {
    if (rt.snap.held_wake.empty() || rt.snap.open_turn != 0 || !rt.snap.queue.empty() || rt.snap.driver_down ||
        held_for_sign_in(rt) || rt.closing_since_ms || rt.snap.await_person || rt.proc == nullptr ||
        !stop_rule::opensByItself(rt.snap.stopped_by_person) ||
        !rt.snap.credits.can_auto_send(now_ms, rt.snap.config.harness, rt.snap.config.account_has_fallback)) {
        return Status::ok();
    }
    if (rt.adapter && rt.adapter->adopts_own_turn()) return adopt_own_turn(rt, rt.snap.held_wake, now_ms);
    Status os = open_go_on(rt, rt.snap.held_wake, now_ms);
    if (os.message() == kPromptLineTooLarge || os.message() == kSessionRecordTooLarge) {
        rt.snap.held_wake.clear();
        rt.snap.wake_pending = false;
        (void)persist_session(rt.snap);
        return Status::ok();
    }
    return os;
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

Status DriverSessionManager::set_known_accounts(const std::map<std::string, std::string>& accounts) {
    (void)usage_book_.set_known_accounts(accounts);
    return usage_book_.flush();
}

// The account's usage book (usage_book.h): a driver event as v1 counted it for the session's harness (feed_usage).
void DriverSessionManager::record_usage(Runtime& rt, const proto::DriverMessage& msg, std::uint64_t now_ms) {
    const auto& c = rt.snap.config;
    feed_usage(usage_book_, c.harness, rt.snap.global_id, c.account, !c.api_billed, msg, now_ms);
}

// One driver event: the session manager's handling of it, then one commit of what it changed in the usage book.
Status DriverSessionManager::apply_driver_message(Runtime& rt, const proto::DriverMessage& msg,
                                                  std::uint64_t now_ms,
                                                  const SessionSnapshot::QueuedPrompt* retry_prompt) {
    Status s = apply_driver_message_unflushed(rt, msg, now_ms, retry_prompt);
    (void)usage_book_.flush();
    return s;
}

std::vector<std::string> DriverSessionManager::clear_account_credits(std::string_view account,
                                                                     std::uint64_t now_ms, Status* status_out,
                                                                     std::string_view answered) {
    std::vector<std::string> woke;
    if (status_out) *status_out = Status::ok();
    if (account.empty()) return woke;
    // Row 3.8, DRV-3: the account's book entry and every held session's release commit in one transaction (as v1
    // flushes one batch), and only then is any of them woken. A refused or failed commit leaves the book, the sessions
    // and memory as they were, wakes no one and is reported in status_out (a failed one is a fail-stop).
    const std::string book_key(account);
    const bool booked = store_.get(std::string(CreditsBook::kKind), book_key).has_value();
    struct Held {
        Runtime* rt;
        SessionCredits credits;
        bool driver_down;
        SessionSnapshot::Limit limit;
    };
    std::vector<Held> held;
    for (auto& [sid, sib] : sessions_) {
        if (sib.snap.config.account != account) continue;
        // A wait the provider stated to a session is that one's, until its time or its own answer (v1 Credits::available).
        if (sib.snap.credits.out() || (sid == answered && sib.snap.credits.wait_until() != 0)) {
            held.push_back(Held{&sib, sib.snap.credits, sib.snap.driver_down, sib.snap.limit});
        }
    }
    if (!booked && held.empty()) return woke;
    for (const Held& h : held) {
        if (h.rt->snap.config.session_id == answered) h.rt->snap.credits.answered();
        else h.rt->snap.credits.available();
        if (!h.rt->snap.sign_in_held) h.rt->snap.driver_down = false;
        if (!h.rt->snap.limit.of_model) (void)release_limit(h.rt->snap);
    }
    std::vector<const SessionSnapshot*> changed;
    for (const Held& h : held) changed.push_back(&h.rt->snap);
    Status cs = records_.commit(changed, [&](store::Transaction& tx) {
        return booked ? CreditsBook::stage_back(tx, book_key) : Status::ok();
    });
    if (!cs.is_ok()) {
        for (const Held& h : held) {
            h.rt->snap.credits = h.credits;
            h.rt->snap.driver_down = h.driver_down;
            h.rt->snap.limit = h.limit;
        }
        if (status_out) *status_out = std::move(cs);
        return woke;
    }
    std::vector<std::string> wake_ids;
    for (const Held& h : held) {
        const SessionSnapshot& s = h.rt->snap;
        if (s.wake_pending && s.open_turn == 0 && !s.driver_down && !s.sign_in_held) {
            wake_ids.push_back(s.config.session_id);
        }
    }
    // What a limit cut goes on: the request itself.
    for (const Held& h : held) {
        if (h.limit.waits != SessionSnapshot::Limit::Waits::Left || h.rt->snap.limit.waits == h.limit.waits) continue;
        start_what_waits(*h.rt);    // tried again by the polls when it cannot go now
        const Status ds = drain_queue_internal(*h.rt, now_ms);
        if (h.rt->snap.open_turn != 0) woke.push_back(h.rt->snap.config.session_id);
        if (!ds.is_ok() && store_.failed()) {
            if (status_out) *status_out = ds;
            return woke;
        }
    }
    for (const auto& sid : wake_ids) {
        Status ws = send_automated_wake(sid, "Automated wake: account credits restored.", now_ms);
        if (ws.is_ok()) {
            woke.push_back(sid);
        } else if (store_.failed()) {
            if (status_out) *status_out = std::move(ws);
            return woke;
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
    // Failed starts counted before the login landed hold nothing after it (v1 signedIn: failed_ = 0).
    rt.snap.starts_held = false;
    rt.snap.failed_starts = 0;
    const bool credit_held = rt.snap.credits.holds(now_ms);  // out with no reset ahead holds nothing (credits.h)
    // v1's sign-in lifts the supervisor's whole hold, the credits hold with it (Supervisor::signedIn clears held_,
    // creditsHold_ and signInHeld_, supervisor.cpp:961-971): the driver is no longer down. Out of credits, what may
    // go is then the credits gates' to say (drain_queue_internal: the person's prompt goes, others wait).
    rt.snap.driver_down = false;
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) return ps;

    if (credit_held && rt.snap.open_turn == 0) return drain_queue_internal(rt, now_ms);
    if (rt.snap.open_turn == 0 && !rt.snap.await_person && stop_rule::opensByItself(rt.snap.stopped_by_person)) {
        // The drain keeps the queue's order while a fresh Codex driver starts (open_turn_internal would put the oldest
        // prompt behind the rest).
        if (!rt.snap.queue.empty()) return drain_queue_internal(rt, now_ms);
        if (rt.snap.wake_pending) {
            return open_go_on(rt, std::string(kSignInResumes), now_ms);
        }
        return go_on_if_due(rt, now_ms);
    }
    return Status::ok();
}

std::vector<std::string> DriverSessionManager::clear_account_sign_in_hold(std::string_view account,
                                                                          std::uint64_t now_ms) {
    std::vector<std::string> resumed;
    if (account.empty()) return resumed;
    signed_out_.erase(std::string(account));
    std::vector<std::string> matching;
    for (const auto& [sid, rt] : sessions_) {
        if (rt.snap.config.account == account) matching.push_back(sid);
    }
    for (const auto& sid : matching) {
        Runtime& rt = sessions_.at(sid);
        const std::uint64_t before = rt.snap.next_turn;
        const bool was_held = rt.snap.sign_in_held;
        if (!session_is_live(sid)) {  // a closed tab: its hold is over, and nothing of it runs
            if (was_held) {
                rt.snap.sign_in_held = false;
                (void)persist_session(rt.snap);
            }
            continue;
        }
        if (was_held) {
            (void)resume_after_sign_in(sid, now_ms);
        } else if (rt.snap.open_turn == 0) {
            // A session on the account whose own driver never refused: the mail and wake it kept go now, one turn. One
            // held after its failed starts is let go too (v1 Drivers::signedIn asks held(), drivers.cpp:1678-1688), and
            // one whose start was refused, for want of this login it may be.
            // (Out of credits, the drain and the bus still hold back all but the person's prompt.)
            if (rt.snap.starts_held || (rt.start_refused && !rt.proc)) {
                rt.start_refused = false;
                rt.snap.starts_held = false;
                rt.snap.failed_starts = 0;
                rt.snap.driver_down = false;
                (void)persist_session(rt.snap);
            }
            (void)drain_queue_internal(rt, now_ms);
            if (rt.snap.open_turn == 0 && rt.snap.wake_pending && rt.snap.queue.empty()) {
                (void)send_automated_wake(sid, std::string(kSignInResumes), now_ms);
            }
        }
        // Released: its own hold lifted (its turn may open only once the refused driver is reaped), or a turn opened.
        if (was_held || rt.snap.next_turn != before) resumed.push_back(sid);
    }
    return resumed;
}

// A turn of the person's that opens takes the owed wakes with it. The limit's own wake and a driver's wake owed while
// the AI was at rest go no more (v1 Supervisor::prompt drops the limit's "go on" when the person prompts,
// supervisor.cpp:933-938; writeNext settles a held wake when any turn is written, :2441-2444); while the credits hold,
// so do the wakes kept in the queue for the reset.
void DriverSessionManager::settle_held_wakes(Runtime& rt, std::uint64_t now_ms) {
    bool changed = std::exchange(rt.snap.wake_pending, false);
    if (rt.snap.credits.holds(now_ms)) {
        const std::size_t before = rt.snap.queue.size();
        rt.snap.queue.erase(std::remove_if(rt.snap.queue.begin(), rt.snap.queue.end(),
                                           [](const SessionSnapshot::QueuedPrompt& q) { return q.is_wake; }),
                            rt.snap.queue.end());
        changed = changed || before != rt.snap.queue.size();
    }
    if (changed) (void)persist_session(rt.snap);
}

Status DriverSessionManager::mark_turn_answered(Runtime& rt, std::uint64_t now_ms, bool force, bool release_account) {
    if (!force && rt.snap.turn_answered && rt.delivery_only_answer_turn != rt.snap.open_turn &&
        !rt.snap.credits.out() && rt.snap.credits.wait_until() == 0) {
        return Status::ok();
    }
    // An earlier line in this batch may just have unlocked the first write. Keep
    // the output and account effects, but it cannot confirm that frame's delivery.
    // An uncorrelated child roster report can release credits, but only
    // current-turn output can confirm a turn with a recorded write intent.
    if (!rt.read_predates_prompt() &&
        (rt.snap.open_turn == 0 || rt.snap.deferred_write_turn != rt.snap.open_turn)) rt.snap.turn_answered = true;
    rt.delivery_only_answer_turn = 0;
    // Output never lifts a hold for a login (audit fable M17 / drivers L10): only the login landing does
    // (clear_account_sign_in_hold), or a whole turn answered by a driver started after the refusal (login_proved_by).
    const std::string& account = rt.snap.config.account;
    if (!account.empty()) (void)usage_book_.answered(account); // v1 Hub::reportAnswered
    refused_ms_.erase(account);
    if (!release_account) {
        rt.snap.credits.answered();  // committed by the caller, with the turn's end
        return Status::ok();
    }
    Status released = Status::ok();
    if (!account.empty()) {
        // This session is one of the account's: its own out goes in the same commit as its siblings'.
        (void)clear_account_credits(account, now_ms, &released, rt.snap.config.session_id);
    } else if (rt.snap.credits.out() || rt.snap.credits.wait_until() != 0) {
        const SessionCredits held = rt.snap.credits;
        rt.snap.credits.answered();
        released = persist_session(rt.snap);
        if (!released.is_ok()) rt.snap.credits = held;
    }
    // A refused release leaves the account held, as stored, and this reply goes on; only a failed commit stops it.
    return store_.failed() ? released : Status::ok();
}

void DriverSessionManager::seal_growing_internal(Runtime& rt, bool cut) {
    if (!cut) flush_turn_redactor(rt);
    seal_reply(rt.snap, cut);
    std::vector<proto::DriverMessage> unused;
    (void)rt.adapter->seal_text_block(rt.snap.open_turn, unused);
}

namespace {

// What the driver said of its own, for what friends read of it (SessionSnapshot::heard, tool).
void note_heard(SessionSnapshot& snap, const proto::DriverMessage& msg) {
    const auto* text = std::get_if<proto::Text>(&msg);
    const bool ended = std::holds_alternative<proto::Done>(msg) || std::holds_alternative<proto::Error>(msg);
    if ((text != nullptr && !text->delta.empty()) || ended) snap.tool.clear();
    if ((text != nullptr && !text->delta.empty()) || ended || std::holds_alternative<proto::Tool>(msg) ||
        std::holds_alternative<proto::ChildAgents>(msg) || std::holds_alternative<proto::BusQuery>(msg) ||
        std::holds_alternative<proto::BusSend>(msg)) {
        ++snap.heard;
    }
}

} // namespace

Status DriverSessionManager::count_children(Runtime& rt, const proto::ChildAgents& ca, bool wake, std::uint64_t now_ms) {
    const std::uint32_t prev_count = rt.snap.child_count;
    const bool cancelled = rt.snap.stopped_children;
    rt.snap.child_count = ca.count;
    // Done and the last child report are independent. A sibling prompt can
    // lift the session stop before either one arrives.
    if (ca.count == 0) {
        rt.snap.stopped_children = false;
        if (rt.snap.open_turn == 0) rt.stop_deadline_next_turn = 0;
    } else if (prev_count == 0) {
        rt.snap.stopped_children = rt.snap.stopped_by_person ||
                                   (rt.snap.open_turn != 0 && rt.snap.stopped_open_turn == rt.snap.open_turn);
        // A child can first appear after Done retired the parent's deadline.
        if (rt.snap.open_turn == 0 && rt.snap.stopped_by_person) arm_stop_deadline(rt);
    }
    // A later turn can start fresh work before the cancelled children report zero.
    // Claude can also prove that every previous task ID was replaced at once.
    else if ((ca.count > prev_count || ca.replaced_group) && rt.snap.open_turn != 0 &&
             !rt.snap.stopped_by_person && rt.snap.stopped_open_turn != rt.snap.open_turn)
        rt.snap.stopped_children = false;
    rt.snap.child_labels = ca.labels;
    rt.snap.child_models = ca.models;
    rt.snap.child_efforts = ca.efforts;
    rt.snap.child_programs = ca.programs;
    if ((prev_count == 0) != (ca.count == 0) || cancelled != rt.snap.stopped_children) {
        if (Status ps = persist_session(rt.snap); !ps.is_ok()) return ps;
    }
    if (rt.snap.open_turn != 0 && ca.count > 0 && !rt.snap.turn_errored) {
        if (Status ms = mark_turn_answered(rt, now_ms); !ms.is_ok()) return ms;
    }
    if (wake && !cancelled && rt.snap.open_turn == 0) {
        // The driver's wake, said with its count (v1's drivers write `wake` here: drivers/claude/src/driver.ts
        // 1716-1730, drivers/rpc/nexus_rpc/driver.py 2199-2207), with v1's words for it when there is no summary.
        if (faults_.strand_child_wake) {
            rt.snap.wake_pending = true;
            return Status::ok();
        }
        return take_driver_wake(rt, std::string(kChildrenFinishedWake), now_ms);
    }
    return Status::ok();
}

Status DriverSessionManager::apply_driver_message_unflushed(Runtime& rt, const proto::DriverMessage& msg,
                                                            std::uint64_t now_ms,
                                                            const SessionSnapshot::QueuedPrompt* retry_prompt) {
    ++rt.snap.revision;
    note_heard(rt.snap, msg);
    const auto* tx = std::get_if<proto::Text>(&msg);
    const auto* tl = std::get_if<proto::Tool>(&msg);
    const auto turn = rt.snap.open_turn;
    const bool speaks_for_turn = (tx && tx->turn == turn && !tx->delta.empty()) || (tl && tl->turn == turn);
    const bool first_marked_answer = turn != 0 && rt.snap.deferred_write_turn == turn &&
                                     !rt.snap.turn_answered && !rt.snap.turn_errored &&
                                     speaks_for_turn && !rt.read_predates_prompt();
    if (first_marked_answer) {
        rt.snap.turn_answered = true;
        // The first visible output and its delivery evidence share the read's
        // checkpoint. A native tool signal has no transcript entry of its own.
        if (!tl || !tl->delivery_evidence_only) {
            rt.answer_checkpoint_owed = turn;
        } else if (Status saved = persist_session(rt.snap); !saved.is_ok()) {
            if (store_.failed()) {
                rt.snap.turn_answered = false;
                return saved;
            }
            // Retry a refused answer separately. A transcript checkpoint must
            // still fail closed, but an unconfirmed mark must not block Done.
            rt.answer_checkpoint_owed = turn;
        }
    }
    if (tl && tl->delivery_evidence_only) {
        if (first_marked_answer) rt.delivery_only_answer_turn = turn;
        return Status::ok();
    }
    // Both notice confirmation and credit release can commit the session.
    // Stage this event's output before either can acknowledge the answer.
    // The driver speaks of the turn that carried the notice of ended work: the AI has it. So it has a summary and nexus's own
    // note, unless all that is said of the turn is that it failed: then the AI may have had nothing, and they go again.
    // Nothing said before that turn's prompt was written is an answer to it: Claude's own turn is ending.
    const auto confirm_ended = [&](std::uint64_t said, bool failed = false) -> Status {
        const bool told = said != 0 && said == rt.snap.told_turn && !failed;
        if (!said || (said != rt.snap.ended.turn && !told) || rt.read_predates_prompt() || !rt.unsent_prompt.empty()) return Status::ok();
        const EndedWorkNotice before = rt.snap.ended;
        const std::string note = rt.snap.note_owed, summary = rt.snap.summary_text;
        const bool owed = rt.snap.summary_owed, summary_carried = rt.snap.summary_carried;
        const auto carried = rt.snap.note_carried, told_turn = rt.snap.told_turn;
        if (said == rt.snap.ended.turn) rt.snap.ended.confirm(rt.snap.next_turn);
        if (told) {
            rt.snap.note_owed.erase(0, rt.snap.note_carried);   // one said later is owed still
            if (std::exchange(rt.snap.summary_carried, false)) {    // one that was too large for the line is owed still
                rt.snap.summary_owed = false;
                rt.snap.summary_text.clear();
            }
            rt.snap.note_carried = rt.snap.told_turn = 0;
        }
        // The first marked answer already owes a checkpoint at the end of this read.
        if (first_marked_answer) return Status::ok();
        if (Status ps = persist_session(rt.snap); !ps.is_ok()) {
            // A recoverable refusal leaves the notice owed without dropping the rest of the read.
            rt.snap.ended = before;
            rt.snap.note_owed = note;
            rt.snap.summary_text = summary;
            rt.snap.summary_owed = owed;
            rt.snap.summary_carried = summary_carried;
            rt.snap.note_carried = carried;
            rt.snap.told_turn = told_turn;
            if (store_.failed()) return ps;
        }
        return Status::ok();
    };
    if (const auto* done = std::get_if<proto::Done>(&msg)) {
        if (Status ps = confirm_ended(done->turn, done->outcome == proto::Outcome::Error); !ps.is_ok()) return ps;
    } else if (const auto* settled = std::get_if<proto::Settled>(&msg)) {
        if (Status ps = confirm_ended(settled->turn); !ps.is_ok()) return ps;
    }
    if (const auto* h = std::get_if<proto::Hello>(&msg)) {
        rt.snap.features = h->features;
        // A driver ready with prompts queued and no turn open (an earlier open failed): one try now.
        // drain_queue_internal applies the holds and credit gates for the queue's oldest prompt.
        return drain_queue_internal(rt, now_ms);
    }
    if (const auto* said = std::get_if<proto::Goal>(&msg)) return goal_reported(rt, *said);
    if (const auto* named = std::get_if<proto::HarnessName>(&msg)) {
        if (!sync::note_harness_session_name(store_, rt.snap.config.session_id, scrub_text(named->text)).is_ok()) {
            std::fprintf(stderr, "nexus drivers[%s]: could not keep the harness session name\n",
                         rt.snap.config.session_id.c_str());
        }
        return Status::ok();
    }
    if (tx) {
        if (rt.snap.open_turn == 0 || tx->turn != rt.snap.open_turn) return Status::ok();
        if (!rt.turn_redactor) rt.turn_redactor = make_turn_redactor();
        const std::string scrubbed = rt.turn_redactor->feed(tx->delta);
        append_redacted_text(rt, scrubbed);
        if (Status ps = confirm_ended(tx->turn); !ps.is_ok()) return ps;
        if (!tx->delta.empty() && !rt.snap.turn_errored) {
            if (Status ms = mark_turn_answered(rt, now_ms, first_marked_answer); !ms.is_ok()) return ms;
        }
        return Status::ok();
    }
    if (const auto* end = std::get_if<proto::TextEnd>(&msg)) {
        if (rt.snap.open_turn == 0 || end->turn != rt.snap.open_turn) return Status::ok();
        const bool had_tail = !rt.snap.growing_text.empty() || rt.snap.growing_continuing;
        seal_growing_internal(rt);
        const auto& transcript = rt.snap.transcript;
        if (had_tail || transcript.same() != transcript.size()) rt.output_checkpoint_before = transcript.stored_as();
        return Status::ok();
    }
    if (tl) {
        if (rt.snap.open_turn == 0 || tl->turn != rt.snap.open_turn) return Status::ok();
        if (harness_queues(rt.snap.config.harness) &&
            (rt.adapter->has_active_mcp_call() || tl->name.rfind("mcp_", 0) == 0 ||
             tl->name.rfind("nexus_", 0) == 0)) {
            rt.snap.mcp_wait_active = true;
            rt.snap.mcp_wait_tool = scrub_text(tl->name);
        }
        // Redacted whole, then cut to v1's 200 units each, so a cut never hides a secret from the redactor.
        // One line for the tool, below what the AI had said (v1 src/server/supervisor.cpp:1530). v1's rpc drivers
        // write no tool lines, so only Claude's (and a Mock driver's) are shown.
        const Harness h = rt.snap.config.harness;
        if (h == Harness::Claude || h == Harness::Mock) {
            // Friends read its name too; Grok's and Antigravity's is a title the model wrote, which may hold anything.
            rt.snap.tool = scrub_text(tl->name);
            rt.snap.tool_at_ms = now_ms;
            seal_growing_internal(rt, false);
            rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
                SessionSnapshot::TranscriptItem::Kind::Tool, rt.snap.open_turn, 
                tool_entry_line(cut_units(scrub_text(tl->name), 200), cut_units(scrub_text(tl->summary), 200)),
                rt.snap.open_turn_is_peer});
            rt.output_checkpoint_before = rt.snap.transcript.stored_as();
        }
        if (Status ps = confirm_ended(tl->turn); !ps.is_ok()) return ps;
        if (!rt.snap.turn_errored) {
            if (Status ms = mark_turn_answered(rt, now_ms, first_marked_answer); !ms.is_ok()) return ms;
        }
        return Status::ok();
    }
    if (const auto* cp = std::get_if<proto::Compaction>(&msg)) {
        // v1 src/server/supervisor.cpp:1459: the start shows "Compacting..." (in memory), an end that is ok leaves one
        // entry below what the AI had said, and a failed end shows nothing.
        if (cp->start) {
            rt.snap.compacting = true;
            return Status::ok();
        }
        rt.snap.compacting = false;
        if (!cp->ok) {
            log_line("nexus drivers[" + rt.snap.config.session_id +
                     "]: the harness reported a compaction that failed; nothing is shown");
            return Status::ok();
        }
        seal_growing_internal(rt, false);
        SessionSnapshot::TranscriptItem done{SessionSnapshot::TranscriptItem::Kind::Notice, rt.snap.open_turn, "Context compacted."};
        done.compaction = true;
        rt.snap.transcript.push_back(std::move(done));
        rt.output_checkpoint_before = rt.snap.transcript.stored_as();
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
        rt.snap.vendor_session_dir = session_working_dir(rt.snap.config);
        rt.resuming = false;
        arm_claude_title(rt);
        if (rt.snap.config.harness == Harness::Antigravity && rt.snap.config.include_project_tools) {
            write_antigravity_seat_mcp_config(rt);
        }
        return persist_session(rt.snap);
    }
    if (const auto* ca = std::get_if<proto::ChildAgents>(&msg)) {
        // Strictly separate from open_turn: child_count can be > 0 while open_turn == 0!
        const bool batch = rt.batch != nullptr;
        const std::uint32_t own_before = batch ? rt.batch->own.count : rt.snap.child_count;
        const bool wake = ca->wake_required && own_before > 0 && ca->count == 0;
        if (!batch) return count_children(rt, *ca, wake, now_ms);
        rt.batch->own = *ca;
        // A native child may be the only one that can free a slot for the queue (v1 driver.py child_agents).
        rt.batch->runner.set_native_running(ca->count);
        rt.batch->changed = false;
        return count_children(rt, rt.batch->together(), wake, now_ms);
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
        // A quota row is a reading, recorded and nothing more: it never makes the AI out of credits (only a turn's
        // usage limit does) and never brings the credits back (v1 supervisor.cpp:1299-1306), a Codex snapshot read in
        // the turn included. Only v1's own usage lookup decides on a whole snapshot (Hub::usageLooked,
        // hub.cpp:4044-4062); v2 has none yet.
        record_usage(rt, msg, now_ms);
        return Status::ok();
    }
    if (const auto* us = std::get_if<proto::Usage>(&msg)) {
        update_meter_from_usage(rt, *us, std::nullopt);
        record_usage(rt, msg, now_ms);
        return Status::ok();
    }
    if (const auto* mu = std::get_if<proto::MeterUpdate>(&msg)) {
        if (!rt.snap.meter.has_value()) rt.snap.meter = SessionMeter{};
        if (mu->usage) update_meter_from_usage(rt, *mu->usage, mu->cost_usd);
        if (mu->context_used) rt.snap.meter->context_used = mu->context_used;
        if (mu->context_window) rt.snap.meter->context_window = mu->context_window;
        if (mu->cost_usd) rt.snap.meter->cost_usd = mu->cost_usd;
        record_usage(rt, msg, now_ms);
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
        const proto::Error said = refusal_as_read(rt, *er);
        er = &said;
        // Codex without nexus's tools: the turn fails, what it was asked goes to a fresh driver, and this one is ended.
        const bool no_tools = rt.adapter->tools_failed();
        if (!er->turn && rt.snap.open_turn != 0 && !rt.adapter->account_check_failed() && !no_tools) {
            // Row 2.10, as v1 (src/server/supervisor.cpp:1371-1373): an error that names no turn is the driver's
            // notice, never the open turn's end; only an error naming the open turn fails it. A missing login is still
            // the account's: held for sign-in. A failed account check is not a notice: while the prompt waits for
            // the setting begun_turn is 0, so the check's Error names no turn, yet with a turn open it is that
            // turn's failure — below the unanswered setting goes back and the driver ends.
            if (er->code == proto::ErrorCode::NoCredential) {
                hold_for_sign_in(rt, 0, now_ms);
            } else if (er->code == proto::ErrorCode::UsageLimit && !turn_stopping(rt)) {
                // The account is out, whoever's call said so (v1's `current`, :1360, 1416-1424); the open turn goes on.
                if (!rt.snap.config.account.empty()) {
                    (void)usage_book_.limit_reached(rt.snap.config.account, !rt.snap.config.api_billed, now_ms);
                }
                note_refused(rt, *er, now_ms);
                rt.snap.credits.limit_reported(er->resets_at, rt.snap.config.account);
                rt.snap.credits.exhausted();
                if (er->resets_at && CreditsBook::takes(rt.snap.config.account, *er->resets_at)) {
                    if (Status bs = CreditsBook::record_out(store_, rt.snap.config.account, *er->resets_at);
                        !bs.is_ok() && store_.failed()) {
                        return bs;  // fail-stop
                    }
                }
            } else if (er->code == proto::ErrorCode::RateLimit && !turn_stopping(rt)) {
                rt.snap.credits.throttled(er->resets_at);
            }
            if (!er->cause.empty()) {
                rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
                    SessionSnapshot::TranscriptItem::Kind::Notice, rt.snap.open_turn, scrub_text(er->cause)});
            }
            return persist_session(rt.snap);
        }
        // Row 3.8, DRV-4: the turn's end is applied to memory, committed, and kept only if the commit succeeded; a
        // failed commit leaves the turn open in memory, as the store has it, and the poll reports the failure.
        flush_turn_redactor(rt);
        TurnEndUndo undo(rt.snap, *rt.adapter);
        const auto take = rt.take;
        std::optional<std::uint64_t> book_out;  // the account's book entry, committed with the session (as v1's batch)
        const auto failed_turn = rt.snap.open_turn;
        // A limit that ends a turn the person stopped is that stop's end and no more: it marks nothing and owes no "go on"
        // (v1 supervisor.cpp:1416, phase_ != Phase::Stopping).
        // The empty Enter's stop is one too (take_queue.cpp); what it gives back is give_back_steers' to say, below.
        const bool stopped_turn = turn_stopping(rt);
        // Told but never answered is never confirmed: whatever fails the turn puts it back, not only the setting's
        // own 45 s limit (session_settings.cpp). Asked is cleared on the first revert, so this never reverts twice.
        if (failed_turn != 0) refuse_unanswered_acp_settings(rt, "the turn failed before the session answered");
        // A failed billing check while the prompt still waited for a setting never began the turn: the teardown
        // below zeroes the turn the requeue needs, so hand the unbegun turn's prompt back with the error, as
        // end_unbegun_acp_turn does (it goes to the FRONT of the queue, exactly once). A begun turn is untouched.
        // A copy: nothing is exchanged out, so a failed commit's undo leaves the whole state as it was. Once the
        // commit below has succeeded the held originals are cleared, or reset_dead_driver would queue the same
        // mail again beside the copy (give_back_unsent_peer).
        std::optional<SessionSnapshot::QueuedPrompt> unbegun_retry;
        if (failed_turn != 0 && retry_prompt == nullptr && !stopped_turn && (rt.adapter->account_check_failed() || no_tools) &&
            !rt.unsent_prompt.empty()) {
            if (!rt.unsent_peer_text.empty()) {
                unbegun_retry = SessionSnapshot::QueuedPrompt{rt.unsent_peer_text, true, false, true};
                unbegun_retry->give = rt.unsent_peer_give;
                unbegun_retry->replay_order = rt.unsent_peer_replay_order;
            } else if (rt.snap.deferred_bus_prompt) {
                unbegun_retry = rt.snap.deferred_bus_prompt;
            } else if (rt.snap.deferred_person_prompt) {
                unbegun_retry = rt.snap.deferred_person_prompt;
            }
        }
        const SessionSnapshot::QueuedPrompt* const retry_or_unbegun =
            retry_prompt != nullptr ? retry_prompt : (unbegun_retry ? &*unbegun_retry : nullptr);
        // The turn is over, as at a Done: its driver's end is no failed start (v1 close, supervisor.cpp:2165). One that came
        // up without its tools never started right, and is not started for ever.
        if (failed_turn != 0 && !no_tools) {
            rt.finished_since_start = true;
            rt.snap.failed_starts = 0;
        }
        rt.snap.turn_errored = true;
        rt.snap.turn_answered = false;
        // The account still needs attention after a stop, but a sibling lifting
        // that stop must not make the failed turn eligible to continue.
        const auto resume_turn = stopped_turn ? 0 : failed_turn;
        bool renewing = false;  // the turn is cut and goes on by itself: no failure the person is shown
        if (er->code == proto::ErrorCode::NoCredential) {
            renewing = hold_for_renewal(rt, resume_turn, now_ms) || ask_login_reach(rt, *er, resume_turn, now_ms);
            if (!renewing) hold_for_sign_in(rt, resume_turn, now_ms);
        } else if (er->code == proto::ErrorCode::Unreachable) {
            // A harness that answered its session's request so has no session: the next turn starts a fresh one.
            if (er->ambiguous) rt.refused_login = rt.proc != nullptr;
            (void)login_cut(rt, resume_turn, now_ms, true);
        } else if (er->code == proto::ErrorCode::UsageLimit && !stopped_turn) {
            if (failed_turn != 0) {
                rt.snap.last_turn_errored = true;
                rt.snap.last_error_code = "usage-limit";
                rt.snap.last_error_message = "Provider usage limit reached.";
            }
            // Out of credits, fallback credits or not (they answer only the admin start's 0% check). With a reset time
            // ahead the start is held (driver_down, v1 held_): what waits goes at the reset, or behind the person's
            // next prompt, which is never refused for credits. With no reset time nothing is held: a prompt or a
            // wake is the check (v1 Supervisor::rotationExhausted, supervisor.cpp:527-554; credits.h:15-18).
            // The limit's own wake ("go on" at the reset) is owed only when there is a reset ahead to wake at (v1
            // rotationExhausted arms limitWake_ only with futureReset, supervisor.cpp:549-552): with none, or with
            // fallback credits as before, nothing is left pending that no reset would ever send.
            if (!rt.snap.config.account.empty()) {
                (void)usage_book_.limit_reached(rt.snap.config.account, !rt.snap.config.api_billed,
                                                now_ms); // v1 drivers.cpp:3382
            }
            note_refused(rt, *er, now_ms);
            rt.snap.credits.limit_reported(er->resets_at, rt.snap.config.account);
            rt.snap.credits.exhausted();
            if (er->resets_at && CreditsBook::takes(rt.snap.config.account, *er->resets_at)) {
                book_out = *er->resets_at;
            }
            if (rt.snap.credits.held_out(now_ms != 0 ? now_ms : last_now_ms_)) {
                rt.snap.driver_down = true;
                // The go-on is for the work the limit cut: only a limit that came in an open turn owes it (v1
                // limitInterrupted_, set only while Working, supervisor.cpp:1408-1414), once per reset time.
                if (failed_turn != 0 && rt.snap.credits.reset_at() > rt.snap.credits.last_woke_reset_at()) {
                    rt.snap.wake_pending = true;
                }
            }
        } else if (er->code == proto::ErrorCode::RateLimit && !stopped_turn) {
            rt.snap.credits.throttled(er->resets_at);
            if (failed_turn != 0) {
                rt.snap.last_turn_errored = true;
                rt.snap.last_error_code = "rate-limit";
                rt.snap.last_error_message = "Provider rate limit reached.";
            }
        }
        seal_growing_internal(rt, false);
        rt.adapter->withdraw_untaken_steers();      // while the adapter still knows which are on their way
        rt.adapter->set_turn_active(false);
        clear_compaction(rt, "its turn ended");
        rt.snap.open_turn = 0;
        const auto opening_give = std::exchange(rt.snap.opening_give, 0);
        rt.last_errored_turn = failed_turn;
        rt.snap.open_turn_is_peer = false;
        rt.snap.open_turn_is_wake = false;
        rt.snap.turn_errored = false;
        rt.snap.turn_answered = false;
        rt.snap.growing_continuing = false;
        // Row 2.10: what the failed turn held and the harness never took in goes back (give_back.h), not lost.
        (void)give_back_steers(rt.snap, failed_turn != 0 && rt.discard_steers_for_turn == failed_turn,
                               rt.adapter->take_untaken_steers(), std::move(rt.snap.pending_steers),
                               harness_holds_goals(rt.snap.config.harness));
        if (retry_or_unbegun) rt.snap.queue.push_front(*retry_or_unbegun);
        const bool model_limit = er->code == proto::ErrorCode::ModelLimit;
        if (!retry_prompt && !stopped_turn && (er->code == proto::ErrorCode::UsageLimit || (model_limit && failed_turn != 0))) {
            hold_at_limit(rt, model_limit, failed_turn, opening_give);
        } else if (failed_turn != 0) {
            rt.snap.limit = {};
        }
        if (no_tools && !stopped_turn) {
            if (failed_turn != 0 && !retry_or_unbegun) put_back_request(rt, failed_turn, opening_give);
            put_back_goal(rt, failed_turn);
        }
        rt.snap.turn_gives.clear();
        rt.snap.unwritten_turn_gives.clear();
        settle_ended_turn(rt);
        rt.snap.pending_steers.clear();
        rt.snap.in_flight_steers.clear();
        rt.snap.untaken_steers.clear();
        rt.snap.mcp_wait_active = false;
        rt.snap.mcp_wait_nonce.clear();
        rt.snap.mcp_wait_tool.clear();
        rt.snap.return_carried = false; // Turn did not confirm!
        // A harness that answered with an error had the prompt; one that is gone may not have.
        if (!rt.snap.driver_alive) rt.snap.owe_cut_instructions();
        rt.snap.instructions_carried = false;
        if (failed_turn != 0 && !renewing && er->code != proto::ErrorCode::UsageLimit &&
            er->code != proto::ErrorCode::RateLimit) {
            rt.snap.last_turn_errored = true;
            rt.snap.last_error_code = terminal_error_code(er->code);
            rt.snap.last_error_message = scrub_text(er->cause.empty() ? "Driver reported a failed turn." : er->cause);
            constexpr std::size_t max_error_bytes = 512;
            if (rt.snap.last_error_message.size() > max_error_bytes) {
                std::size_t end = max_error_bytes;
                while ((static_cast<unsigned char>(rt.snap.last_error_message[end]) & 0xc0) == 0x80) --end;
                rt.snap.last_error_message.resize(end);
            }
            for (char& c : rt.snap.last_error_message) {
                if (c == '\n' || c == '\r' || c == '\t') c = ' ';
            }
            // A model's limit is said by the switch, or by the red alone.
            if (!rt.snap.limit.request) tell_failure(rt, failed_turn, er->code, report_text(scrub_text(er->cause)), report_text(scrub_text(er->fix)),
                         rt.snap.last_error_message);
        } else if (failed_turn == 0 && failure_words_) {
            // One of no turn, such as a driver that starts without its tools (v1 src/server/supervisor.cpp:1371).
            const std::string cause = report_text(scrub_text(er->cause));
            tell_failure(rt, 0, er->code, cause, report_text(scrub_text(er->fix)), cause);
        }
        // An error of the harness's is owed a recovery (v1 supervisor.cpp:1385-1390, 2148-2154): no limit, which has its
        // own path, no rate limit, which the harness has retried already, no missing login, and no account Google
        // wants verified (v1 supervisor.cpp:1387-1388: shown once, never retried). A turn the person
        // stopped is not told to go on.
        const bool recovers = !retry_or_unbegun && !no_tools && failed_turn != 0 && er->code != proto::ErrorCode::UsageLimit &&
                              er->code != proto::ErrorCode::ModelLimit && er->code != proto::ErrorCode::RateLimit &&
                              er->code != proto::ErrorCode::AccountVerification &&
                              er->code != proto::ErrorCode::NoCredential && er->code != proto::ErrorCode::Unreachable &&
                              mark_go_on(rt, !stopped_turn);
        Status ps = records_.commit(rt.snap, [&](store::Transaction& tx) {
            return book_out ? CreditsBook::stage_out(tx, rt.snap.config.account, *book_out) : Status::ok();
        });
        if (!ps.is_ok()) {
            undo.restore(rt.snap, *rt.adapter);
            rt.take = take;
            return ps;
        }
        if (!rt.snap.stopped_children) rt.stop_deadline_next_turn = 0;
        if (unbegun_retry) {
            // The queue holds the hand-back copy now: drop the held originals, or end_unchecked_driver's
            // reset_dead_driver would queue the same mail again (give_back_unsent_peer).
            rt.unsent_peer_text.clear();
            rt.unsent_peer_give = 0;
            rt.unsent_peer_replay_order = 0;
        }
        if (rt.adapter->take_account_check_failed()) return end_unchecked_driver(rt, *er, failed_turn != 0);
        if (rt.adapter->take_tools_failed()) {
            // A failed start, however far it came: tried again after the recovery's wait, kMaxFailedStarts times in a row.
            const Status ended = fail_codex_boot(rt, er->cause);
            return store_.failed() ? ended : Status::ok();
        }
        if (retry_or_unbegun) return Status::ok();  // the refused model must not cause immediate resubmission
        if (rt.adapter->take_host_spent() && rt.proc && !rt.closing_since_ms) {
            // The harness still runs something for the failed turn: it is ended, as v1 ends its host after a failed
            // turn, and what waits goes to a fresh one (or to none, while the account is out). nexus ended this
            // process itself: its exit owes nothing (host_spent_ended, read at the exit path).
            (void)rt.proc->terminate(true);
            rt.closing_since_ms = now_ms;
            rt.stopped_for_oversized_line = true;
            rt.host_spent_ended = true;
        }
        if (recovers) owe_recovery(rt, !stopped_turn, now_ms != 0 ? now_ms : last_now_ms_);
        if (renewing ||
            (er->code != proto::ErrorCode::NoCredential && (er->code != proto::ErrorCode::RateLimit || stopped_turn))) {
            return drain_queue_internal(rt, now_ms);
        }
        return Status::ok();
    }
    if (const auto* wk = std::get_if<proto::Wake>(&msg)) {
        return take_driver_wake(rt, wk->prompt, now_ms, wk->stopped_child);
    }
    if (const auto* dn = std::get_if<proto::Done>(&msg)) {
        if (rt.snap.open_turn == 0 || dn->turn != rt.snap.open_turn) {
            // The Done of the turn an Error has just ended: the turn is closed, and what it used still counts.
            if (rt.snap.open_turn == 0 && rt.last_errored_turn != 0 && dn->turn == rt.last_errored_turn) {
                rt.last_errored_turn = 0;
                record_usage(rt, msg, now_ms);
            }
            return Status::ok();
        }
        // Row 3.8, DRV-4: the turn's end (closed, answered, RETURNED confirmed, untaken steers requeued) is applied to
        // memory, committed, and kept only if the commit succeeded; a failed commit leaves the turn open in memory, as
        // the store has it, and the poll reports the failure. The account's siblings are released after the commit.
        flush_turn_redactor(rt);
        TurnEndUndo undo(rt.snap, *rt.adapter);
        const auto take = rt.take;
        bool answered = false;
        // A turn finished: this driver's end is no failed start, and the count starts again (v1 supervisor.cpp:2165).
        rt.finished_since_start = true;
        rt.snap.failed_starts = 0;
        if (dn->outcome == proto::Outcome::Error) {
            rt.snap.last_turn_errored = true;
            rt.snap.last_error_code = "driver_turn_failed";
            rt.snap.last_error_message = "Driver reported a failed turn.";
        }
        if (dn->usage || dn->session_cost_usd) {
            update_meter_from_usage(rt, dn->usage.value_or(proto::Usage{}), dn->session_cost_usd);
        }
        // Read before the turn's flags are reset below: an errored turn's Ok done answers nothing and confirms no
        // RETURNED notice.
        const bool turn_errored = rt.snap.turn_errored;
        const bool went_on = !turn_stopping(rt);
        record_usage(rt, msg, now_ms);
        seal_growing_internal(rt, false);
        sync_steer_tracking(rt);
        rt.adapter->set_turn_active(false);
        rt.snap.instructions_carried = false;
        clear_compaction(rt, "its turn ended");
        rt.snap.open_turn = 0;
        rt.snap.opening_give = 0;
        rt.snap.open_turn_is_peer = false;
        rt.snap.open_turn_is_wake = false;
        rt.snap.turn_errored = false;
        rt.snap.turn_answered = false;
        rt.snap.growing_continuing = false;
        std::deque<SessionSnapshot::PendingSteer> unwritten = std::move(rt.snap.pending_steers);
        rt.snap.pending_steers.clear();
        rt.snap.in_flight_steers.clear();
        rt.snap.untaken_steers.clear();
        rt.snap.mcp_wait_active = false;
        rt.snap.mcp_wait_nonce.clear();
        rt.snap.mcp_wait_tool.clear();
        rt.snap.note_carried = rt.snap.told_turn = 0;
        rt.snap.limit = {};     // the next limit may try every account again (v1 supervisor.cpp:2163)
        if (dn->outcome == proto::Outcome::Ok && !turn_errored) {
            (void)mark_turn_answered(rt, now_ms, true, /*release_account=*/false);  // releases nothing: cannot fail
            answered = true;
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
        std::size_t goals_back = 0;
        // Row 2.10 (give_back.h): what the harness never took in goes back first, as whose words it is. At the end of
        // a turn the person stopped, only another AI's message is kept. Only the stopped turn's own: a fresh prompt
        // may already have arrived while its interrupt was in flight.
        (void)give_back_steers(rt.snap, rt.discard_steers_for_turn == dn->turn, rt.adapter->take_untaken_steers(),
                               std::move(unwritten), harness_holds_goals(rt.snap.config.harness), &goals_back);
        settle_goal_turn(rt, dn->turn, dn->outcome == proto::Outcome::Ok, goals_back);
        rt.snap.turn_gives.clear();
        rt.snap.unwritten_turn_gives.clear();
        settle_ended_turn(rt);
        // Failed with no Error before it (Claude's is_error result): owed a recovery as an Error is.
        const bool recovers = dn->outcome == proto::Outcome::Error && mark_go_on(rt, went_on);
        Status ps = persist_session(rt.snap);
        if (!ps.is_ok()) {
            undo.restore(rt.snap, *rt.adapter);
            rt.take = take;
            return ps;
        }
        if (!rt.snap.stopped_children) rt.stop_deadline_next_turn = 0;
        if (recovers) owe_recovery(rt, went_on, now_ms != 0 ? now_ms : last_now_ms_);
        // Stored: only now are the account's siblings released and woken (DRV-3).
        if (answered && !rt.snap.config.account.empty()) {
            Status released = Status::ok();
            (void)clear_account_credits(rt.snap.config.account, now_ms, &released, rt.snap.config.session_id);
            if (!released.is_ok() && store_.failed()) return released;  // fail-stop
        }

        // A driver started after the refusal answered a turn: the account's login works again (sign_in.cpp).
        if (dn->outcome == proto::Outcome::Ok && !turn_errored) rt.reach.tries = rt.reach.said = 0;
        const bool login_proved = dn->outcome == proto::Outcome::Ok && !turn_errored && login_proved_by(rt, *dn);
        const std::string proved = login_proved ? rt.snap.config.account : std::string();   // the drain may change it
        if (login_proved) signed_out_.erase(proved);
        // Drain next queued prompt (including any steer requeued on timeout or second unacked result).
        Status drained = drain_queue_internal(rt, now_ms);
        if (login_proved) (void)clear_account_sign_in_hold(proved, now_ms);
        arm_claude_title(rt);
        return drained;
    }
    return Status::ok();
}

Status DriverSessionManager::poll_session(const std::string& session_id, int timeout_ms, std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (Status ps = checkpoint_output(rt); !ps.is_ok()) return ps;
    if (Status polled = poll_driver(rt, session_id, timeout_ms, now_ms); !polled.is_ok()) return polled;
    if (Status bs = poll_grok_batch(rt, now_ms > 0 ? now_ms : last_now_ms_); !bs.is_ok()) return bs;
    return checkpoint_output(rt);
}

bool DriverSessionManager::output_checkpoint_pending(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    return it != sessions_.end() && it->second.output_checkpoint_before.has_value();
}

Status DriverSessionManager::poll_driver(Runtime& rt, const std::string& session_id, int timeout_ms,
                                         std::uint64_t now_ms) {
    if (now_ms > 0) last_now_ms_ = now_ms;
    poll_reaps(now_ms > 0 ? now_ms : last_now_ms_);
    sweep_jobs(last_now_ms_);
    look_at_all_jobs(last_now_ms_);
    if (rt.codex_boot_reaping) {
        (void)reap_failed_codex_boot(rt);
        return Status::ok();
    }
    if (start_after_old_driver(rt, session_id, now_ms)) return Status::ok();
    // The person's account, once no turn is open on the one before: what waited goes on it (session_account.cpp).
    if (rt.snap.next_account && rt.snap.open_turn == 0) {
        if (Status as = apply_next_account(rt, now_ms); !as.is_ok()) return as;
        if (!rt.snap.next_account) return drain_queue_internal(rt, now_ms);
    }
    if (Status ls = retry_login_if_due(rt, now_ms); !ls.is_ok()) return ls;
    if (waits_to_start(rt)) return Status::ok();  // it goes on when what it waits for comes (start_gate.cpp)
    (void)go_on_if_due(rt, now_ms);  // sign_in.cpp: the timed check of the one "go on" a refused login owed
    bool ending = false;
    if (Status cs = run_recovery(rt, now_ms, ending); !cs.is_ok() || ending) return cs;
    if (!rt.proc) {
        // The fresh driver of a restart was ended by something else, and none took its place.
        if (rt.restart) fail_pending_restart(rt.snap.config.ai_name, "the fresh driver did not start");
        if (rt.work_owed) return start_owed_work(rt, session_id, now_ms);
        // What waits with no driver and nothing that says why: a rate limit's wait, say, that has passed since the driver
        // went. The drain asks every hold. A start refused before leaves the session down, so it is not tried here.
        if (!rt.snap.queue.empty() && !rt.snap.driver_down && starts_before_prompt(session_id) && session_is_live(session_id)) {
            return drain_queue_internal(rt, now_ms);
        }
        return Status::ok();
    }

    std::vector<std::string> lines;
    bool eof = false;
    const bool booting = rt.codex_boot != Runtime::CodexBoot::Ready;
    // Explicit start_driver callers have no clock value. Begin the initialize budget at the first poll.
    if (booting && !rt.codex_boot_started_ms) rt.codex_boot_started_ms = now_ms;
    // The turn open as this read begins: an over-limit line in it may end that turn and no other (B1, #2167).
    const std::uint64_t turn_at_read = rt.snap.open_turn;
    rt.deferred_write_at_read = rt.snap.deferred_write_turn;
    Status rs = rt.proc->read_lines(booting || rt.closing_since_ms ? 0 : std::max(0, timeout_ms), lines, eof);
    if (!rs.is_ok()) return rs;
    drain_stderr(rt, session_id);
    note_stderr_hold(rt, now_ms);
    if (rt.conversation_lost) {  // said on its standard error
        lines.clear();
        if (!rt.closing_since_ms) {
            rt.closing_since_ms = now_ms;
            (void)rt.proc->terminate(true);
        }
    }
    // Stopped for an over-limit line: nothing it wrote after is applied, as v1 reads nothing after that line.
    if (rt.stopped_for_oversized_line) lines.clear();

    // Observe closure before applying output: a final Done, Hello or Wake can otherwise send on this handle.
    // Exit can follow an empty nonblocking read, with the last output still in the pipe.
    const ProcessExit ex = rt.proc->poll_exit();
    if ((eof || ex.exited) && !rt.closing_since_ms) rt.closing_since_ms = now_ms;

    bool says_up = false;
    // The answers to the harness's requests go to the process these lines came from, and to no other: a line applied
    // below may end it or start another in its place (row 2.4).
    const ProcessHandle* const read_from = rt.proc.get();
    const std::int64_t read_from_pid = rt.proc->pid();
    const auto same_process = [&]() -> ProcessHandle* {
        return (rt.proc && rt.proc.get() == read_from && rt.proc->pid() == read_from_pid) ? rt.proc.get() : nullptr;
    };
    // A line can end the turn, and the next one start a fresh driver (session_settings.cpp): what the old one wrote after
    // is not the new one's.
    const std::uint64_t reading = rt.driver_number;
    for (const auto& ln : lines) {
        if (!rt.proc) return Status::ok();  // a rejected deferred write ended this driver
        if (rt.restart && !says_up) says_up = line_says_up(rt.snap.config.harness, ln);
        if (rt.codex_boot != Runtime::CodexBoot::Ready) {
            // The open's answer holds Grok's and Antigravity's models, and Muse's list may come before it (model_catalog.cpp).
            if (rt.snap.config.harness != Harness::Codex && catalog_answered(rt, ln, now_ms)) continue;
            Status bs = advance_codex_boot(rt, ln, now_ms);
            if (!bs.is_ok()) return bs;
            if (!rt.proc || rt.codex_boot_reaping) return Status::ok();  // its account was refused: it was ended
            if (rt.driver_number != reading) return Status::ok();
            continue;
        }
        if (rt.muse_model_req != 0) {
            bool taken = false;
            if (Status ms = take_muse_model_answer(rt, ln, now_ms, taken); !ms.is_ok()) return ms;
            if (taken) continue;
        }
        if (resume_refused(rt, ln, false)) {
            // The prompt it was given went nowhere: the driver ends, and the next one begins a new conversation with it.
            lose_conversation(rt);
            if (Status ps = persist_session(rt.snap); !ps.is_ok()) return ps;
            if (!rt.closing_since_ms) rt.closing_since_ms = now_ms;
            (void)rt.proc->terminate(true);
            break;
        }
        {
            // A Grok or Antigravity setting's answer holds the new model's levels (model_catalog.cpp), and
            // settings_answered takes the line: the catalog reads it first (settings x window). The import's
            // refused resume is read before both (settings x import).
            if (catalog_answered(rt, ln, now_ms)) continue;
            bool taken = false;
            if (Status ss = settings_answered(rt, ln, now_ms, taken); !ss.is_ok()) return ss;
            if (taken) continue;
        }
        std::vector<proto::DriverMessage> evs;
        Status fs = rt.adapter->feed_vendor_line(ln, begun_turn(rt), evs, now_ms, rt.read_predates_prompt(),
                                                 rt.snap.stopped_children);
        for (const auto& edit : rt.adapter->take_file_edits())
            if (script_edited_) script_edited_(rt.snap.config.ai_name, edit);
        dispatch_hook_calls(session_id, rt);
        // A previous line can retire the host without releasing its handle. Drain replies without writing to it.
        write_agent_replies(session_id, *rt.adapter, rt.closing_since_ms ? nullptr : same_process(),
                            [this](std::string_view said) { return scrub_text(said); });
        if (!fs.is_ok() && rt.adapter->last_line_fault() != VendorLineFault::None) {
            // Row 2.18: a vendor line that could not be read takes the over-limit line's rule, as v1's Rpc.read
            // fails the turn on it (handle_oversized_lines).
            Status vs = handle_unreadable_line(rt, session_id, ln, rt.adapter->last_line_fault(), turn_at_read, now_ms);
            if (!vs.is_ok()) return vs;
            if (!rt.proc || rt.stopped_for_oversized_line) break;
            continue;
        }
        if (!fs.is_ok()) {
            std::fprintf(stderr, "nexus drivers[%s]: skipped unparseable stdout line: %s\n",
                         session_id.c_str(), fs.message().c_str());
            continue;
        }
        for (const auto& ev : evs) {
            Status as = apply_driver_message(rt, ev, now_ms);
            if (!as.is_ok()) return as;
            if (rt.driver_number != reading) return Status::ok();
        }
        // Its account check failed and it was ended (end_unchecked_driver): nothing it wrote after is read.
        if (!rt.proc || rt.codex_boot_reaping) return Status::ok();
        // The turn's end may have opened the next on a fresh driver (end_refused_driver): what the old one wrote after
        // it, and its exit, are none of the new one's.
        if (rt.proc && !same_process()) return Status::ok();
        if (rt.snap.open_turn != 0) {
            Status ps = push_pending_steers(rt, now_ms);
            if (!ps.is_ok()) return ps;
        }
    }
    if (!rt.proc) return Status::ok();
    // Each poll is a tick of the injected clock for the harness's requests: Muse's approval sweep (row 2.4).
    if (!rt.closing_since_ms && same_process()) {
        rt.adapter->tick_agent_requests(now_ms);
        write_agent_replies(session_id, *rt.adapter, same_process(),
                            [this](std::string_view said) { return scrub_text(said); });
    }
    if (!rt.closing_since_ms && rt.codex_boot != Runtime::CodexBoot::Ready &&
        rt.codex_boot_started_ms && now_ms >= *rt.codex_boot_started_ms &&
        now_ms - *rt.codex_boot_started_ms >= kCodexBootStepTimeoutMs) {
        if (rt.snap.config.harness != Harness::Codex) {
            // v1's words for a call not answered in time (driver.py:1893-1897).
            return fail_codex_boot(rt, "The harness failed to start or returned an invalid or late RPC response (no "
                                       "answer to " + boot_method(rt) +
                                       " within 45 s).");
        }
        return fail_codex_boot(rt, rt.codex_boot == Runtime::CodexBoot::Initialize
            ? "Codex initialize timed out. Restart the driver to retry."
            : rt.codex_boot == Runtime::CodexBoot::ReadAccount
            ? "Codex account check timed out (no answer to account/read). Restart the driver to retry."
            : "Codex thread open timed out. Restart the driver to retry.");
    }
    if (account_check_overdue(rt, now_ms)) return Status::ok();
    {
        std::vector<proto::OversizedLine> over;
        rt.proc->take_oversized_lines(over);
        Status os = handle_oversized_lines(rt, session_id, rt.proc->stdout_line_limit(), over, turn_at_read, now_ms);
        if (!os.is_ok()) return os;
        if (!rt.proc) return Status::ok();
    }
    if (observe_pending_restart(rt, session_id, now_ms, says_up, ex)) return Status::ok();
    if (!rt.closing_since_ms) {
        if (Status ds = check_muse_model_deadline(rt, now_ms); !ds.is_ok()) return ds;
        if (!rt.proc) return Status::ok();
        if (Status sd = check_settings_deadline(rt, now_ms); !sd.is_ok()) return sd;
        if (!rt.proc) return Status::ok();
    }
    if (Status hs; end_hung_stop(rt, now_ms, hs)) return hs;
    if (Status es = end_stopped_driver(rt, now_ms > 0 ? now_ms : last_now_ms_); !es.is_ok() || !rt.proc) return es;
    if (rt.snap.open_turn != 0 && !rt.closing_since_ms) {
        rt.adapter->advance_clock(now_ms);
        std::vector<proto::DriverMessage> timeout_evs;
        rt.adapter->check_claude_steer_timeout(rt.snap.open_turn, now_ms, timeout_evs);
        rt.adapter->check_grok_refusal(rt.snap.open_turn, now_ms, /*last=*/false, timeout_evs);
        write_agent_replies(session_id, *rt.adapter, rt.proc.get(),
                            [this](std::string_view said) { return scrub_text(said); });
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
        // What waits, or a held wake: after the read and the exit are seen, so a driver that takes no line is still read
        // and reaped.
        if (!rt.snap.queue.empty() || !rt.snap.held_wake.empty()) {
            Status ds = drain_queue_internal(rt, now_ms);
            if (!ds.is_ok()) return ds;
        }
    }

    if (!rt.proc) return Status::ok();
    if (rt.closing_since_ms) {
        if (!ex.exited || !eof || rt.proc->read_slice_full()) {
            // A capped read can leave output behind. Bound the wait even if a descendant
            // keeps writing to the inherited pipe after the driver has exited.
            ++rt.closing_polls;
            // An upgrade's quiet stop waits v1's endGrace by the clock alone (swap row 3.10).
            const bool grace_spent = rt.upgrade_ending
                                         ? now_ms >= *rt.closing_since_ms + kUpgradeEndGraceMs
                                         : (now_ms >= *rt.closing_since_ms + kEofReapGraceMs ||
                                            rt.closing_polls >= kEofReapMaxPolls);
            if (!grace_spent) return Status::ok();
        }
        if (ex.exited) rt.snap.last_exit_status = ex.status;
        rt.host_exited = !rt.upgrade_ending;
        // The driver is gone: its stderr's last lines are read and redacted to the end, for the cause (row 2.12).
        drain_stderr(rt, session_id, true);
        const std::string said = stderr_ends(rt);
        // As v1's supervisor says it (supervisor.cpp:1885): how, and who ended it.
        const bool by_nexus = rt.stopped_for_oversized_line || rt.guard_version_refused;
        note_driver_end(rt, (ex.signal ? "was ended by signal " + std::to_string(*ex.signal)
                             : ex.status ? "exited with status " + std::to_string(*ex.status)
                                         : std::string("closed its output")) +
                                (by_nexus ? ": ended by nexus: " + rt.snap.last_error_message
                                          : std::string(": it ended by itself, with nobody ending it")));
        if (rt.codex_boot != Runtime::CodexBoot::Ready) {
            if (rt.snap.config.harness != Harness::Codex) {
                // v1's words for a harness that ended its stream, and how it ended (driver.py:386, 1860-1863).
                const std::string how = ex.signal ? "it was ended by signal " + std::to_string(*ex.signal)
                                      : ex.status ? "it exited with status " + std::to_string(*ex.status)
                                                  : std::string("it closed its output");
                return fail_codex_boot(rt, "The harness closed its RPC stream: " + how + said + ".");
            }
            return fail_codex_boot(rt, "Codex exited before its thread was ready" + said +
                                           ". Restart the driver to retry.");
        }
        if (rt.snap.open_turn != 0 && rt.adapter->grok_refusal_waits()) {
            // All it wrote is read and the billing's answer was not there: the turn fails as it was refused, no crash.
            std::vector<proto::DriverMessage> refused;
            rt.adapter->check_grok_refusal(rt.snap.open_turn, now_ms, /*last=*/true, refused);
            for (const auto& ev : refused) {
                Status as = apply_driver_message(rt, ev, now_ms);
                if (!as.is_ok()) return as;
            }
        }
        const bool had_open = (rt.snap.open_turn != 0);
        const bool had_children = (rt.snap.child_count > 0);
        const bool lost = rt.conversation_lost && !had_open;  // nexus ended it, and what it was given goes to the next one
        // Row 3.8, DRV-4, the driver-exit path: unlike Done and Error this is applied even if the commit below fails.
        // The process is gone (a fact, not a decision), nothing is sent and no sibling is woken here, and what memory
        // now says (turn ended, driver down, a RETURNED owed) is what recovery derives from the store's last record
        // (its open turn and durable_live) on the next start. An open turn kept with no process would show work that
        // cannot happen. A failed commit still returns before the queue is drained.
        driver_ends(rt, now_ms, !ex.exited);  // one that only closed its output is killed here
        const bool quiet_end = rt.upgrade_ending && !had_open && !had_children;
        // The turn was the person's to end: they had stopped it, so the AI is not told to go on with it.
        const bool at_work = had_open && !turn_stopping(rt) &&
                             ((!rt.snap.deferred_person_prompt && !rt.snap.deferred_bus_prompt && rt.unsent_peer_text.empty()) ||
                              (had_children && !rt.snap.stopped_children) || rt.adapter->own_turn_running());
        rt.proc.reset();
        // nexus itself ended this process for a spent host (take_host_spent): capture the mark before the reap
        // clears it. That exit owes nothing and keeps the error's own decision and message.
        const bool host_ended = rt.host_spent_ended;
        reset_dead_driver(rt);
        if (!quiet_end && !lost && !host_ended) {
            count_failed_start(rt, ex.signal   ? "it was ended by signal " + std::to_string(*ex.signal) + said
                                   : ex.status ? "it exited with status " + std::to_string(*ex.status) + said
                                               : "it closed its output" + said);
        }
        // An exit nexus owed itself marks nothing down: the turn had already ended by its error.
        if (!host_ended && (had_open || had_children) && !faults_.drop_turn_return_on_crash) {
            ++rt.snap.return_owed;
            rt.snap.last_return_notice = "RETURNED: driver exited while turn/background work was open.";
            rt.snap.driver_down = true;
        } else if (!host_ended && faults_.drop_turn_return_on_crash) {
            rt.snap.return_owed = 0;
            rt.snap.driver_down = true;
        }
        // An exit that nexus made itself is recorded as no driver_exit: the error's own message stands.
        if (!quiet_end && !lost && !host_ended && !rt.snap.last_turn_errored && (had_open || had_children || ex.signal ||
                                                           (ex.status && *ex.status != 0))) {
            rt.snap.last_turn_errored = true;
            rt.snap.last_error_code = "driver_exit";
            if (ex.signal) {
                rt.snap.last_error_message = "Driver stopped with signal " + std::to_string(*ex.signal) + said + ".";
            } else if (ex.status && *ex.status != 0) {
                rt.snap.last_error_message = "Driver exited with status " + std::to_string(*ex.status) + said + ".";
            } else {
                rt.snap.last_error_message = "Driver stopped while a turn or background work was open" + said + ".";
            }
        }
        rt.snap.return_carried = false;
        rt.snap.owe_cut_instructions();
        // The session is broken: a recovery is owed, and tells the AI to go on if a turn was cut (v1 abandon).
        // An exit nexus owed itself owes none: the error's own prior recovery decision stands.
        const bool broken =
            !quiet_end && !host_ended && (rt.snap.driver_down || rt.snap.last_turn_errored) && mark_go_on(rt, at_work);
        Status ps = persist_session(rt.snap);
        if (!ps.is_ok()) return ps;
        if (broken) owe_recovery(rt, at_work, now_ms != 0 ? now_ms : last_now_ms_);
        // What waits starts a fresh driver: now after a driver nexus ended or one that ended idle, else at the next poll,
        // so that the bus first sees the old one gone and settles what it had given to it.
        start_what_waits(rt);
        // The person's prompt given meanwhile goes whatever holds the credits, as at any drain.
        return rt.snap.driver_down ? Status::ok() : drain_or_down(rt, now_ms);
    }
    return Status::ok();
}

void DriverSessionManager::compose_startup_text(Runtime& rt, bool admin) const {
    const SessionConfig& c = rt.snap.config;
    if (c.harness == Harness::Mock) {
        rt.standing_text = rt.startup_context = rt.committed_prompt;
        return;
    }
    const bool claude = c.harness == Harness::Claude;
    std::string text = launcher_startup_text(rt.committed_prompt, c.project_dir);
    // The tools its own endpoint serves, in this conversation: what it is told of them is true of any, stored or new.
    const std::set<std::string> served = served_tools_ ? served_tools_(c) : std::set<std::string>{};
    const bool sends = c.native_bus_sender || served.count("nexus_bus_send") != 0;
    if (const std::string table = tool_table(served); !table.empty()) text += (text.empty() ? "" : "\n\n") + table;
    if (sends && !claude) {
        text += "\nUse nexus_bus_send to send or reply as yourself. Keep routine sends and their receipts out of the "
                "conversation unless the person asks.";
    }
    for (const std::string_view words : {kAiSetupGuide, kFileAccessRule}) {
        if (!text.empty()) text += "\n\n";
        text += words;
    }
    // Not the admin's: v1's rpc driver opens no memory for an AI with no sandbox (driver.py:2719-2730).
    if (!claude && !admin && !c.memory_dir.empty() && !c.memory_off) {
        // The memory by its real path, as v1's driver names it once it has opened it (memory.py open_memory_dir).
        std::string real = c.memory_dir;
        OwnMemory own;
        // Read as it was opened, never by its path again. The start refused one that cannot be opened.
        if (open_own_memory(written_dirs(c.ai_name), c.memory_dir, own).is_ok()) {
            if (!own.inside) (void)posix_realpath(c.memory_dir, real);
            text += memory_text(real, memory_reachable(c.harness, admin, c.include_project_tools), kMemoryIndexCap,
                                own.fd);
        }
#if !defined(_WIN32)
        if (own.fd >= 0) ::close(own.fd);
#endif
    }
    if (c.harness == Harness::Codex || (uses_project_shell(c.harness) && c.include_project_tools)) {
        text += extra_dirs_line(c.read_dirs);
    }
    rt.standing_text = text;
    // The lines on the AI's own tools come last (driver.py:1766-1791), and are not a sub-agent's.
    const bool child_batches = c.harness == Harness::Grok && c.include_project_tools &&
                               served.count(std::string(grok_batch::kToolName)) > 0;
    // The account's catalog, for the typed models and efforts the instructions name (v1 worker_types), as the
    // room's staged definitions are written from it: none read yet names none, as v1 does.
    std::optional<std::vector<MuseChildModel>> child_models;
    if (c.harness == Harness::Muse) {
        if (const HarnessCatalog* known = catalog(Harness::Muse, c.account)) {
            std::vector<MuseChildModel> models;
            for (const auto& m : known->models) models.push_back(MuseChildModel{m.id, m.efforts, m.default_effort});
            child_models = std::move(models);
        }
    }
    text += compose_startup_context(c.harness, {}, {}, c.project_dir, c.include_project_tools, false, child_batches,
                                    grok_efforts(c).value_or(std::vector<std::string>{}), child_models);
    text += child_choice_line(c.harness);
    if (claude && sends) {
        text += "\nPeer messages arrive in chat. Use nexus_bus_send to send or reply as yourself. Keep routine sends "
                "and their receipts out of the conversation unless the person asks.";
    }
    rt.startup_context = std::move(text);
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
    // Do not adopt an older driver that could see the project directly.
    if (uses_project_shell(c.harness)) add("room-wall");
    add(server_guid_);
    add(c.session_id);
    add(std::to_string(clamp_max_subagents(c.max_subagents)));
    add(c.ai_name);
    add(harness_name(c.harness));
    add(c.binary);
    add(c.account);  // a driver goes on on the login it was started with
    add(c.account_home);
    add(c.project_dir);
    if (const std::string launch_dir = session_working_dir(c); launch_dir != c.project_dir) add(launch_dir);
    add(c.memory_dir);
    add(c.memory_off ? "1" : "0");
    add(c.limited ? "1" : "0");
    add(c.include_project_tools ? "1" : "0");
    add_list(c.read_dirs);
    add_list(c.keep_out);
    add_list(c.deny_write);
    add(c.net_tcp.has_value() ? "net_tcp" : "default");
    if (c.net_tcp.has_value()) add_list(*c.net_tcp);
    // Whether the launch registers the shell guards' hook: a held driver started without it is stopped on adoption,
    // never adopted as if it asked nexus before each tool call.
    const GuardHooks hooks = guarded_launch(c, admin);
    add(hooks == GuardHooks::All ? "guarded" : hooks == GuardHooks::LaterWork ? "later-work" : "unguarded");
    // A running driver keeps its launch profile. Bump this version when a wall change requires a fresh process.
    if (requires_engine_wall(c.harness, admin)) add("wall-v2");
    return k;
}

GuardHooks DriverSessionManager::guarded_launch(const SessionConfig& c, bool admin) const {
    if (c.harness != Harness::Claude || !guard_judge_) return GuardHooks::None;
    // All of them for the admin's Claude alone, which no wall holds. A walled seat's wall keeps it from ~/.ssh and from signalling any
    // process but its own (Seatbelt; Landlock from ABI 6, without which no seat starts); v1 judged its kills too, in that seat's own driver, but here the judgement runs in the
    // server every AI shares, and its input would be the seat's to craft.
    // It is asked of the two tools whose work would outlive the person's stop, which no wall keeps, and which are known by name.
    return admin ? GuardHooks::All : GuardHooks::LaterWork;
}

void DriverSessionManager::note_driver_end(Runtime& rt, std::string how) {
    rt.snap.last_end = std::move(how);
    ++rt.snap.driver_ends;
}

void DriverSessionManager::stop_for_wall_change(Runtime& rt) {
    note_driver_end(rt, "ended by nexus: what its wall depends on changed");
    if (rt.proc) {
        end_driver_now(rt, last_now_ms_);
        rt.proc.reset();
    }
    rt.started_key.clear();
    const bool had_open = (rt.snap.open_turn != 0);
    const bool had_work = had_open || rt.snap.child_count > 0;
    reset_dead_driver(rt);
    rt.snap.durable_live = false;
    rt.snap.driver_down = false;
    rt.snap.return_carried = false;
    rt.snap.owe_cut_instructions();
    if (had_work && !faults_.drop_turn_return_on_crash) {
        if (had_open || rt.snap.return_owed == 0) ++rt.snap.return_owed;
        rt.snap.last_return_notice = "RETURNED: your driver was restarted because what its wall depends on changed.";
    }
    (void)persist_session(rt.snap);
}

void DriverSessionManager::end_for_account_change(Runtime& rt) {
    if (!rt.proc) return;
    const bool agents = rt.snap.child_count > 0;
    park_stopped_driver(rt, last_now_ms_, /*graceful=*/true);
    reaping_.back().left_ai = rt.snap.config.ai_name;
    reaping_.back().left_account = rt.snap.config.account;
    rt.started_key.clear();
    reset_dead_driver(rt);
    rt.snap.driver_down = false;
    rt.snap.return_carried = false;
    rt.snap.owe_cut_instructions();
    if (agents) {
        if (rt.snap.return_owed == 0) ++rt.snap.return_owed;
        rt.snap.last_return_notice = "RETURNED: your driver was ended with its child agents: the session went to another account.";
    }
}

void DriverSessionManager::replace_host_without_tools(Runtime& rt) {
    if (!rt.proc || !rt.adapter || rt.snap.open_turn != 0 || rt.closing_since_ms ||
        rt.codex_boot != Runtime::CodexBoot::Ready || !rt.adapter->tool_link().lost(last_now_ms_))
        return;
    // Only a host kept from an earlier turn (v1 Turn.run, `if kept`): one that lost its tools as it started runs its turn, or
    // the next would be replaced for the same cause, and the prompt never sent.
    if (!rt.finished_since_start) return;
    // What the harness said in a turn of its own is shown first, in the turn that opens now: the next one replaces it.
    if (rt.adapter->own_turn_running() || !rt.adapter->held_own_turn_lines().empty()) return;
    const std::string cause = rt.adapter->tool_link().cause();
    log_line("nexus drivers[" + rt.snap.config.session_id + "]: starting a new host for this turn: the last one's nexus "
             "tools were down (" + cause + ")");
    const bool had_work = rt.snap.child_count > 0;
    stop_for_wall_change(rt);
    rt.tool_note = std::make_shared<ToolNote>(ToolNote{ToolLink::new_host_note(cause)});
    if (had_work && rt.snap.return_owed > 0) {
        rt.snap.last_return_notice = "RETURNED: your driver was restarted because its connection to the nexus tools could not "
                                     "be brought back.";
        (void)persist_session(rt.snap);
    }
}

void DriverSessionManager::tools_connection_ended(const std::string& session_id, std::string_view cause, bool by_nexus) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return;
    Runtime& rt = it->second;
    const Harness h = rt.snap.config.harness;
    // One that ends with its driver is no drop.
    if (!rt.proc || !rt.adapter || rt.closing_since_ms || rt.codex_boot_reaping ||
        (h != Harness::Codex && h != Harness::Grok && h != Harness::Antigravity)) {
        return;
    }
    std::vector<std::string> log;
    rt.adapter->tool_link().ended(harness_name(h), cause, by_nexus, log);
    for (const auto& line : log) log_line("nexus drivers[" + session_id + "]: " + line);
}

std::shared_ptr<ToolNote> DriverSessionManager::tool_note(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end() || !it->second.adapter) return nullptr;
    // One of this host's own is the later one.
    const auto& own = it->second.adapter->tool_link().note();
    const auto& note = own ? own : it->second.tool_note;
    return note && !note->given ? note : nullptr;
}

void DriverSessionManager::begin_hook_launch(Runtime& rt) {
    rt.guard_version_refused = false;
    rt.hook_calls.begin_launch(hook_launch_numbers_.next());
}

void DriverSessionManager::dispatch_hook_calls(const std::string& session_id, Runtime& rt) {
    if (!rt.adapter) return;
    // The version gate: a guarded Claude whose init says it cannot hold the hook closed (onFailure) is stopped before
    // it runs a tool. Its first tool call comes after its init, and waits on nexus's answer, refused below.
    if (rt.adapter->guard_hooks() == GuardHooks::All && !rt.guard_version_refused) {
        if (const auto& v = rt.adapter->claude_init_version(); v && !claude_holds_guard_hooks(*v)) {
            rt.guard_version_refused = true;
            rt.snap.last_turn_errored = true;
            rt.snap.last_error_code = "guard_claude_version";
            rt.snap.last_error_message = "claude_code_version " + (v->empty() ? std::string("unknown") : *v) +
                                         " < " + std::string(kGuardHookMinClaudeVersion);
            std::fprintf(stderr, "nexus drivers[%s]: guarded Claude %s cannot hold the hook closed; stopped\n",
                         session_id.c_str(), v->empty() ? "(no version)" : v->c_str());
            (void)persist_session(rt.snap);
            kill_and_reap(rt);
        }
    }
    for (auto& call : rt.adapter->take_hook_calls()) {
        // A launch nexus registered no hook with has none to ask about, and an id longer than any Claude gives is none
        // of its: refused on the spot, never judged, and nothing of the line is kept or logged.
        // So is one a walled seat makes up, of a tool its hook does not name.
        const GuardHooks hooks = rt.adapter->guard_hooks();
        const bool asks = hooks == GuardHooks::All ||
                          (hooks == GuardHooks::LaterWork && (call.foreign || std::find(std::begin(kLaterWorkTools), std::end(kLaterWorkTools), call.tool_name) != std::end(kLaterWorkTools)));
        if (!asks || call.request_id.size() > kMaxHookRequestIdBytes) {
            if (rt.proc && call.request_id.size() <= kMaxHookRequestIdBytes) {
                (void)rt.proc->write_line(claude_hook_answer_line(call.request_id, std::string("unjudged")));
            }
            continue;
        }
        if (!rt.hook_calls.receive(call.request_id)) continue;
        if (call.foreign) {
            std::fprintf(stderr, "nexus drivers[%s]: refused a hook call that names no hook nexus registered\n",
                         session_id.c_str());
            (void)answer_hook_call(session_id, rt.hook_calls.launch(), call.request_id, std::string(kForeignHookReason));
            continue;
        }
        if (rt.guard_version_refused) {
            (void)answer_hook_call(session_id, rt.hook_calls.launch(), call.request_id, std::string("guard_claude_version"));
            continue;
        }
        GuardCall g;
        g.session_id = session_id;
        g.ai_name = rt.snap.config.ai_name;
        g.launch = rt.hook_calls.launch();
        g.harness_pid = rt.proc ? rt.proc->pid() : 0;
        g.fallback_cwd = rt.snap.config.project_dir;
        g.later_work_only = hooks == GuardHooks::LaterWork;
        g.call = std::move(call);
        if (guard_judge_) {
            guard_judge_(std::move(g));
            continue;
        }
        // No judge (the engine registers the hook only with one): refused, never let through. The reason is the
        // words' cause code, as no Starlark is reachable here.
        (void)answer_hook_call(session_id, g.launch, g.call.request_id, std::string("unjudged"));
    }
}

Status DriverSessionManager::answer_hook_call(const std::string& session_id, std::uint64_t launch,
                                              const std::string& request_id,
                                              const std::optional<std::string>& deny_reason) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (!rt.proc || !rt.hook_calls.answer(launch, request_id)) {
        return Status::refused("no hook call " + request_id + " of this driver waits on an answer");
    }
    return rt.proc->write_line(claude_hook_answer_line(request_id, deny_reason));
}

const HookCallLedger* DriverSessionManager::hook_call_ledger(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    return it == sessions_.end() ? nullptr : &it->second.hook_calls;
}

void DriverSessionManager::reset_dead_driver(Runtime& rt) {
    rt.goal_clear_tried = false;
    rt.end_after_stop = false;
    rt.stop_deadline_next_turn = 0;
    release_runtime_seat_mcp(rt);
    rt.hook_calls.end_launch();
    rt.closing_since_ms.reset();
    rt.closing_polls = 0;
    rt.conversation_lost = false;
    rt.upgrade_ending = false;
    rt.jobs = DriverJobs{};
    rt.ended_by_nexus = false;
    rt.host_spent_ended = false;
    rt.stopped_for_oversized_line = false;
    rt.codex_boot = Runtime::CodexBoot::Ready;
    rt.codex_boot_reaping = false;
    rt.account_check = 0;   // the next driver's checks count their own time, by the same ids
    rt.account_check_since_ms = 0;
    rt.refused_login = false;
    seal_growing_internal(rt, false);
    clear_compaction(rt, "its driver ended");
    say_cut_with_turn(rt);
    // Store the warning with the closed turn. A crash before this checkpoint leaves the
    // original write intent for cold recovery, so the two paths never warn twice.
    const auto uncertain = std::exchange(rt.uncertain_person_turn, 0);
    if (uncertain != 0 && uncertain == rt.snap.open_turn && !rt.snap.turn_answered &&
        rt.snap.stopped_open_turn != uncertain) {
        rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
            SessionSnapshot::TranscriptItem::Kind::Notice, uncertain,
            "Nexus could not confirm delivery of your prompt. It may have reached the AI. "
            "Check its work before sending it again."});
    }
    rt.snap.driver_alive = false;
    rt.snap.durable_live = false;
    rt.snap.last_driver_pid = 0;
    // What the driver never wrote goes back (row 2.10). What was written into the cut turn is cut with it, as v1
    // (src/server/supervisor.cpp cutWritten).
    (void)give_back_steers(rt.snap, rt.snap.open_turn != 0 && rt.discard_steers_for_turn == rt.snap.open_turn, {},
                           std::move(rt.snap.pending_steers), harness_holds_goals(rt.snap.config.harness));
    (void)requeue_deferred_person_prompt(rt);
    (void)requeue_deferred_bus_prompt(rt);
    rt.snap.deferred_person_prompt.reset();
    rt.snap.deferred_bus_prompt.reset();
    rt.snap.open_turn = 0;
    rt.snap.opening_give = 0;
    rt.snap.turn_gives.clear();
    rt.snap.unwritten_turn_gives.clear();
    rt.snap.open_turn_is_peer = false;
    rt.snap.open_turn_is_wake = false;
    rt.snap.growing_continuing = false;
    rt.snap.pending_steers.clear();
    rt.snap.in_flight_steers.clear();
    rt.snap.untaken_steers.clear();
    rt.snap.mcp_wait_active = false;
    rt.snap.mcp_wait_nonce.clear();
    rt.snap.mcp_wait_tool.clear();
    rt.snap.child_count = 0;
    rt.snap.stopped_children = false;
    rt.snap.child_labels.clear();
    rt.snap.child_models.clear();
    rt.snap.child_efforts.clear();
    rt.snap.child_programs.clear();
    rt.unsent_prompt.clear();
    rt.muse_model_req = 0;
    rt.muse_model.clear();
    rt.settings.asked.clear();
    rt.settings.since_ms.reset();
    give_back_unsent_peer(std::exchange(rt.unsent_peer_text, {}), std::exchange(rt.unsent_peer_give, 0), rt.snap.queue,
                          std::exchange(rt.unsent_peer_replay_order, 0));
    // A harness's own turn held for a wake ended with the driver that held it: nothing is left to adopt. The "go on" a
    // usage limit owes at its reset stays owed (v1 supervisor.cpp:1860-1876 forgets heldWake_, never limitWake_).
    if (!rt.snap.held_wake.empty() && rt.adapter && rt.adapter->adopts_own_turn()) {
        rt.snap.held_wake.clear();
        rt.snap.wake_pending = rt.snap.wake_pending && rt.snap.credits.out() &&
                               rt.snap.credits.reset_at() > rt.snap.credits.last_woke_reset_at();
    }
    rt.adapter = std::make_unique<HarnessAdapter>(rt.snap.config.harness);
    configure_adapter_context(rt);
}

Status DriverSessionManager::handle_driver_crash(const std::string& session_id, std::string reason) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (rt.proc) {
        end_driver_now(rt, last_now_ms_);
        rt.proc.reset();
    }
    const bool had_open = (rt.snap.open_turn != 0);
    const bool had_work = had_open || rt.snap.child_count > 0 || rt.snap.durable_live;
    const bool at_work = had_open && !turn_stopping(rt) &&
                         ((!rt.snap.deferred_person_prompt && !rt.snap.deferred_bus_prompt && rt.unsent_peer_text.empty()) ||
                          (rt.snap.child_count > 0 && !rt.snap.stopped_children) || rt.adapter->own_turn_running());
    note_driver_end(rt, "ended by nexus: " + scrub_text(reason));
    reset_dead_driver(rt);
    rt.snap.driver_down = true;
    rt.snap.return_carried = false;
    rt.snap.owe_cut_instructions();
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
    const bool recovers = mark_go_on(rt, at_work);
    if (Status ps = persist_session(rt.snap); !ps.is_ok()) return ps;
    if (recovers) owe_recovery(rt, at_work, last_now_ms_);
    start_what_waits(rt);
    return Status::ok();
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
        // Out of credits refuses, fallback credits or not (v1 Supervisor::adminStartable, supervisor.cpp:999-1004).
        chk.credits_out = rt.snap.credits.out();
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
    if (rt.snap.limit.chooses()) return Status::ok();      // seen once, so not before the choice is made
    if (!rt.snap.credits.check_reset_auto_wake(now_ms)) {
        return Status::ok();
    }
    if (!rt.snap.sign_in_held) rt.snap.driver_down = false;
    woke = true;
    if (!rt.snap.limit.of_model) (void)release_limit(rt.snap);
    // The request the limit cut goes first of all.
    const bool request_first = !rt.snap.queue.empty() && rt.snap.queue.front().unfinished;
    // The reset time has come: the hold lifts (the out stays until a turn answers). A wake the harness sent while
    // held goes first, as it came; else nexus's own word to go on; the queue then follows (v1 Supervisor::tick,
    // supervisor.cpp:1959-1990: the kept wake, else the limit's wake, put first).
    if (rt.snap.wake_pending && !request_first && rt.snap.open_turn == 0 && !held_for_sign_in(rt) && !rt.snap.await_person &&
        stop_rule::opensByItself(rt.snap.stopped_by_person)) {
        // A driver's wake kept through the hold goes as that wake, its own words, and nothing else (v1
        // tests/server/supervisor_test.cpp:3396-3410).
        if (!rt.snap.held_wake.empty()) {
            if (rt.proc && rt.adapter->adopts_own_turn()) return adopt_own_turn(rt, rt.snap.held_wake, now_ms);
            return open_go_on(rt, rt.snap.held_wake, now_ms);
        }
        const auto kept = std::find_if(rt.snap.queue.begin(), rt.snap.queue.end(),
                                       [](const SessionSnapshot::QueuedPrompt& q) { return q.is_wake; });
        if (kept != rt.snap.queue.end()) {
            SessionSnapshot::QueuedPrompt wake = *kept;
            rt.snap.queue.erase(kept);
            rt.snap.queue.push_front(std::move(wake));
            return drain_queue_internal(rt, now_ms);
        }
        return open_go_on(rt, std::string(kCreditsResume), now_ms);
    }
    if (Status ps = persist_session(rt.snap); !ps.is_ok()) return ps;
    // The prompts kept while the credits were out.
    rt.start_refused = false;
    Status ds = drain_queue_internal(rt, now_ms);
    return !ds.is_ok() && rt.start_refused && !store_.failed() ? Status::ok() : ds;  // refused, and said (the drain)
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
    // v1 Hub::usageLooked (hub.cpp:4033-4045): a lookup's reading. Antigravity's names no weekly, Fable or short
    // window (each dropped), says whether the account runs past its included usage, then its buckets.
    {
        const auto& c = it->second.snap.config;
        bool beyond = false;
        for (const auto& q : rows) beyond = beyond || q.has_fallback_credits;
        if (!c.account.empty()) (void)usage_book_.set_verified(c.account, !c.api_billed, -1, -1, -1, beyond, now_ms);
    }
    for (const auto& q : rows) {
        Status as = apply_driver_message(it->second, q, now_ms);
        if (!as.is_ok()) return as;
    }
    return persist_session(it->second.snap);
}

std::string DriverSessionManager::usage_report(const std::string& session_id) const {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return {};
    const SessionSnapshot& s = it->second.snap;
    return usage_report_of(s, s.shown_account(), s.shown_harness());
}

std::string DriverSessionManager::usage_report_of(const SessionSnapshot& s, const std::string& account,
                                                  Harness harness) const {
    if (account.empty()) return {};
    // The account's readings, whichever of its sessions or lookups they came from (v1 Hub::quota_).
    if (const auto known = usage_book_.account(account)) {
        SessionMeter meter;
        for (const UsageWindow& w : known->windows) {
            if (w.minutes != UsageBook::kLimitMinutes) meter.quota.push_back({w.minutes, double(w.used_percent), w.model});
        }
        if (auto card = format_usage_report(harness, meter); !card.empty()) return card;
    }
    // The meter is of the account the driver runs on: it says nothing of another, or of one that waits.
    return account == s.config.account ? format_usage_report(harness, s.meter) : std::string();
}

Status DriverSessionManager::show_usage(const std::string& session_id, std::uint64_t& card) {
    card = 0;
    if (usage_report(session_id).empty()) return seal_growing_text(session_id);
    const auto it = sessions_.find(session_id);
    const Status shown = submit_user_command(session_id, "/usage");
    if (!shown.is_ok()) return shown;
    card = ++usage_cards_;
    it->second.snap.transcript.mark_usage_card(it->second.snap.transcript.size() - 1, card, it->second.snap.shown_harness());
    return shown;
}

Status DriverSessionManager::update_usage(const std::string& session_id, std::uint64_t card, const std::string& account) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::ok();
    SessionSnapshot& s = it->second.snap;
    const auto at = std::find_if(s.transcript.begin(), s.transcript.end(),
                                 [&](const auto& item) { return item.usage_card == card; });
    if (at == s.transcript.end()) return Status::ok();
    const std::string text = scrub_text(usage_report_of(s, account, at->usage_harness));
    if (text.empty() || text == at->text) return Status::ok();
    s.transcript.set_text(static_cast<std::size_t>(at - s.transcript.begin()), text);
    return persist_session(s);
}

Status DriverSessionManager::usage_looked_up(const std::string& account, int weekly, int fable, int short_window,
                                             std::uint64_t now_ms, bool beyond, const std::vector<proto::Quota>& models) {
    if (Status s = usage_book_.set_verified(account, true, weekly, fable, short_window, beyond, now_ms); !s.is_ok()) return s;
    if (!models.empty()) {
        if (Status s = usage_book_.replace_models(account, true, models, now_ms); !s.is_ok()) return s;
    }
    if (Status s = usage_book_.flush(); !s.is_ok()) return s;
    // Room in what was read brings the account's credits back, for every session on it (v1 Hub::usageLooked's verdict,
    // src/sync/hub.cpp:4044-4059, and src/server/server.cpp:2656-2660). Fable's own week is no matter of the account's. A
    // reading that is used up holds nothing: only a turn's own limit does (v1 src/sync/credit_checks.h).
    const auto read = [](int percent) { return percent >= 0 && percent <= 100; };
    const bool windows = read(weekly) || read(short_window);
    const bool models_out = !models.empty() && std::all_of(models.begin(), models.end(), [](const auto& m) { return m.used_percent >= 100; });
    const bool used = weekly == 100 || short_window == 100 || (!windows && models_out);
    if ((!windows && models.empty()) || (used && !beyond)) return Status::ok();
    refused_ms_.erase(account);
    Status released = Status::ok();
    (void)clear_account_credits(account, now_ms, &released);
    return released;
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
    push_notice(it->second, notice_text);
    return persist_session(it->second.snap);
}

void DriverSessionManager::push_notice(Runtime& rt, std::string_view text) {
    append_items_internal(rt, {SessionSnapshot::TranscriptItem{
                                  SessionSnapshot::TranscriptItem::Kind::Notice, rt.snap.open_turn, scrub_text(text)}});
}

void DriverSessionManager::append_items_internal(Runtime& rt, std::vector<SessionSnapshot::TranscriptItem> items) {
    if (!faults_.allow_unsealed_notice_order) {
        // Seal visible text now. The redactor keeps its unfinished suffix
        // across the entry and reports where the cut lands once it is safe.
        const auto previous_size = rt.snap.transcript.size();
        const bool open = rt.snap.open_turn != 0;
        seal_growing_internal(rt, open);
        if (open && rt.turn_redactor && rt.turn_redactor->mark_cut()) {
            rt.notice_cuts.push_back({rt.snap.transcript.size(), rt.snap.transcript.size() != previous_size, {},
                                      rt.snap.open_turn_is_peer});
        }
    }
    for (auto& item : items) rt.snap.transcript.push_back(std::move(item));
}

Status DriverSessionManager::append_answer(const std::string& session_id, std::string text) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    SessionSnapshot::TranscriptItem item{SessionSnapshot::TranscriptItem::Kind::Notice, rt.snap.open_turn, scrub_text(text)};
    item.answer = true;
    append_items_internal(rt, {std::move(item)});
    return persist_session(rt.snap);
}

SessionSnapshot::TranscriptItem DriverSessionManager::account_switch_item(const Runtime& rt, std::string_view text,
                                                                          std::size_t email_end) const {
    // Each side redacted by itself, so the mark still stands where the email ends.
    email_end = std::min(email_end, text.size());
    std::string shown = scrub_text(text.substr(0, email_end));
    const auto end = static_cast<std::uint32_t>(shown.size());
    shown += scrub_text(text.substr(email_end));
    SessionSnapshot::TranscriptItem item{SessionSnapshot::TranscriptItem::Kind::Notice, rt.snap.open_turn, std::move(shown)};
    item.account_email_end = end;
    return item;
}

Status DriverSessionManager::append_account_switch(const std::string& session_id, const std::string& text,
                                                   std::size_t email_end) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    if (email_end > text.size()) return Status::refused("the account email's end is past the notice's");
    append_items_internal(it->second, {account_switch_item(it->second, text, email_end)});
    return persist_session(it->second.snap);
}

void DriverSessionManager::tell_failure(Runtime& rt, std::uint64_t turn, proto::ErrorCode code,
                                        std::string_view cause, std::string_view fix, const std::string& text) {
    // v1's technical text (src/server/supervisor.cpp:1352): whose driver reports it, the cause and the fix.
    const auto sentence = [](std::string_view s) {
        while (!s.empty() && (s.back() == '.' || s.back() == ' ')) s.remove_suffix(1);
        return s.empty() ? std::string() : " " + std::string(s) + ".";
    };
    const std::string& ai = rt.snap.config.ai_name;
    const std::string detail = code == proto::ErrorCode::SessionNotFound
        ? "The earlier conversation with " + ai + " could not be resumed, so this is a new one:" + sentence(cause)
        : ai + "'s driver reports:" + sentence(cause) + sentence(fix);
    SessionSnapshot::TranscriptItem item{SessionSnapshot::TranscriptItem::Kind::Notice, turn, text};
    if (failure_words_) {
        item.text = detail;     // alone when there are no words for it
        const auto id = driver_message_id(driver_error_code_name(code), cause);
        if (driver_message_shown(id) != MessageShown::Shown) {
            log_line("nexus drivers[" + rt.snap.config.session_id + "]: failure (" + std::string(id) + "): " + text);
            return;
        }
        const std::string plain = scrub_text(failure_words_(FailureFacts{
            std::string(id), rt.snap.config.ai_name, std::string(harness_name(rt.snap.config.harness)),
            cause_in_words(cause)}));
        if (!plain.empty()) {
            item.text = plain + "\n\n" + detail;
            item.detail_start = static_cast<std::uint32_t>(plain.size() + 2);
        }
    }
    rt.snap.transcript.push_back(std::move(item));
}

void DriverSessionManager::clear_compaction(Runtime& rt, std::string_view why) {
    // The harness never says the end of what it ran in (v1 Supervisor::compactionCleared, models/Compaction.tla
    // NeverStuck).
    if (!std::exchange(rt.snap.compacting, false)) return;
    log_line("nexus drivers[" + rt.snap.config.session_id + "]: the harness started a compaction and never said it "
             "ended before " + std::string(why) + "; nothing is shown");
}

Status DriverSessionManager::apply_model_effort_command(const std::string& session_id, bool model_command,
                                                        std::string_view model, std::string_view effort) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    // On its way to another harness, a choice is that one's (session_account.cpp).
    const bool next = rt.snap.harness_changes();
    std::string& its_model = next ? rt.snap.next_account->model : rt.snap.config.model;
    std::string& its_effort = next ? rt.snap.next_account->effort : rt.snap.config.effort;
    if (model.empty() && effort.empty()) {
        const auto& current = model_command ? its_model : its_effort;
        return append_answer(session_id, std::string(model_command ? "Model: " : "Effort: ") +
                                      (current.empty() ? "default" : current));
    }

    const std::string previous_model = its_model;
    const std::string previous_effort = its_effort;
    if (!model.empty()) its_model = scrub_text(model);
    if (!effort.empty()) its_effort = scrub_text(effort);
    std::string notice = model_command ? "Model set to `" + its_model + "`" : "Effort set to `" + its_effort + "`";
    if (model_command && !effort.empty()) notice += " with `" + its_effort + "` effort";

    // Persist settings and their notice together. Update the live adapter only after commit.
    auto previous_text = rt.snap.growing_text;
    const auto previous_continuing = rt.snap.growing_continuing;
    const auto previous_transcript_size = rt.snap.transcript.size();
    const auto limit = rt.snap.limit;
    if (its_model != previous_model) model_chosen(rt.snap);     // as set_model_and_effort
    const auto status = append_answer(session_id, notice);
    if (!status.is_ok()) {
        rt.snap.limit = limit;
        its_model = previous_model;
        its_effort = previous_effort;
        rt.snap.growing_text = std::move(previous_text);
        rt.snap.growing_continuing = previous_continuing;
        rt.snap.transcript.resize(previous_transcript_size);
        return status;
    }
    if (rt.adapter && !next) rt.adapter->set_parent_model_effort(its_model, its_effort);
    return status;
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

    // Exact /restart is not performed here. The person restart enters through the bus
    // (apply_slash_command). submit_user_command of /restart falls through to the usage notice,
    // so a test cannot pass by skipping the bus.

    // Keep these verbs in sync with the desktop route in scripts/views/workspace.star.
    if (verb == "/restart") {
        notice = "Use /restart on its own to restart this AI's driver.";
    } else if (lower_verb == "/upgrade" || lower_verb == "/extra-usage" || lower_verb == "/buy" ||
        lower_verb == "/billing" || lower_verb == "/subscribe" || lower_verb == "/purchase" ||
        lower_verb == "/top-up" || lower_verb == "/topup") {
        notice = "nexus never buys usage, changes a plan or turns extra usage on. "
                 "Do that in the provider's own settings, outside nexus.";
    } else if (verb == "/usage") {
        notice = usage_report(session_id);
        if (notice.empty()) {
            std::fprintf(stderr, "nexus drivers[%s]: /usage: no usage percentage known; no card shown\n",
                         session_id.c_str());
            if (notice_out) notice_out->clear();
            return seal_growing_text(session_id);
        }
    } else if (command_text == "/model" || command_text.rfind("/model ", 0) == 0) {
        if (command_text.size() > 7) {
            rt.snap.config.model = scrub_text(command_text.substr(7));
            if (rt.adapter) rt.adapter->set_parent_model_effort(rt.snap.config.model, rt.snap.config.effort);
            notice = "Model set to `" + rt.snap.config.model + "`";
        } else {
            notice = "**Models**\n- `" +
                     (rt.snap.config.model.empty() ? std::string("default") : rt.snap.config.model) +
                     "` **(current)**";
        }
    } else if (command_text == "/signin" || command_text == "/resume-sign-in") {
        // The hold lifts when the login lands, or when the person's next prompt finds it working (sign_in.cpp). Running
        // the vendor's login here is row 2.5 part 4's: until then the person signs in with the vendor's own program.
        return Status::refused("nexus cannot run the vendor's sign-in yet: sign in with its own program, then prompt again");
    } else if (command_text == "/info" || command_text.rfind("/info ", 0) == 0) {
        notice = "**Session info**\n- **AI:** " + rt.snap.config.ai_name + "\n- **Harness:** " +
                 std::string(harness_name(rt.snap.config.harness));
    } else {
        notice = "Executed `" + command_text + "`";
    }
    notice = scrub_text(notice);
    Status as = append_answer(session_id, notice);
    if (!as.is_ok()) return as;
    if (notice_out) *notice_out = std::move(notice);
    return Status::ok();
}

Status DriverSessionManager::feed_raw_chunk(const std::string& session_id, proto::LineReader& reader,
                                            std::string_view chunk, std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (Status ps = checkpoint_output(rt); !ps.is_ok()) return ps;
    if (rt.codex_boot_reaping) return Status::ok();
    std::vector<proto::DriverMessage> evs;
    evs.reserve(4);
    Status cb_err = Status::ok();
    const std::uint64_t turn_at_read = rt.snap.open_turn;
    rt.deferred_write_at_read = rt.snap.deferred_write_turn;
    bool ended_by_unreadable = false;
    // The answers to the harness's requests go to the process this chunk came from, and to no other (row 2.4).
    const ProcessHandle* const read_from = rt.proc.get();
    const std::int64_t read_from_pid = rt.proc ? rt.proc->pid() : -1;
    const auto same_process = [&]() -> ProcessHandle* {
        return (rt.proc && rt.proc.get() == read_from && rt.proc->pid() == read_from_pid) ? rt.proc.get() : nullptr;
    };
    Status scan_st = reader.scan(chunk, [&](std::string_view line) {
        if (rt.stopped_for_oversized_line) return Status::ok();
        if (read_from && !same_process()) return Status::ok();  // the driver ended or was replaced
        if (rt.codex_boot != Runtime::CodexBoot::Ready) {
            // The open's answer holds Grok's and Antigravity's models, and Muse's list may come before it (model_catalog.cpp).
            if (rt.snap.config.harness != Harness::Codex && catalog_answered(rt, line, now_ms)) return Status::ok();
            Status bs = advance_codex_boot(rt, line, now_ms);
            if (bs.is_ok() && rt.codex_boot == Runtime::CodexBoot::Ready)
                bs = drain_queue_internal(rt, now_ms);
            if (!bs.is_ok()) cb_err = bs;
            return bs;
        }
        if (ended_by_unreadable) return Status::ok();
        if (rt.muse_model_req != 0) {
            bool taken = false;
            if (Status ms = take_muse_model_answer(rt, line, now_ms, taken); !ms.is_ok()) {
                cb_err = ms;
                return ms;
            }
            if (taken) return Status::ok();
        }
        // A Grok or Antigravity setting's answer holds the new model's levels (model_catalog.cpp), and
        // settings_answered takes the line: the catalog reads it first (settings x window).
        if (catalog_answered(rt, line, now_ms)) return Status::ok();
        {
            bool taken = false;
            if (Status ss = settings_answered(rt, line, now_ms, taken); !ss.is_ok()) {
                cb_err = ss;
                return ss;
            }
            if (taken) return Status::ok();
        }
        evs.clear();
        Status fs = rt.adapter->feed_vendor_line(line, begun_turn(rt), evs, now_ms, rt.read_predates_prompt(),
                                                 rt.snap.stopped_children);
        for (const auto& edit : rt.adapter->take_file_edits())
            if (script_edited_) script_edited_(rt.snap.config.ai_name, edit);
        dispatch_hook_calls(session_id, rt);
        // A previous line can retire the host without releasing its handle. Drain replies without writing to it.
        write_agent_replies(session_id, *rt.adapter, rt.closing_since_ms ? nullptr : same_process(),
                            [this](std::string_view said) { return scrub_text(said); });
        if (!fs.is_ok() && rt.adapter->last_line_fault() != VendorLineFault::None) {
            // As poll_session does (row 2.18): the over-limit line's rule. Nothing after it is applied only when it
            // ended the turn (the driver stopped, or with no process the turn failed as a crash).
            const bool had_proc = rt.proc != nullptr;
            const std::uint64_t open_before = rt.snap.open_turn;
            Status vs = handle_unreadable_line(rt, session_id, line, rt.adapter->last_line_fault(), turn_at_read,
                                               now_ms);
            if (!vs.is_ok()) {
                cb_err = vs;
                return vs;
            }
            if (!had_proc && open_before != 0 && rt.snap.open_turn != open_before) ended_by_unreadable = true;
            return Status::ok();
        }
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
    // A line that passed the reader's limit ends the open turn and stops the driver (handle_oversized_lines).
    std::vector<proto::OversizedLine> over;
    reader.take_oversized(over);
    if (!cb_err.is_ok()) return cb_err;
    Status os = handle_oversized_lines(rt, session_id, reader.max_line_bytes(), over, turn_at_read, now_ms);
    if (!os.is_ok()) return os;
    return scan_st.is_ok() ? checkpoint_output(rt) : scan_st;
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
    if (s.limit.waits == SessionSnapshot::Limit::Waits::Left && !s.stopped_by_person) return SessionActivity::Down;
    const bool fallback = account_has_fallback_credits(s.config.harness, s.config.account_has_fallback);
    const bool credits_out = s.credits.out() && !fallback;
    // v1.0.44 (453d6804): passive wakes held behind Out of credits MUST NOT report Busy! Nor while stopped by the
    // person (stop_rule.h pendingShowsWork): what only waits shows grey.
    if (stop_rule::pendingShowsWork(s.stopped_by_person, credits_out) && !s.driver_down && !s.sign_in_held &&
        !s.turn_errored) {
        if ((s.wake_pending || !s.queue.empty()) &&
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


void DriverSessionManager::arm_claude_title(Runtime& rt) {
    if (rt.snap.config.harness != Harness::Claude) return;
    claude_title_learn(rt.claude_title, rt.snap.vendor_session_id);
}

std::optional<ClaudeTitleJob> DriverSessionManager::begin_claude_title(const std::string& session_id) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return std::nullopt;
    Runtime& rt = it->second;
    ClaudeTitleMemory& memory = rt.claude_title;
    if (rt.snap.config.harness != Harness::Claude || !memory.due || memory.inflight) return std::nullopt;
    if (rt.snap.config.account_home.empty() || !claude_session_id_ok(memory.state.session)) {
        memory.due = false;
        return std::nullopt;
    }
    ClaudeTitleJob job;
    job.ai_name = rt.snap.config.ai_name;
    job.vendor_id = memory.state.session;
    job.epoch = memory.epoch;
    job.request.account_home = rt.snap.config.account_home;
    job.request.project_dir = rt.snap.config.project_dir;
    job.request.state = memory.state;
    memory.inflight = true;
    return job;
}

void DriverSessionManager::finish_claude_title(const std::string& session_id, std::string_view vendor_id,
                                              std::uint64_t epoch, const ClaudeTitleResult& result) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return;
    Runtime& rt = it->second;
    ClaudeTitleMemory& memory = rt.claude_title;
    const bool same_session = rt.snap.config.harness == Harness::Claude &&
                              rt.snap.vendor_session_id == vendor_id && memory.state.session == vendor_id;
    if (!same_session || memory.epoch != epoch) {
        memory.inflight = false;
        // A late answer for a session already replaced leaves the new one's read due. This one is dropped when it
        // still names the session held here, or when the harness is no longer Claude. An older epoch of this same
        // session stays due, so the read that replaced it still runs.
        if (!same_session &&
            (memory.state.session == vendor_id || rt.snap.config.harness != Harness::Claude))
            memory.due = false;
        return;
    }
    memory.inflight = false;
    if (result.code == ClaudeTitleResult::Code::Ready || result.code == ClaudeTitleResult::Code::More) {
        memory.state = result.state;
        if (result.code == ClaudeTitleResult::Code::Ready && !result.say.empty() &&
            !sync::note_harness_session_name(store_, rt.snap.config.session_id, scrub_text(result.say)).is_ok()) {
            std::fprintf(stderr, "nexus drivers[%s]: could not keep the harness session name\n",
                         rt.snap.config.session_id.c_str());
        }
        memory.due = result.code == ClaudeTitleResult::Code::More;
    } else {
        memory.due = false;
    }
}

void DriverSessionManager::drop_claude_title_read(const std::string& session_id, std::string_view vendor_id,
                                                 std::uint64_t epoch) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return;
    ClaudeTitleMemory& memory = it->second.claude_title;
    memory.inflight = false;
    if (memory.state.session == vendor_id && memory.epoch == epoch) memory.due = false;
}

} // namespace nexus::app::drivers
