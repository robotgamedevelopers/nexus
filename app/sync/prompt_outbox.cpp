#include "prompt_outbox.h"
#include "transcript_log.h"
#include "../store/schema.h"

#include <charconv>
#include <cstdio>
#include <utility>

namespace nexus::app::sync {
namespace {

constexpr const char* kOutboxSeqKey = "__meta/seq";
constexpr const char* kOutboxEntryPrefix = "p/";

constexpr std::size_t kSessionNameChars = 48;
constexpr std::string_view kNameSpaces = " \t\n\r\f\v";

// ui_text.session_new_prompt, the stock opening (v1 SessionWords::opening). A person line that is only this names nothing.
constexpr std::string_view kOpeningPrompt = "Let's begin";
constexpr const char* kImportedSessionFacts = "import.v1_session";
constexpr std::uint16_t kCalledNameVersion = 1;

std::string_view trim_name_text(std::string_view text) {
    const auto first = text.find_first_not_of(kNameSpaces);
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(kNameSpaces) - first + 1);
}

std::string short_session_name(std::string_view text) {
    text = trim_name_text(text);
    text = trim_name_text(text.substr(0, text.find('\n')));
    std::size_t end = 0;
    for (std::size_t chars = 0; end < text.size() && chars < kSessionNameChars; ++chars) {
        ++end;
        while (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) ++end;
    }
    // Bound records even when malformed input contains a long run of continuation bytes.
    if (end > kSessionNameChars * 4) return {};
    std::string name(text.substr(0, end));
    if (end < text.size()) name += "\u2026";
    return name;
}

bool opening_prompt(std::string_view text) {
    return trim_name_text(text) == kOpeningPrompt;
}

store::Bytes encode_called_names(std::string_view harness, std::string_view prompt) {
    store::Writer w;
    w.u16(kCalledNameVersion);
    w.str(std::string(harness));
    w.str(std::string(prompt));
    return w.take();
}

bool decode_called_names(store::ByteSpan data, std::string& harness, std::string& prompt) {
    store::Reader r(data);
    if (r.u16() != kCalledNameVersion) return false;
    harness = r.str();
    prompt = r.str();
    return r.ok() && r.done();
}

// The harness's name, else the prompt's (v1 sessionLabel's second and third). A prompt name that is the opening is
// skipped. Empty when this session has no such record.
template <class Source>
std::string called_session_name(const Source& src, std::uint64_t session_id) {
    const auto called = src.get(kKindSessionCalled, std::to_string(session_id));
    if (!called) return {};
    std::string harness, prompt;
    if (!decode_called_names(called->value, harness, prompt)) return {};
    if (!harness.empty()) return harness;
    if (!prompt.empty() && !opening_prompt(prompt) && short_session_name(prompt) != kOpeningPrompt) return prompt;
    return {};
}

// The person's own name as stored, else the harness's, else the prompt's, else the first person line that is not a
// slash command and not the opening (v1 sessionLabel, src/sync/tab_sessions.cpp).
template <class Source>
std::string effective_session_name(const std::optional<store::Record>& own, const Source& src,
                                   std::uint64_t session_id) {
    if (own && !own->value.empty()) return std::string(own->value.begin(), own->value.end());
    if (const auto called = called_session_name(src, session_id); !called.empty()) return called;
    std::uint64_t open_turn = 0;
    std::vector<SyncedTranscriptEntry> entries;
    if (!read_session_transcript(src, session_id, open_turn, entries)) return {};
    for (const auto& entry : entries) {
        if (entry.kind != SyncedTranscriptKind::Person || entry.peer) continue;
        const auto text = trim_name_text(entry.text);
        if (text.empty() || text.front() == '/' || opening_prompt(text)) continue;
        auto name = short_session_name(text);
        if (!name.empty() && name != kOpeningPrompt) return name;
    }
    return {};
}

bool is_session_name_command(std::string_view prompt) {
    prompt = trim_name_text(prompt);
    return prompt.substr(0, prompt.find_first_of(kNameSpaces)) == "/name";
}

store::Status apply_session_name(const SubmitPromptRequest& req, store::Transaction& tx,
                                 CommandResult& res) {
    const auto text = trim_name_text(trim_name_text(req.prompt).substr(5));
    const auto own = tx.get(kKindSessionName, req.session_id);
    if (text == "clear") {
        if (own) return tx.erase(kKindSessionName, req.session_id);
    } else {
        const auto short_name = short_session_name(text);
        if (short_name.empty()) {
            res.accepted = false;
            res.code = static_cast<std::uint32_t>(Code::Refused);
            constexpr std::string_view why = "Session name must be valid text.";
            res.payload.assign(why.begin(), why.end());
            return store::Status::ok();
        }
        store::Bytes name(short_name.begin(), short_name.end());
        if (!own || own->value != name) return tx.put(kKindSessionName, req.session_id, std::move(name));
    }
    return store::Status::ok();
}

std::string hex16(std::uint64_t v) {
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
    return std::string(buf, 16u);
}

bool valid_session_id(std::string_view sid, std::size_t max_bytes) noexcept {
    if (sid.size() > max_bytes) return false;
    std::uint64_t parsed = 0;
    return parse_canonical_session_id(sid, parsed);
}

std::string make_outbox_store_key(std::uint64_t enqueue_seq, std::string_view request_id) {
    std::string key;
    key.reserve(2u + 16u + 1u + request_id.size());
    key += kOutboxEntryPrefix;
    key += hex16(enqueue_seq);
    key.push_back('/');
    key.append(request_id.data(), request_id.size());
    return key;
}

store::Bytes encode_u64_be(std::uint64_t v) {
    store::Writer w;
    w.u64(v);
    return w.take();
}

bool decode_u64_be(store::ByteSpan data, std::uint64_t& out) {
    store::Reader r(data);
    out = r.u64();
    return r.ok() && r.done();
}

}  // namespace

