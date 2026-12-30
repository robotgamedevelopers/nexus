#include "session_action.h"

#include <utility>

namespace nexus::app::sync {
namespace {

store::Status refuse(CommandResult& res, Code code, const std::string& why) {
    res.accepted = false;
    res.code = static_cast<std::uint32_t>(code);
    res.payload.assign(why.begin(), why.end());
    return store::Status::ok();
}

bool carries_text(std::string_view command) noexcept {
    return command == kCmdSessionSetModel || command == kCmdSessionSetEffort ||
           command == kCmdSessionSetAccount || command == kCmdSessionOpening;
}

}  // namespace

bool is_session_action(std::string_view command) noexcept {
    return command == kCmdSessionStop || command == kCmdSessionTakeQueue || command == kCmdSessionClose ||
           command == kCmdSessionLoad || carries_text(command);
}

store::Bytes encode_session_action_payload(const SessionActionRequest& req) {
    store::Writer w;
    w.u16(kSessionActionFormatVersion);
    w.str(req.session_id);
    w.str(req.text);
    return w.take();
}

bool decode_session_action_payload(std::string_view command, store::ByteSpan data, SessionActionRequest& out) {
    store::Reader r(data);
    const std::uint16_t version = r.u16();
    if (!r.ok() || version != kSessionActionFormatVersion) return false;
    SessionActionRequest req;
    req.session_id = r.str();
    req.text = r.str();
    std::uint64_t sid = 0;
    if (!r.ok() || !r.done() || !parse_canonical_session_id(req.session_id, sid)) return false;
    if (req.text.size() > kMaxPromptBytes || (!req.text.empty() && !carries_text(command))) return false;
    out = std::move(req);
    return true;
}

store::Bytes encode_new_session_payload(const NewSessionRequest& req) {
    store::Writer w;
    w.u16(kSessionActionFormatVersion);
    w.str(req.ai);
    w.str(req.like);
    w.str(req.name);
    w.str(req.opening);
    return w.take();
}

bool decode_new_session_payload(store::ByteSpan data, NewSessionRequest& out) {
    store::Reader r(data);
    const std::uint16_t version = r.u16();
    if (!r.ok() || version != kSessionActionFormatVersion) return false;
    NewSessionRequest req;
    req.ai = r.str();
    req.like = r.str();
    const std::string name = r.str();
    req.opening = r.str();
    std::uint64_t sid = 0;
    if (!r.ok() || !r.done() || req.ai.empty() || (!req.like.empty() && !parse_canonical_session_id(req.like, sid)) ||
        req.opening.size() > kMaxPromptBytes || name.size() > kMaxPromptBytes) return false;
    req.name = session_name_as_kept(name);
    if (!name.empty() && req.name.empty()) return false;
    out = std::move(req);
    return true;
}

ServerSync::CommandHandler make_session_action_command_handler(PromptSessionValidator validator,
                                                               ServerSync::CommandHandler fallback) {
    return [validator = std::move(validator), fallback = std::move(fallback)](
               const SyncCommand& cmd, store::Transaction& tx, CommandResult& res) -> store::Status {
        if (!is_session_action(cmd.name)) {
            if (fallback) return fallback(cmd, tx, res);
            return refuse(res, Code::Refused, "unknown sync command: " + cmd.name);
        }
        if (!validator) return refuse(res, Code::Refused, "session validator not configured");
        SessionActionRequest req;
        if (!decode_session_action_payload(cmd.name, cmd.payload, req)) {
            return refuse(res, Code::Refused, "invalid " + cmd.name + " payload");
        }
        const Status allowed = validator(cmd, SubmitPromptRequest{req.session_id, req.text}, tx);
        if (!allowed.is_ok()) return refuse(res, allowed.code, allowed.message);
        std::string request_id;
        std::uint64_t place = 0;
        const store::Status queued = enqueue_action_in_tx(tx, cmd, req.session_id, req.text, request_id, &place);
        if (!queued.is_ok()) return queued;
        res.payload = encode_submit_prompt_ack(SubmitPromptAck{std::move(request_id), place});
        return store::Status::ok();
    };
}

}  // namespace nexus::app::sync
