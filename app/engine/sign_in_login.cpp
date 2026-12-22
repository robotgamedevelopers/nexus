#include "app/engine/sign_in_login.h"

#include <utility>

namespace nexus::app::engine {

const char* login_phase_name(LoginPhase phase) noexcept {
    switch (phase) {
        case LoginPhase::Started: return "started";
        case LoginPhase::Output: return "output";
        case LoginPhase::Landed: return "landed";
        case LoginPhase::Failed: return "failed";
        case LoginPhase::Cancelled: return "cancelled";
    }
    return "failed";
}

SignInLogins::SignInLogins(Hooks hooks) : hooks_(std::move(hooks)) {}

SignInLogins::Begun SignInLogins::start(LoginStart start, std::string* why) {
    if (const auto it = runs_.find(start.account); it != runs_.end() && login_phase_live(it->second.phase)) {
        return Begun::AlreadyRunning;
    }
    LoginRun run;
    run.id = next_id_++;
    run.account = start.account;
    run.provider = start.provider;
    run.ai_name = start.ai_name;
    run.session_id = start.session_id;
    run.conn = start.conn;
    run.phase = LoginPhase::Started;

    if (!hooks_.submit) {
        run.phase = LoginPhase::Failed;
        runs_[run.account] = std::move(run);
        if (why) *why = "no-runner";
        return Begun::Refused;
    }

    WalledRunRequest req;
    req.caller_ai = start.ai_name;
    req.conn = start.conn;
    req.tool_name = std::string(kToolName);
    req.mode = WalledRunMode::SeatWorkspace;
    req.argv = std::move(start.argv);
    req.server_env = std::move(start.server_env);
    // The vendor's sign-in reaches its own service, as the session's driver does (and no further).
    req.inherit_session_net_tcp = true;
    req.timeout_ms = start.timeout_ms;
    const std::uint64_t id = run.id;
    req.on_output = [this, id](WalledStreamKind, std::string_view chunk) { on_chunk(id, chunk); };

    // Recorded before the submit: the runner answers on the loop, never from inside submit, but a run is known first.
    const std::string account = run.account;
    runs_[account] = std::move(run);
    std::uint64_t job_id = 0;
    const core::platform::Status st =
        hooks_.submit(std::move(req), [this, id](WalledRunResult r) { on_done(id, std::move(r)); }, &job_id);
    LoginRun& recorded = runs_[account];
    if (!st.ok()) {
        recorded.phase = LoginPhase::Failed;
        if (why) *why = st.what;
        return Begun::Refused;
    }
    recorded.job_id = job_id;
    return Begun::Started;
}

bool SignInLogins::cancel(std::string_view account) {
    const auto it = runs_.find(account);
    if (it == runs_.end() || !login_phase_live(it->second.phase) || !hooks_.cancel_job) return false;
    return hooks_.cancel_job(it->second.job_id);
}

const LoginRun* SignInLogins::run(std::string_view account) const {
    const auto it = runs_.find(account);
    return it == runs_.end() ? nullptr : &it->second;
}

LoginRun* SignInLogins::find(std::uint64_t id) {
    for (auto& [account, run] : runs_) {
        if (run.id == id) return &run;
    }
    return nullptr;
}

void SignInLogins::on_chunk(std::uint64_t id, std::string_view chunk) {
    LoginRun* run = find(id);
    if (run == nullptr || !login_phase_live(run->phase)) return;
    std::string& buf = partial_[id];
    buf.append(chunk.data(), chunk.size());
    std::size_t start = 0;
    for (std::size_t nl = buf.find('\n'); nl != std::string::npos; nl = buf.find('\n', start)) {
        const std::string line = buf.substr(start, nl - start);
        start = nl + 1;
        run->phase = LoginPhase::Output;
        ++run->lines;
        if (hooks_.output) hooks_.output(*run, line);
        run = find(id);  // the hook may not end the run, but the map is the truth
        if (run == nullptr) break;
    }
    buf.erase(0, start);
}

void SignInLogins::on_done(std::uint64_t id, WalledRunResult result) {
    LoginRun* run = find(id);
    if (run == nullptr || !login_phase_live(run->phase)) return;
    // The last line, printed without its newline, is still the person's to see.
    if (auto p = partial_.find(id); p != partial_.end()) {
        if (!p->second.empty()) {
            run->phase = LoginPhase::Output;
            ++run->lines;
            if (hooks_.output) hooks_.output(*run, p->second);
        }
        partial_.erase(p);
        run = find(id);
        if (run == nullptr) return;
    }
    if (result.ok) {
        run->phase = LoginPhase::Landed;
    } else if (result.cancelled) {
        run->phase = LoginPhase::Cancelled;
    } else {
        run->phase = LoginPhase::Failed;
    }
    if (hooks_.ended) hooks_.ended(*run, result);
}

}  // namespace nexus::app::engine