std::string session_name_as_kept(std::string_view text) { return short_session_name(text); }

std::string session_name_of_prompt(std::string_view prompt) {
    prompt = trim_name_text(prompt);
    if (prompt.empty() || prompt.front() == '/' || prompt == kOpeningPrompt) return {};
    const auto name = short_session_name(prompt);
    return name == kOpeningPrompt ? std::string() : name;
}

store::Status note_imported_session_names(store::Store& store) {
    for (const store::Record& rec : store.list(kImportedSessionFacts)) {
        if (store.get(kKindSessionCalled, rec.key)) continue;
        store::SchemaVersion version;
        store::AdditiveRecordView view;
        if (!store::AdditiveRecordView::parse(rec.value, version, view).is_ok()) continue;
        const std::string harness = view.str(4).value_or("");
        const std::string prompt = view.str(5).value_or("");
        if (harness.empty() && prompt.empty()) continue;
        const auto written = store.transact([&](store::Transaction& tx) {
            if (tx.get(kKindSessionCalled, rec.key)) return store::Status::ok();
            return tx.put(kKindSessionCalled, rec.key, encode_called_names(harness, prompt));
        });
        if (!written.is_ok()) return written;
    }
    return store::Status::ok();
}

bool parse_canonical_session_id(std::string_view sid, std::uint64_t& out_sid) noexcept {
    if (sid.empty() || sid.size() > 20u) return false;
    if (sid[0] < '1' || sid[0] > '9') return false;
    for (char ch : sid) {
        if (ch < '0' || ch > '9') return false;
    }
    std::uint64_t val = 0;
    const char* begin = sid.data();
    const char* end = sid.data() + sid.size();
    const auto [ptr, ec] = std::from_chars(begin, end, val);
    if (ec != std::errc{} || ptr != end || val == 0) return false;
    out_sid = val;
    return true;
}

std::string command_request_id(const SyncCommand& cmd) {
    return cmd.public_name.empty() ? make_prompt_request_id(cmd.client_id, cmd.client_epoch, cmd.cmd_seq)
                                   : make_prompt_request_id(cmd.public_name, 0, cmd.cmd_seq);
}

std::string make_prompt_request_id(std::string_view client_id,
                                   std::uint64_t client_epoch,
                                   std::uint64_t cmd_seq) {
    const std::string len_str = std::to_string(client_id.size());
    const std::string epoch_hex = hex16(client_epoch);
    const std::string seq_hex = hex16(cmd_seq);
    std::string out;
    out.reserve(len_str.size() + 1u + client_id.size() + 1u + 16u + 1u + 16u);
    out += len_str;
    out.push_back(':');
    out.append(client_id.data(), client_id.size());
    out.push_back(':');
    out += epoch_hex;
    out.push_back(':');
    out += seq_hex;
    return out;
}

std::string read_session_name(const store::Store& store, const std::string& session_id) {
    std::uint64_t sid = 0;
    if (!parse_canonical_session_id(session_id, sid)) return {};
    return effective_session_name(store.get(kKindSessionName, session_id), store, sid);
}

