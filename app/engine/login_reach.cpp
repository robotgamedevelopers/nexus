// A login refused in words that may be the network's (app/drivers/sign_in.cpp ask_login_reach): the harness's own log and
// the provider's sign-in host are looked at on a job's worker, and the answer goes back on the loop.
#include "app/drivers/login_words.h"
#include "app/engine/engine.h"
#include "app/outbound/reach.h"

#include <memory>

namespace nexus::app::engine {

void UnifiedServerEngine::open_login_reach() {
    drivers_->set_login_reach([this](const drivers::SessionConfig& cfg, std::uint64_t check, std::uint64_t since_ms) {
        const auto jobs = shared_async_jobs();
        const auto host = drivers::login_host(cfg.harness);
        if (!jobs || !host) return false;
        const std::uint64_t now_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
        AsyncJobSpec spec;
        spec.ai_name = "server";
        spec.conn = default_async_conn_;
        spec.tool_name = "login-reach";
        spec.started_at_ms = now_ms;
        // The name's lookup has no bound of its own: past v1's 3 seconds the answer is that it timed out.
        spec.deadline_ms = now_ms + outbound::kReachMs + 500;
        auto why = std::make_shared<std::string>();
        spec.work = [why, probe = cfg_.login_reach_override, name = std::string(host->host),
                     log = host->log_dir.empty() || since_ms == 0 || cfg.account_home.empty()
                               ? std::string()
                               : cfg.account_home + "/" + std::string(host->log_dir),
                     since_ms](const std::atomic<bool>& cancel) {
            if (!log.empty()) {
                if (const auto sign = drivers::login_network_sign(outbound::recent_log_text(log, since_ms))) *why = *sign;
            }
            if (why->empty()) *why = probe ? probe(name) : outbound::unreachable_cause(name, 443, outbound::kReachMs, cancel);
            return std::string("ok");
        };
        spec.make_timeout_reply = [] { return std::string("late"); };
        // The worker may still be in a lookup when the answer is that it is late: what it writes is then not read.
        spec.on_reply = [this, why, check, session = cfg.session_id](std::string outcome) {
            if (!drivers_) return;
            const std::string cause = outcome == "ok" ? *why : std::string("the connection timed out");
            (void)drivers_->login_reach_answer(session, check, cause, bus_clock_ ? bus_clock_->now_ms() : 0ULL);
        };
        return jobs->submit(std::move(spec)).ok();
    });
}

}  // namespace nexus::app::engine
