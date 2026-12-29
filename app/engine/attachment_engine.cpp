// The engine's answer to an attachment the window sent whole (ServerSync's upload receiver). The window is a
// client and nothing in the upload is trusted: the session must be one this window may show (the same gate its
// prompts pass), the name must be one v1's receiver took, and the file goes only into that session's working
// directory, under incoming/ (app/engine/attachment_receive.h). The write runs as an async job, off the engine's
// loop; it ends in place_upload or refuse_upload.
#include "app/engine/attachment_receive.h"
#include "app/engine/engine.h"

#include <memory>

namespace nexus::app::engine {
namespace {

sync::ServerSync::UploadDecision refuse(std::string code) {
    sync::ServerSync::UploadDecision d;
    d.refusal = std::move(code);
    return d;
}

}  // namespace

sync::ServerSync::UploadDecision UnifiedServerEngine::receive_window_upload(std::uint64_t window, sync::ServerSync::Upload upload) {
    const std::string sid = upload.session;
    if (!drivers_ || !window_session_allowed(sid, window_prompt_routes())) return refuse("unknown-session");
    if (!attachment_name_ok(upload.name)) return refuse("bad-name");
    if (upload.bytes.size() > kMaxAttachmentBytes) return refuse("too-large");
    const drivers::SessionSnapshot* snap = drivers_->session(sid);
    if (snap == nullptr) return refuse("unknown-session");
    const std::string& working = snap->config.project_dir;
    if (working.empty()) return refuse("no-workspace");
    if (working[0] != '/') return refuse("workspace-not-absolute");

    const auto jobs = shared_async_jobs();
    if (!jobs) return refuse("unwritable");
    auto placed = std::make_shared<AttachmentPlacement>();
    AsyncJobSpec spec;
    // The person's window sends it, not the AI.
    spec.ai_name = "window";
    spec.session_id = sid;
    spec.conn = default_async_conn_;
    spec.tool_name = "attachment";
    spec.started_at_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
    spec.work = [working, name = upload.name, bytes = std::make_shared<std::vector<std::uint8_t>>(
                                                  std::move(upload.bytes)),
                 placed](const std::atomic<bool>&) {
        AttachmentTarget target;
        target.working_dir = working;
        *placed = place_attachment(target, name, *bytes);
        return std::string("ok");
    };
    // Answered by its ticket: the link, and the window with its ids, may be another by the time the job ends.
    spec.on_reply = [this, window, ticket = upload.ticket, placed](std::string outcome) {
        sync::ServerSync* const asker = window_sync(window);
        if (asker == nullptr) return;
        if (outcome == "ok" && placed->ok) {
            (void)asker->place_upload(ticket, placed->path);
            return;
        }
        // The reason on the wire: the code, then a space and the system's words when it has them, for the
        // person's sentence (scripts/views/attachments.star attachment_upload_failed_text).
        std::string reason = outcome == "ok" ? placed->refusal : std::string("unwritable");
        if (outcome == "ok" && !placed->detail.empty()) reason += " " + placed->detail;
        (void)asker->refuse_upload(ticket, reason);
    };
    if (!jobs->submit(std::move(spec)).ok()) return refuse("unwritable");
    sync::ServerSync::UploadDecision later;
    later.later = true;
    return later;
}

}  // namespace nexus::app::engine
