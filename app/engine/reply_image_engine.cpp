// The engine's answer to a blob the window asks for and the server does not hold: a reply image
// (`reply-image:<session>:<path>`, app/sync/reply_image_id.h). The window is a client and its blob id is
// not trusted: the session must be one this window may show, and the file is read only from that
// session's project directory, without the home's login folders, the session's keep-out directories, its
// account's home, the server's state, or another AI's directory inside it (app/engine/reply_image.h).
// The read runs as an async job, off the engine's loop; it ends in answer_blob or refuse_blob.
#include "app/engine/engine.h"
#include "app/engine/reply_image.h"
#include "reply_image_id.h"

#include <cstdlib>
#include <memory>

#if !defined(_WIN32)
#include <pwd.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {
namespace {

// The person's login home, whose login folders no reply image comes from.
std::string login_home() {
    if (const char* home = std::getenv("HOME"); home != nullptr && home[0] == '/') return home;
#if !defined(_WIN32)
    struct passwd pwd{};
    struct passwd* res = nullptr;
    char buf[4096];
    if (::getpwuid_r(::geteuid(), &pwd, buf, sizeof(buf), &res) == 0 && res != nullptr && res->pw_dir != nullptr &&
        res->pw_dir[0] == '/') {
        return res->pw_dir;
    }
#endif
    return {};
}

bool strictly_under(const std::string& path, const std::string& root) {
    return !root.empty() && path.size() > root.size() + 1 && path.compare(0, root.size(), root) == 0 &&
           (root.back() == '/' || path[root.size()] == '/');
}

sync::ServerSync::BlobResolution refuse(std::string code) {
    sync::ServerSync::BlobResolution r;
    r.refusal = std::move(code);
    return r;
}

}  // namespace

sync::ServerSync::BlobResolution UnifiedServerEngine::resolve_window_blob(std::uint64_t window, const std::string& blob_id) {
    std::string sid, path;
    if (!sync::parse_reply_image_blob_id(blob_id, sid, path)) return refuse("not-found");
    // Only a session this window may show: the same gate its prompts pass (window_session_allowed).
    if (!drivers_ || !window_session_allowed(sid, window_prompt_routes())) return refuse("unknown-session");
    std::string code;
    if (!reply_image_path_shape(path, &code)) return refuse(code);
    const drivers::SessionSnapshot* snap = drivers_->session(sid);
    if (snap == nullptr) return refuse("unknown-session");
    const drivers::SessionConfig& config = snap->config;
    if (config.project_dir.empty() || config.project_dir[0] != '/' || config.project_dir == "/") {
        return refuse("no-project");
    }

    ReplyImageScope scope;
    scope.roots.push_back(config.project_dir);
    scope.denied = home_login_folders(login_home());
    for (const auto& keep_out : config.keep_out) scope.denied.push_back(keep_out);
    if (!config.account_home.empty()) scope.denied.push_back(config.account_home);
    // The server's own state, unless the project is inside it (a project under state/work holds nothing of it).
    if (!cfg_.state_dir.empty() && !strictly_under(config.project_dir, cfg_.state_dir)) {
        scope.denied.push_back(cfg_.state_dir);
    }
    // Another AI's directory inside this one is that AI's, not this session's.
    for (const std::string& other : drivers_->session_ids()) {
        const drivers::SessionSnapshot* o = drivers_->session(other);
        if (o == nullptr || o->config.ai_name == config.ai_name) continue;
        if (strictly_under(o->config.project_dir, config.project_dir)) scope.denied.push_back(o->config.project_dir);
    }

    const auto jobs = shared_async_jobs();
    if (!jobs) return refuse("unreadable");
    auto read = std::make_shared<ReplyImageRead>();
    AsyncJobSpec spec;
    // The person's window asks, not the AI: a stopped AI's images still show.
    spec.ai_name = "window";
    spec.session_id = sid;
    spec.conn = default_async_conn_;
    spec.tool_name = "reply-image";
    spec.started_at_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
    spec.work = [scope = std::move(scope), path, read](const std::atomic<bool>&) {
        *read = read_reply_image(scope, path);
        return std::string("ok");
    };
    spec.on_reply = [this, window, blob_id, read](std::string outcome) {
        sync::ServerSync* const asker = window_sync(window);
        if (asker == nullptr) return;
        if (outcome == "ok" && read->ok) {
            (void)asker->answer_blob(blob_id, store::ByteSpan(read->bytes));
            return;
        }
        // The reason on the wire: the code, then a space and its detail when it has one (a size, an extent,
        // the denied folder), for the words (scripts/views/reply_images.star reply_image_refusal_text).
        std::string reason = outcome == "ok" ? read->refusal : std::string("unreadable");
        if (outcome == "ok" && !read->detail.empty()) reason += " " + read->detail;
        (void)asker->refuse_blob(blob_id, reason);
    };
    if (!jobs->submit(std::move(spec)).ok()) return refuse("unreadable");
    sync::ServerSync::BlobResolution later;
    later.later = true;
    return later;
}

}  // namespace nexus::app::engine
