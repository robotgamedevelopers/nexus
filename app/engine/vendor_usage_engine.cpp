// The engine's half of a look at a Codex or an Antigravity account's usage (vendor_usage.h): what is asked of the loop
// before it, and what its end does.
#include "app/engine/claude_desk.h"
#include "app/engine/engine.h"
#include "app/engine/vendor_usage.h"

#include <chrono>
#include <cstdio>
#include <memory>
#include <optional>
#include <utility>

namespace nexus::app::engine {

namespace {
void log(const std::string& account, const std::string& text) {
    std::fprintf(stderr, "nexus engine: account %s: usage lookup %s\n", account.c_str(), text.c_str());
}
}  // namespace

void UnifiedServerEngine::begin_vendor_usage(const std::string& sid, std::uint64_t now_ms) {
    ClaudeRenewalDesk& desk = *claude_desk_;
    const drivers::SessionConfig config = drivers_->session(sid)->config;
    const std::string account = config.account;
    const auto over = [&](const std::string& why) {
        log(account, "not run: " + why);
        answer_usage(desk.asks.over(account, std::nullopt));
    };
    if (drivers_->account_signed_out(account)) return over("the account is signed out");
    if (config.account_home.empty() || !login_there(config.account_home, config.harness)) return over("the account has no login");
    const auto jobs = shared_async_jobs();
    if (!jobs || desk.stopping.load()) return over("the server is closing");

    struct Lookup {
        VendorLook look;
        std::unique_ptr<drivers::ProcessHost> host;     // its own: a driver's is the loop's
        VendorUsage got;
    };
    auto lookup = std::make_shared<Lookup>();
    lookup->got.why = "it was cut";
    lookup->look.home = config.account_home;
    lookup->look.cloud = desk.cloud;
    lookup->look.now_s = now_ms / 1000;
    lookup->look.host = cfg_.driver_process_host_override;
    if (lookup->look.host == nullptr) {
        lookup->host = drivers::make_os_process_host();
        lookup->look.host = lookup->host.get();
    }
    lookup->look.clock_ms = [] {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              std::chrono::steady_clock::now().time_since_epoch())
                                              .count());
    };
    auto launch = std::make_shared<drivers::LookLaunch>();
    if (const auto st = drivers_->look_launch(sid, *launch); st.is_ok()) lookup->look.launch = std::move(launch);
    else lookup->look.launch_why = st.message();

    AsyncJobSpec spec;
    spec.ai_name = "server";
    spec.conn = default_async_conn_;
    spec.tool_name = "account-usage";
    spec.started_at_ms = now_ms;
    spec.work = [lookup, codex = config.harness == drivers::Harness::Codex](const std::atomic<bool>& cancel) {
        lookup->got = codex ? look_codex(lookup->look, cancel) : look_antigravity(lookup->look, cancel);
        lookup->look.launch.reset();
        return std::string("ok");
    };
    spec.on_reply = [this, account, config, lookup](std::string) {
        if (!claude_desk_ || !drivers_) return;
        const VendorUsage& got = lookup->got;
        // Signed out, or its home given to another account, meanwhile: what was read is not this account's.
        const bool same = !drivers_->account_signed_out(account) &&
                          login_home_taken(config.ai_name, config.harness, config.account_home, account).empty();
        log(account, !same ? "dropped: the account changed" : !got.read ? "failed: " + got.why
                     : got.weekly < 0 && got.short_window < 0 && got.models.empty() ? "read no window" : "read");
        const bool kept = same && got.read;
        if (kept) {
            const auto st = drivers_->usage_looked_up(account, got.weekly, -1, got.short_window,
                                                      bus_clock_ ? bus_clock_->now_ms() : 0ULL, got.beyond, got.models);
            if (!st.is_ok()) log(account, "was not stored: " + st.message());
        }
        answer_usage(claude_desk_->asks.over(account, kept ? std::make_optional(got.reset_s) : std::nullopt));
    };
    desk.asks.sent(account, now_ms);
    if (const core::platform::Status st = jobs->submit(std::move(spec)); !st.ok()) over("its job did not start: " + st.what);
}

}  // namespace nexus::app::engine