std::string read_replicated_session_name(const WindowSync& win, std::uint64_t session_id) {
    const auto key = std::to_string(session_id);
    const auto own = win.get(kKindSessionName, key);
    if (own && !own->value.empty()) return std::string(own->value.begin(), own->value.end());
    return effective_session_name(own, win, session_id);
}

store::Bytes encode_submit_prompt_payload(const SubmitPromptRequest& req) {
    store::Writer w;
    w.u16(kSubmitPromptFormatVersion);
    w.str(req.session_id);
    w.str(req.prompt);
    return w.take();
}

bool decode_submit_prompt_payload(store::ByteSpan data,
                                  SubmitPromptRequest& out,
                                  const PromptValidationLimits& limits) {
    store::Reader r(data);
    const std::uint16_t ver = r.u16();
    if (!r.ok() || ver != kSubmitPromptFormatVersion) return false;
    std::string sid = r.str();
    std::string prompt = r.str();
    if (!r.ok() || !r.done()) return false;
    if (!valid_session_id(sid, limits.max_session_id_bytes)) return false;
    if (prompt.empty() || prompt.size() > limits.max_prompt_bytes) return false;
    out.session_id = std::move(sid);
    out.prompt = std::move(prompt);
    return true;
}

store::Bytes encode_submit_prompt_ack(const SubmitPromptAck& ack) {
    store::Writer w;
    w.u16(kSubmitPromptFormatVersion);
    w.str(ack.request_id);
    w.u64(ack.enqueue_seq);
    return w.take();
}

bool decode_submit_prompt_ack(store::ByteSpan data, SubmitPromptAck& out) {
    store::Reader r(data);
    const std::uint16_t ver = r.u16();
    if (!r.ok() || ver != kSubmitPromptFormatVersion) return false;
    std::string req_id = r.str();
    const std::uint64_t seq = r.u64();
    if (!r.ok() || !r.done() || req_id.empty()) return false;
    out.request_id = std::move(req_id);
    out.enqueue_seq = seq;
    return true;
}

store::Bytes encode_session_status_record(const SessionStatusRecord& rec) {
    store::Writer w;
    w.u8(kSessionStatusFormatVersion);
    w.str(rec.session_id);
    w.u64(rec.open_turn_id);
    std::uint8_t flags = 0;
    if (rec.driver_alive) flags |= static_cast<std::uint8_t>(1u << 0);
    if (rec.driver_down) flags |= static_cast<std::uint8_t>(1u << 1);
    if (rec.sign_in_held) flags |= static_cast<std::uint8_t>(1u << 2);
    if (rec.credits_out) flags |= static_cast<std::uint8_t>(1u << 3);
    if (rec.has_terminal_error) flags |= static_cast<std::uint8_t>(1u << 4);
    if (rec.uncertain_dispatch) flags |= static_cast<std::uint8_t>(1u << 5);
    if (rec.last_exit_status.has_value()) flags |= static_cast<std::uint8_t>(1u << 6);
    w.u8(flags);
    const std::uint32_t exit_bits =
        rec.last_exit_status.has_value() ? static_cast<std::uint32_t>(*rec.last_exit_status) : 0u;
    w.u32(exit_bits);
    w.str(rec.error_code.size() <= kMaxStatusCodeBytes ? rec.error_code
                                                       : rec.error_code.substr(0, kMaxStatusCodeBytes));
    w.str(rec.error_message.size() <= kMaxStatusMessageBytes ? rec.error_message
                                                             : rec.error_message.substr(0, kMaxStatusMessageBytes));
    w.str(rec.uncertain_request_id);
    return w.take();
}

