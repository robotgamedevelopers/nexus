// A nexus_* tool's answer too large for one turn (app/broker/long_answer.h), on its way to the harness that asked. The file
// is written by an async job, never on the loop, and the harness is answered when the job ends.
#include "app/broker/long_answer.h"
#include "app/engine/engine.h"

#include <iterator>
#include <memory>
#include <utility>

namespace nexus::app::engine {

using core::platform::Code;
using core::platform::Status;

bool UnifiedServerEngine::hold_long_answer(AsyncConnectionTag conn, const broker::CallerContext& caller,
                                           const std::string& tool, std::string& said, const broker::McpServer::Reply& reply) {
    if (said.size() <= broker::kLongAnswerBytes || long_answers_whole_) return false;
    const auto whole = std::make_shared<const std::string>(std::exchange(said, {}));
    // What the file holds is what the harness would be told: nothing the vault names. The jobs end before the redactor goes.
    const auto fit = [whole, tool, redactor = shared_redactor_.get()](broker::LongAnswerFiles* files, const std::string& why) {
        return broker::fit_long_answer(redactor != nullptr ? redactor->scrub(*whole) : *whole, tool, files, why);
    };

    const auto* tab = drivers_ ? drivers_->session(caller.session_id) : nullptr;
    const std::string work_dir = tab != nullptr && tab->config.ai_name == caller.ai_name ? tab->config.project_dir : std::string();
    std::shared_ptr<broker::LongAnswerFiles>& kept = long_answers_[caller.session_id];
    if (!kept || kept->work_dir() != work_dir) {
        kept = std::make_shared<broker::LongAnswerFiles>(work_dir);
        for (auto it = long_answers_.begin(); it != long_answers_.end();) {  // a session that is gone
            const bool gone = it->first != caller.session_id && drivers_ && drivers_->session(it->first) == nullptr;
            it = gone ? long_answers_.erase(it) : std::next(it);
        }
    }

    const auto unkept = [fit](const std::string& why) { return fit(nullptr, why); };
    AsyncJobSpec spec;
    spec.ai_name = caller.ai_name;
    spec.session_id = caller.session_id;
    spec.conn = conn;
    spec.tool_name = tool;
    spec.started_at_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
    spec.work = [fit, files = kept](const std::atomic<bool>&) { return fit(files.get(), {}); };
    spec.on_reply = reply;
    spec.make_cancel_reply = [unkept] { return unkept("its writing was cancelled"); };
    spec.make_stop_reply = [unkept] { return unkept("the AI was stopped"); };
    spec.make_error_reply = unkept;
    const auto jobs = shared_async_jobs();
    const Status st = jobs ? jobs->submit(std::move(spec)) : Status{Code::closed, 0, "async jobs not open"};
    if (!st.ok()) reply(unkept(st.what));
    return true;
}

}  // namespace nexus::app::engine
