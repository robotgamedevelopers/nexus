#include "app/engine/script_reload.h"

#include <utility>

namespace nexus::app::engine {

namespace {

// The work's payload when it ran to its end; any other payload is the coordinator's word that it did not.
constexpr char kPrepared[] = "prepared";
// The job's seat: no AI is named so (a name has no parentheses), so no AI's stop touches it.
constexpr char kJobSeat[] = "(scripts)";
constexpr char kJobTool[] = "script compile";

}  // namespace

struct ScriptReloader::Slot {
    starlark::PreparedReload prepared;
};

ScriptReloader::ScriptReloader(starlark::StarlarkHost& host, std::string root,
                               std::shared_ptr<AsyncJobCoordinator> jobs, Answer on_installed, Clock now_ms)
    : host_(host),
      root_(std::move(root)),
      jobs_(std::move(jobs)),
      on_installed_(std::move(on_installed)),
      now_ms_(std::move(now_ms)),
      alive_(std::make_shared<char>(0)) {
    if (jobs_) own_conn_ = jobs_->ensure_connection(kScriptReloadConnectionId);
}

// A job still running keeps running; its completion finds this reloader gone and does nothing. The host
// must outlive it: the owner shuts the coordinator down (which joins its workers) before the host goes.
ScriptReloader::~ScriptReloader() = default;

ScriptReloadAnswer ScriptReloader::settled() const {
    ScriptReloadAnswer a;
    a.result.error = host_.last_error();
    a.result.ok = a.result.error.empty();
    if (const auto live = host_.live_bundle()) {
        a.result.generation = live->generation();
        a.result.module_count = live->module_count();
        a.result.test_count = live->test_count();
    }
    return a;
}

bool ScriptReloader::take_installed_new() {
    const bool was = installed_new_;
    installed_new_ = false;
    return was;
}

bool ScriptReloader::request(AsyncConnectionTag conn, Answer answer) {
    if (phase_ == Phase::compiling) {
        // The running compile may have read the tree before this request: it is answered after the next look.
        again_ = true;
        if (answer) next_.push_back(Waiter{conn, std::move(answer)});
        return false;
    }
    if (!host_.game_tree_needs_reload(root_)) return true;
    if (answer) current_.push_back(Waiter{conn, std::move(answer)});
    std::vector<Waiter> refused;
    if (!start(refused)) {
        ScriptReloadAnswer why = settled();
        why.result.ok = false;
        why.result.error = refused_why_;
        answer_all(refused, why);
    }
    return false;
}

bool ScriptReloader::start(std::vector<Waiter>& refused) {
    auto slot = std::make_shared<Slot>();
    AsyncJobSpec spec;
    spec.ai_name = kJobSeat;
    spec.session_id = "0";
    spec.conn = own_conn_;
    spec.tool_name = kJobTool;
    spec.started_at_ms = now_ms_ ? now_ms_() : 0;
    spec.work = [host = &host_, root = root_, slot](const std::atomic<bool>&) -> std::string {
        slot->prepared = host->prepare_game_tree_reload(root);
        return kPrepared;
    };
    std::weak_ptr<char> alive = alive_;
    spec.on_reply = [this, alive, slot](std::string kind) {
        if (alive.expired()) return;
        finished(slot, kind);
    };
    spec.make_error_reply = [](const std::string& err) { return "the script compile failed to run: " + err; };
    spec.make_cancel_reply = []() { return std::string("the script compile was cancelled"); };
    spec.make_timeout_reply = []() { return std::string("the script compile was cut at its deadline"); };
    spec.make_stop_reply = []() { return std::string("the script compile was stopped"); };

    std::uint64_t id = 0;
    const core::platform::Status st =
        jobs_ ? jobs_->submit(std::move(spec), &id)
              : core::platform::Status{core::platform::Code::closed, 0, "no job coordinator"};
    if (!st.ok()) {
        refused = std::move(current_);
        current_.clear();
        refused_why_ = "the script compile could not start: " + st.what;
        return false;
    }
    phase_ = Phase::compiling;
    job_id_ = id;
    ++compiles_started_;
    return true;
}

void ScriptReloader::finished(const std::shared_ptr<Slot>& slot, const std::string& kind) {
    phase_ = Phase::idle;
    job_id_ = 0;
    std::vector<Waiter> done = std::move(current_);
    current_.clear();
    bool look = again_;
    again_ = false;

    ScriptReloadAnswer ans;
    if (kind == kPrepared) {
        bool changed = false;
        bool stale = false;
        ans.result = host_.publish_prepared(std::move(slot->prepared), &changed, &stale, &ans.went_live);
        ans.changed = changed;
        if (stale) {
            // Overtaken by another load of the host: nothing changed, and its waiters need the next look.
            look = true;
            for (auto& w : next_) done.push_back(std::move(w));
            next_ = std::move(done);
            done.clear();
        } else {
            if (on_installed_) on_installed_(ans);
            if (changed) installed_new_ = true;
        }
    } else {
        // The job did not run to its end: nothing changed.
        ans = settled();
        ans.result.ok = false;
        ans.result.error = kind;
    }

    std::vector<Waiter> after;
    ScriptReloadAnswer after_ans;
    if (look) {
        std::vector<Waiter> pending = std::move(next_);
        next_.clear();
        if (host_.game_tree_needs_reload(root_)) {
            current_ = std::move(pending);
            if (!start(after)) {
                after_ans = settled();
                after_ans.result.ok = false;
                after_ans.result.error = refused_why_;
            }
        } else {
            after = std::move(pending);
            after_ans = settled();
        }
    }
    // Answers last: one may ask again, and finds the state settled.
    answer_all(done, ans);
    answer_all(after, after_ans);
}

void ScriptReloader::answer_all(std::vector<Waiter>& waiters, const ScriptReloadAnswer& ans) const {
    for (auto& w : waiters) {
        if (!w.answer) continue;
        if (w.conn.generation != 0 && !(jobs_ && jobs_->is_connection_active(w.conn))) continue;
        w.answer(ans);
    }
    waiters.clear();
}

}  // namespace nexus::app::engine