bool decode_session_status_record(store::ByteSpan data, SessionStatusRecord& out) {
    store::Reader r(data);
    const std::uint8_t ver = r.u8();
    if (!r.ok() || ver != kSessionStatusFormatVersion) return false;
    SessionStatusRecord tmp;
    tmp.session_id = r.str();
    tmp.open_turn_id = r.u64();
    const std::uint8_t flags = r.u8();
    const std::uint32_t exit_bits = r.u32();
    tmp.error_code = r.str();
    tmp.error_message = r.str();
    tmp.uncertain_request_id = r.str();
    if (!r.ok() || !r.done()) return false;
    if ((flags & static_cast<std::uint8_t>(1u << 7)) != 0) return false;
    if (!valid_session_id(tmp.session_id, kMaxPromptSessionIdBytes)) return false;
    if (tmp.error_code.size() > kMaxStatusCodeBytes || tmp.error_message.size() > kMaxStatusMessageBytes) {
        return false;
    }
    tmp.driver_alive = (flags & static_cast<std::uint8_t>(1u << 0)) != 0;
    tmp.driver_down = (flags & static_cast<std::uint8_t>(1u << 1)) != 0;
    tmp.sign_in_held = (flags & static_cast<std::uint8_t>(1u << 2)) != 0;
    tmp.credits_out = (flags & static_cast<std::uint8_t>(1u << 3)) != 0;
    tmp.has_terminal_error = (flags & static_cast<std::uint8_t>(1u << 4)) != 0;
    tmp.uncertain_dispatch = (flags & static_cast<std::uint8_t>(1u << 5)) != 0;
    if ((flags & static_cast<std::uint8_t>(1u << 6)) != 0) {
        tmp.last_exit_status = static_cast<std::int32_t>(exit_bits);
    }
    out = std::move(tmp);
    return true;
}

std::optional<SessionStatusRecord> read_replicated_session_status(const WindowSync& win,
                                                                  std::string_view session_id) {
    const auto rec = win.get(kKindSessionStatus, std::string(session_id));
    if (!rec.has_value()) return std::nullopt;
    SessionStatusRecord parsed;
    if (!decode_session_status_record(rec->value, parsed)) return std::nullopt;
    return parsed;
}

std::optional<SessionStatusRecord> read_replicated_session_status(const WindowSync& win,
                                                                  std::uint64_t session_id) {
    return read_replicated_session_status(win, std::to_string(session_id));
}

store::Status write_session_status_record(store::Store& store, const SessionStatusRecord& rec) {
    if (!valid_session_id(rec.session_id, kMaxPromptSessionIdBytes)) {
        return store::Status::refused("invalid session_id in SessionStatusRecord");
    }
    const store::Bytes encoded = encode_session_status_record(rec);
    return store.transact([&](store::Transaction& tx) -> store::Status {
        return tx.put(kKindSessionStatus, rec.session_id, encoded);
    });
}

bool read_replicated_session_transcript(const WindowSync& win,
                                        std::uint64_t session_id,
                                        std::uint64_t& out_open_turn_id,
                                        std::vector<SyncedTranscriptEntry>& out_entries) {
    return read_session_transcript(win, session_id, out_open_turn_id, out_entries);
}

constexpr std::uint8_t kPutBack = 2;    // beside the state, in its byte

store::Bytes encode_prompt_outbox_record(const PromptOutboxRecord& rec) {
    store::Writer w;
    w.u8(rec.action.empty() ? kPromptOutboxFormatVersion : kActionOutboxFormatVersion);
    w.u64(rec.enqueue_seq);
    w.u8(static_cast<std::uint8_t>(static_cast<std::uint8_t>(rec.state) | (rec.again ? kPutBack : 0u)));
    w.str(rec.request_id);
    w.str(rec.client_id);
    w.u64(rec.client_epoch);
    w.u64(rec.cmd_seq);
    w.str(rec.session_id);
    w.str(rec.prompt);
    if (!rec.action.empty()) w.str(rec.action);
    return w.take();
}

bool decode_prompt_outbox_record(store::ByteSpan data, PromptOutboxRecord& out) {
    store::Reader r(data);
    const std::uint8_t ver = r.u8();
    if (!r.ok() || (ver != kPromptOutboxFormatVersion && ver != kActionOutboxFormatVersion)) return false;
    PromptOutboxRecord tmp;
    tmp.enqueue_seq = r.u64();
    const std::uint8_t st = r.u8();
    if (st > (static_cast<std::uint8_t>(PromptOutboxState::Dispatching) | kPutBack)) return false;
    tmp.state = static_cast<PromptOutboxState>(st & ~kPutBack);
    tmp.again = (st & kPutBack) != 0;
    tmp.request_id = r.str();
    tmp.client_id = r.str();
    tmp.client_epoch = r.u64();
    tmp.cmd_seq = r.u64();
    tmp.session_id = r.str();
    tmp.prompt = r.str();
    const bool is_action = ver == kActionOutboxFormatVersion;
    if (is_action) tmp.action = r.str();
    if (!r.ok() || !r.done()) return false;
    if (tmp.request_id.empty() || tmp.client_id.empty() || tmp.cmd_seq == 0 ||
        !valid_session_id(tmp.session_id, kMaxPromptSessionIdBytes) ||
        (is_action ? tmp.action.empty() : tmp.prompt.empty())) {
        return false;
    }
    out = std::move(tmp);
    return true;
}

