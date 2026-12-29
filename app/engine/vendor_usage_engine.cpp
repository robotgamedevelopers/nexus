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

struct VendorLookup {
    std::string account;
    drivers::SessionConfig config;                  // the conversation's that asked
    VendorLook look;
    std::unique_ptr<drivers::ProcessHost> host;     // its own: a driver's is the loop's
    VendorUsage got;
};

void UnifiedServerEngine::begin_vendor_usage(const std::string& sid, std::uint64_t now_ms) {
    ClaudeRenewalDesk& desk = *claude_desk_;
    const drivers::SessionConfig config = drivers_->session(sid)->shown_config();
    const std::string account = config.account;
    const auto over = [&](const std::string& why) {
        log_usage(account, "not run: " + why);
        usage_over(account, std::nullopt);
    };
    if (import_held_) return over("the AIs are held until the person's word");  // import_hold.h
    if (drivers_->account_signed_out(account)) return over("the account is signed out");
    // The home's login is the one that would be asked about, and nobody asked about another account's.
    if (!login_home_taken(config.ai_name, config.harness, config.account_home, account).empty())
        return over("its home holds another account's login");
    if (const std::string why = drivers_->look_refusal(sid); !why.empty()) return over(why);
    if (config.account_home.empty() || !login_there(config.account_home, config.harness)) return over("the account has no login");
    const auto jobs = shared_async_jobs();
    if (!jobs || desk.stopping.load()) return over("the server is closing");

    auto lookup = std::make_shared<VendorLookup>();
    lookup->got.why = "it was cut";
    lookup->look.home = config.account_home;
    lookup->look.cloud = desk.cloud;
    lookup->look.now_s = now_ms / 1000;
    lookup->look.clock_ms = [] {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              std::chrono::steady_clock::now().time_since_epoch())
                                              .count());
    };
    lookup->look.until_ms = lookup->look.clock_ms() + VendorLook::kLookMs;
    lookup->account = account;
    lookup->config = config;
    desk.asks.sent(account, now_ms);
    // Codex's program is what is asked. Antigravity's is started only when its login must be renewed.
    if (config.harness == drivers::Harness::Codex) {
        lookup->look.launch = std::make_shared<drivers::LookLaunch>();
        if (const auto st = drivers_->look_launch(sid, *lookup->look.launch); !st.is_ok()) return over(st.message());
    }
    run_vendor_usage(sid, std::move(lookup));
}

void UnifiedServerEngine::run_vendor_usage(const std::string& sid, std::shared_ptr<VendorLookup> lookup) {
    if (lookup->look.launch) {      // only a program needs one
        lookup->look.host = cfg_.driver_process_host_override;
        if (lookup->look.host == nullptr) {
            lookup->host = drivers::make_os_process_host();
            lookup->look.host = lookup->host.get();
        }
    }
    AsyncJobSpec spec;
    spec.ai_name = "server";
    spec.conn = default_async_conn_;
    spec.tool_name = "account-usage";
    spec.started_at_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
    spec.work = [lookup](const std::atomic<bool>& cancel) {
        lookup->got = lookup->config.harness == drivers::Harness::Codex ? look_codex(lookup->look, cancel)
                                                                        : look_antigravity(lookup->look, cancel);
        lookup->look.launch.reset();
        lookup->look.host = nullptr;
        lookup->host.reset();   // its end may wait for a child: here, never on the loop
        return std::string("ok");
    };
    spec.on_reply = [this, sid, lookup](std::string) { vendor_usage_ended(sid, lookup); };
    const auto jobs = shared_async_jobs();
    const core::platform::Status st = jobs ? jobs->submit(std::move(spec)) : core::platform::Status{core::platform::Code::invalid, 0, "the server is closing"};
    if (st.ok()) return;
    log_usage(lookup->account, "not run: its job did not start: " + st.what);
    usage_over(lookup->account, std::nullopt);
}

void UnifiedServerEngine::vendor_usage_ended(const std::string& sid, const std::shared_ptr<VendorLookup>& lookup) {
    if (!claude_desk_ || !drivers_) return;
    const std::string& account = lookup->account;
    const drivers::SessionConfig& config = lookup->config;
    VendorUsage& got = lookup->got;
    // Signed out, or its home given to another account, meanwhile: what was read is not this account's.
    const bool same = !drivers_->account_signed_out(account) &&
                      login_home_taken(config.ai_name, config.harness, config.account_home, account).empty();
    if (same && got.renew && !import_held_ && !claude_desk_->stopping.load()) {
        lookup->look.launch = std::make_shared<drivers::LookLaunch>();
        const auto* now = drivers_->session(sid);
        const auto st = now != nullptr && now->shown_account() == account ? drivers_->look_launch(sid, *lookup->look.launch)
                                                                        : drivers::Status::refused("its conversation has left it");
        if (st.is_ok()) return run_vendor_usage(sid, lookup);
        got.why += ", and not renewed: " + st.message();
    }
    log_usage(account, !same ? "dropped: the account changed" : !got.read ? "failed: " + got.why
                       : got.weekly < 0 && got.short_window < 0 && got.models.empty() ? "read no window" : "read");
    const bool kept = same && got.read;
    if (kept) {
        const auto st = drivers_->usage_looked_up(account, got.weekly, -1, got.short_window,
                                                  bus_clock_ ? bus_clock_->now_ms() : 0ULL, got.beyond, got.models);
        if (!st.is_ok()) log_usage(account, "was not stored: " + st.message());
    }
    usage_over(account, kept ? std::make_optional(got.reset_s) : std::nullopt);
}

// A program's own words and an endpoint's can be in it: never what looks like a credential.
void UnifiedServerEngine::log_usage(const std::string& account, const std::string& text) const {
    const std::string said = shared_redactor_ ? shared_redactor_->scrub(text) : text;
    std::fprintf(stderr, "nexus engine: account %s: usage lookup %s\n", account.c_str(), said.c_str());
}

}  // namespace nexus::app::engine