static store::Status enqueue_row_in_tx(store::Transaction& tx,
                                       const SyncCommand& cmd,
                                       const SubmitPromptRequest& req,
                                       const std::string& action,
                                       std::string& out_request_id,
                                       std::uint64_t* out_enqueue_seq = nullptr) {
    if (cmd.client_id.empty() || cmd.cmd_seq == 0) {
        return store::Status::refused("enqueue_prompt_in_tx: missing client_id or cmd_seq");
    }
    if (!valid_session_id(req.session_id, kMaxPromptSessionIdBytes) || (action.empty() && req.prompt.empty())) {
        return store::Status::refused("enqueue_prompt_in_tx: invalid session_id or prompt");
    }
    std::uint64_t next_seq = 1u;
    if (const auto seq_rec = tx.get(kKindPromptOutbox, kOutboxSeqKey); seq_rec.has_value()) {
        std::uint64_t cur = 0;
        if (!decode_u64_be(seq_rec->value, cur)) {
            return store::Status::failed("corrupt prompt outbox sequence counter");
        }
        next_seq = cur + 1u;
    }
    store::Status ss = tx.put(kKindPromptOutbox, kOutboxSeqKey, encode_u64_be(next_seq));
    if (!ss.is_ok()) return ss;

    out_request_id = command_request_id(cmd);
    PromptOutboxRecord rec;
    rec.enqueue_seq = next_seq;
    if (out_enqueue_seq) *out_enqueue_seq = next_seq;
    rec.state = PromptOutboxState::Queued;
    rec.request_id = out_request_id;
    rec.client_id = cmd.client_id;
    rec.client_epoch = cmd.client_epoch;
    rec.cmd_seq = cmd.cmd_seq;
    rec.session_id = req.session_id;
    rec.prompt = req.prompt;
    rec.action = action;
    rec.store_key = make_outbox_store_key(next_seq, out_request_id);
    return tx.put(kKindPromptOutbox, rec.store_key, encode_prompt_outbox_record(rec));
}

store::Status enqueue_prompt_in_tx(store::Transaction& tx,
                                   const SyncCommand& cmd,
                                   const SubmitPromptRequest& req,
                                   std::string& out_request_id,
                                   std::uint64_t* out_enqueue_seq) {
    return enqueue_row_in_tx(tx, cmd, req, {}, out_request_id, out_enqueue_seq);
}

store::Status enqueue_action_in_tx(store::Transaction& tx,
                                   const SyncCommand& cmd,
                                   const std::string& session_id,
                                   const std::string& text,
                                   std::string& out_request_id) {
    if (cmd.name.empty()) return store::Status::refused("enqueue_action_in_tx: no action");
    return enqueue_row_in_tx(tx, cmd, SubmitPromptRequest{session_id, text}, cmd.name, out_request_id);
}

ServerSync::CommandHandler make_submit_prompt_command_handler(PromptSessionValidator validator,
                                                              PromptValidationLimits limits,
                                                              ServerSync::CommandHandler fallback) {
    return [validator = std::move(validator), limits, fallback = std::move(fallback)](
               const SyncCommand& cmd, store::Transaction& tx, CommandResult& res) -> store::Status {
        if (cmd.name != kCmdSessionSubmitPrompt) {
            if (fallback) return fallback(cmd, tx, res);
            res.accepted = false;
            res.code = static_cast<std::uint32_t>(Code::Refused);
            const std::string why = "unknown sync command: " + cmd.name;
            res.payload.assign(why.begin(), why.end());
            return store::Status::ok();
        }
        if (!validator) {
            res.accepted = false;
            res.code = static_cast<std::uint32_t>(Code::Refused);
            const std::string why = "prompt session validator not configured";
            res.payload.assign(why.begin(), why.end());
            return store::Status::ok();
        }
        SubmitPromptRequest req;
        if (!decode_submit_prompt_payload(cmd.payload, req, limits)) {
            res.accepted = false;
            res.code = static_cast<std::uint32_t>(Code::Refused);
            const std::string why = "invalid session.submit_prompt payload";
            res.payload.assign(why.begin(), why.end());
            return store::Status::ok();
        }
        const Status vst = validator(cmd, req, tx);
        if (!vst.is_ok()) {
            res.accepted = false;
            res.code = static_cast<std::uint32_t>(vst.code);
            res.payload.assign(vst.message.begin(), vst.message.end());
            return store::Status::ok();
        }
        // /name with a name, or clear; /name alone is answered in the conversation, as any command is.
        if (is_session_name_command(req.prompt) && !trim_name_text(trim_name_text(req.prompt).substr(5)).empty()) {
            return apply_session_name(req, tx, res);
        }

        std::string request_id;
        std::uint64_t enqueue_seq = 0;
        store::Status es = enqueue_prompt_in_tx(tx, cmd, req, request_id, &enqueue_seq);
        if (!es.is_ok()) return es;

        res.accepted = true;
        res.code = static_cast<std::uint32_t>(Code::Ok);
        res.payload = encode_submit_prompt_ack(SubmitPromptAck{std::move(request_id), enqueue_seq});
        return store::Status::ok();
    };
}

store::Status recover_prompt_outbox(store::Store& store,
                                    const PromptUncertainFn& on_uncertain,
                                    std::size_t* out_uncertain_count,
                                    const PromptFateFn& fate) {
    if (out_uncertain_count) *out_uncertain_count = 0;
    const auto rows = store.list(kKindPromptOutbox, kOutboxEntryPrefix);
    std::vector<PromptOutboxRecord> uncertain;
    for (const auto& row : rows) {
        PromptOutboxRecord rec;
        if (!decode_prompt_outbox_record(row.value, rec)) {
            return store::Status::failed("corrupt prompt outbox record: " + row.key);
        }
        rec.store_key = row.key;
        if (rec.state != PromptOutboxState::Dispatching) continue;
        PromptFate went = !rec.action.empty() ? PromptFate::Again : fate ? fate(rec) : PromptFate::Uncertain;
        if (rec.action.empty() && went == PromptFate::Again && std::exchange(rec.again, true)) went = PromptFate::Uncertain;
        if (went == PromptFate::Taken) {
            if (const auto done = complete_dispatching_prompt(store, rec.store_key); !done.is_ok()) return done;
            continue;
        }
        if (went == PromptFate::Uncertain) {
            uncertain.push_back(std::move(rec));
            continue;
        }
        rec.state = PromptOutboxState::Queued;
        const store::Status again = store.transact([&](store::Transaction& tx) -> store::Status {
            return tx.put(kKindPromptOutbox, rec.store_key, encode_prompt_outbox_record(rec));
        });
        if (!again.is_ok()) return again;
    }
    if (uncertain.empty()) return store::Status::ok();

    std::size_t handled = 0;
    for (const auto& rec : uncertain) {
        // Callback runs OUTSIDE any A2 Store tx, BEFORE erasing the outbox row.
        if (on_uncertain) {
            store::Status cb_st = on_uncertain(rec);
            if (!cb_st.is_ok()) {
                if (out_uncertain_count) *out_uncertain_count = handled;
                return cb_st;
            }
        }
        store::Status er_st = complete_dispatching_prompt(store, rec.store_key);
        if (!er_st.is_ok()) {
            if (out_uncertain_count) *out_uncertain_count = handled;
            return er_st;
        }
        ++handled;
    }
    if (out_uncertain_count) *out_uncertain_count = handled;
    return store::Status::ok();
}

store::Status claim_next_queued_prompt(store::Store& store,
                                       std::optional<PromptOutboxRecord>& out_claimed, const PromptHoldFn& hold) {
    out_claimed.reset();
    const auto rows = store.list(kKindPromptOutbox, kOutboxEntryPrefix);
    for (const auto& row : rows) {
        PromptOutboxRecord rec;
        if (!decode_prompt_outbox_record(row.value, rec)) {
            return store::Status::failed("corrupt prompt outbox record: " + row.key);
        }
        rec.store_key = row.key;
        if (rec.state != PromptOutboxState::Queued || (hold && hold(rec))) continue;

        PromptOutboxRecord claimed;
        bool did_claim = false;
        store::Status tx_st = store.transact([&](store::Transaction& tx) -> store::Status {
            const auto cur = tx.get(kKindPromptOutbox, rec.store_key);
            if (!cur.has_value()) return store::Status::ok();
            PromptOutboxRecord fresh;
            if (!decode_prompt_outbox_record(cur->value, fresh)) {
                return store::Status::failed("corrupt prompt outbox record: " + rec.store_key);
            }
            if (fresh.state != PromptOutboxState::Queued) return store::Status::ok();
            fresh.store_key = rec.store_key;
            fresh.state = PromptOutboxState::Dispatching;
            store::Status ps = tx.put(kKindPromptOutbox, fresh.store_key, encode_prompt_outbox_record(fresh));
            if (!ps.is_ok()) return ps;
            claimed = std::move(fresh);
            did_claim = true;
            return store::Status::ok();
        });
        if (!tx_st.is_ok()) return tx_st;
        if (did_claim) {
            out_claimed = std::move(claimed);
            return store::Status::ok();
        }
    }
    return store::Status::ok();
}

store::Status waiting_prompts(store::Store& store, std::vector<PromptOutboxRecord>& out) {
    out.clear();
    for (const auto& row : store.list(kKindPromptOutbox, kOutboxEntryPrefix)) {
        PromptOutboxRecord rec;
        if (!decode_prompt_outbox_record(row.value, rec)) return store::Status::failed("corrupt prompt outbox record: " + row.key);
        rec.store_key = row.key;
        if (rec.state == PromptOutboxState::Queued && rec.action.empty()) out.push_back(std::move(rec));
    }
    return store::Status::ok();
}

// How far a session's prompts have come only grows: those an import held back were shown, and said so, before they were given.
static store::Status say_applied(store::Transaction& tx, const std::string& session_id, std::uint64_t place) {
    const auto was = tx.get(kKindSessionPromptsApplied, session_id);
    std::uint64_t applied = 0;
    if (was && decode_u64_be(was->value, applied) && applied >= place) return store::Status::ok();
    return tx.put(kKindSessionPromptsApplied, session_id, encode_u64_be(place));
}

store::Status complete_dispatching_prompt(store::Store& store, const std::string& store_key) {
    if (store_key.empty()) return store::Status::refused("complete_dispatching_prompt: empty key");
    return store.transact([&](store::Transaction& tx) -> store::Status {
        // With the row's end, the session's word of how far it has come: its outcome is already published.
        PromptOutboxRecord row;
        if (const auto held = tx.get(kKindPromptOutbox, store_key); held && decode_prompt_outbox_record(held->value, row)) {
            if (const auto said = say_applied(tx, row.session_id, row.enqueue_seq); !said.is_ok()) return said;
        }
        return tx.erase(kKindPromptOutbox, store_key);
    });
}

store::Status drain_prompt_outbox(store::Store& store,
                                  const PromptDispatchFn& dispatch_fn,
                                  const PromptOutcomeFn& on_outcome,
                                  std::size_t* out_dispatched,
                                  const PromptHoldFn& hold) {
    if (out_dispatched) *out_dispatched = 0;
    if (!dispatch_fn) return store::Status::refused("drain_prompt_outbox: null dispatch_fn");

    std::size_t count = 0;
    for (;;) {
        std::optional<PromptOutboxRecord> claimed;
        store::Status cs = claim_next_queued_prompt(store, claimed, hold);
        if (!cs.is_ok()) return cs;
        if (!claimed.has_value()) break;

        // External call runs strictly OUTSIDE any A2 Store transaction.
        const PromptDispatchOutcome outcome = dispatch_fn(*claimed);

        // Outcome callback runs OUTSIDE any A2 Store tx, BEFORE erasing the outbox row.
        if (on_outcome) {
            store::Status cb_st = on_outcome(*claimed, outcome);
            if (!cb_st.is_ok()) {
                if (out_dispatched) *out_dispatched = count;
                return cb_st;
            }
        }

        store::Status ds = complete_dispatching_prompt(store, claimed->store_key);
        if (!ds.is_ok()) {
            if (out_dispatched) *out_dispatched = count;
            return ds;
        }

        ++count;
    }
    if (out_dispatched) *out_dispatched = count;
    return store::Status::ok();
}

std::uint64_t read_prompts_applied(const WindowSync& win, std::uint64_t session_id) {
    const auto record = win.get(kKindSessionPromptsApplied, std::to_string(session_id));
    std::uint64_t applied = 0;
    return record && decode_u64_be(record->value, applied) ? applied : 0u;
}

bool decode_session_prompt_queue(store::ByteSpan bytes, std::vector<std::string>& out) {
    store::Reader reader(bytes);
    if (reader.u8() != 1u) return false;
    const auto count = reader.u32();
    if (!reader.ok() || count > bytes.size() / sizeof(std::uint32_t)) return false;
    std::vector<std::string> prompts;
    for (std::uint32_t i = 0; i < count; ++i) {
        auto text = reader.str();
        if (!reader.ok() || text.empty()) return false;
        prompts.push_back(std::move(text));
    }
    if (!reader.done()) return false;
    out = std::move(prompts);
    return true;
}

store::Status publish_session_projection(store::Store& store,
                                         const SessionProjectionInput& input,
                                         bool* out_changed,
                                         TranscriptLog* log) {
    if (out_changed) *out_changed = false;
    const std::string sid_str =
        input.session_id_str.empty() ? std::to_string(input.session_id) : input.session_id_str;
    std::uint64_t canonical_sid = 0;
    if (!parse_canonical_session_id(sid_str, canonical_sid) ||
        (input.session_id != 0 && input.session_id != canonical_sid)) {
        return store::Status::refused("publish_session_projection: invalid canonical session_id");
    }

    // The sealed entries become positions 1..N; the growing reply is the head's tail.
    std::vector<SyncedTranscriptEntry> tail;
    if (!input.growing_text.empty()) {
        SyncedTranscriptEntry growing;
        growing.turn_id = input.open_turn_id;
        growing.kind = SyncedTranscriptKind::Ai;
        growing.sealed = false;
        growing.continues = input.growing_continuing;
        growing.text = input.growing_text;
        growing.peer = input.growing_peer;
        tail.push_back(std::move(growing));
    }
    TranscriptLog one_shot;
    TranscriptLog& transcript = log ? *log : one_shot;
    TranscriptWrites writes;
    store::Status planned = transcript.plan(store, canonical_sid, input.open_turn_id, input.transcript_entries,
                                            tail, writes);
    if (!planned.is_ok()) return planned;

    SessionStatusRecord st;
    st.session_id = sid_str;
    st.open_turn_id = input.open_turn_id;
    st.driver_alive = input.driver_alive;
    st.driver_down = input.driver_down;
    st.sign_in_held = input.sign_in_held;
    st.credits_out = input.credits_out;
    st.has_terminal_error = input.last_turn_errored || input.uncertain_dispatch;
    st.uncertain_dispatch = input.uncertain_dispatch;
    st.last_exit_status = input.last_exit_status;
    st.error_code = input.last_error_code;
    st.error_message = input.last_error_message;
    st.uncertain_request_id = input.uncertain_request_id;
    const store::Bytes status_bytes = encode_session_status_record(st);

    store::Writer queue;
    queue.u8(1u);
    queue.u32(static_cast<std::uint32_t>(input.queued_person_prompts.size()));
    for (const auto& prompt : input.queued_person_prompts) queue.str(prompt);
    const auto prev_queue = store.get(kKindSessionPromptQueue, sid_str);
    const bool queue_same = input.queued_person_prompts.empty()
        ? !prev_queue.has_value() : prev_queue.has_value() && prev_queue->value == queue.out();
    const auto prev_st = store.get(kKindSessionStatus, sid_str);
    const bool tx_same = writes.empty();
    const bool st_same = prev_st.has_value() && prev_st->value == status_bytes;
    std::uint64_t applied = 0;
    const auto prev_applied = input.prompts_applied == 0 ? std::nullopt : store.get(kKindSessionPromptsApplied, sid_str);
    const bool applied_same = input.prompts_applied == 0 ||
                              (prev_applied && decode_u64_be(prev_applied->value, applied) && applied >= input.prompts_applied);
    if (tx_same && st_same && queue_same && applied_same) {
        transcript.settle(store, canonical_sid, true);
        return store::Status::ok();
    }

    store::Status commit_st = store.transact([&](store::Transaction& tx) -> store::Status {
        if (!tx_same) {
            store::Status s1 = TranscriptLog::stage(tx, canonical_sid, writes);
            if (!s1.is_ok()) return s1;
        }
        if (!st_same) {
            store::Status s2 = tx.put(kKindSessionStatus, sid_str, status_bytes);
            if (!s2.is_ok()) return s2;
        }
        if (!applied_same) {
            if (const auto said = say_applied(tx, sid_str, input.prompts_applied); !said.is_ok()) return said;
        }
        if (!queue_same) {
            return input.queued_person_prompts.empty() ? tx.erase(kKindSessionPromptQueue, sid_str)
                : tx.put(kKindSessionPromptQueue, sid_str, queue.out());
        }
        return store::Status::ok();
    });
    transcript.settle(store, canonical_sid, commit_st.is_ok());
    if (commit_st.is_ok() && out_changed) *out_changed = true;
    return commit_st;
}

}  // namespace nexus::app::sync
