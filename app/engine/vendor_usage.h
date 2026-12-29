// What a Codex or an Antigravity account has used, looked up when a person asks, by the rules of claude_usage.h and as
// v1.0.81 does it (drivers/rpc/nexus_rpc/usage.py). Each runs on a job coordinator's worker and ends by itself.
//
// Codex: its own program, started for this alone in the account's home and the session's wall, says who is signed in and
// what the account's limits are. It renews its login itself. Antigravity: Google's Cloud Code is asked with the access
// token the program keeps in the account's home; one that has ended, or is refused, is renewed by starting the program
// once, never by nexus. Neither opens a turn. A token is in SecretBytes and wiped buffers alone, and in no log line.
#pragma once

#include "app/drivers/child_process.h"
#include "app/drivers/json.h"
#include "app/drivers/protocol.h"
#include "app/outbound/outbound.h"
#include "nexus/vault/types.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

struct VendorUsage {
    bool read = false;
    std::string why;            // for the log when nothing was read; never a token
    bool renew = false;         // Antigravity's login has ended or was refused: its program may renew it, once
    int weekly = -1;            // the percentages used (-1: not said)
    int short_window = -1;
    bool beyond = false;        // it runs on past its included usage
    std::uint64_t reset_s = 0;  // when a used-up window comes back (0: none is used up, or no time is given)
    std::vector<drivers::proto::Quota> models;  // Antigravity's, one a model
};

// Codex's answer to account/rateLimits/read (usage.py codex_reading).
VendorUsage read_codex_limits(const drivers::JsonValue& result);
// Cloud Code's answer to retrieveUserQuota (antigravity_account.py fetch_cloud_code_quota).
VendorUsage read_antigravity_quota(const drivers::JsonValue& quota);

struct AntigravityToken {
    vault::SecretBytes token;   // empty: there is none that can be read
    bool ended = true;
};
AntigravityToken read_antigravity_token(const std::string& home, std::uint64_t now_s);

// Google's Cloud Code. Called on a worker; one call, never retried.
class CloudCodeEndpoint {
public:
    struct Answer {
        int status = 0;    // 0: no whole answer came
        std::string body;
        std::string why;
    };
    virtual ~CloudCodeEndpoint() = default;
    virtual Answer post(const std::string& path, const vault::SecretBytes& token, const std::string& body,
                        std::uint64_t timeout_ms, const std::atomic<bool>& cancel) = 0;
};
class HttpsCloudCodeEndpoint final : public CloudCodeEndpoint {
public:
    static constexpr const char* kBase = "https://cloudcode-pa.googleapis.com";
    HttpsCloudCodeEndpoint(outbound::TlsBackend& backend, outbound::ClockMsFn clock, std::string base = kBase)
        : backend_(backend), clock_(std::move(clock)), base_(std::move(base)) {}
    Answer post(const std::string& path, const vault::SecretBytes& token, const std::string& body,
                std::uint64_t timeout_ms, const std::atomic<bool>& cancel) override;

private:
    outbound::TlsBackend& backend_;
    outbound::ClockMsFn clock_;
    std::string base_;
};
std::shared_ptr<CloudCodeEndpoint> make_system_cloud_code_endpoint();

// What a look needs of the server, all of it asked for on the loop.
struct VendorLook {
    // The whole look, from the person's ask, its wait for a worker too: short enough for a person who watches the card, so that its
    // figure is there when the /usage is answered. Within it the program has kProgramMs and each call kCallMs.
    static constexpr std::uint64_t kLookMs = 15000;
    static constexpr std::uint64_t kProgramMs = 9000;
    static constexpr std::uint64_t kCallMs = 5000;
    drivers::ProcessHost* host = nullptr;
    std::shared_ptr<drivers::LookLaunch> launch;        // its program, ready to start
    std::string home;
    std::shared_ptr<CloudCodeEndpoint> cloud;           // Antigravity's
    std::function<std::uint64_t()> clock_ms;            // steady
    std::uint64_t until_ms = 0;                         // by clock_ms: nothing of the look goes on past it
    std::uint64_t now_s = 0;                            // the wall clock, for the token's end
};
VendorUsage look_codex(const VendorLook& look, const std::atomic<bool>& cancel);
// Without a `launch`: Google is asked with the login there is, and `renew` says when that cannot do. With one: the
// program is started to renew the login first, and `renew` is never said again.
VendorUsage look_antigravity(const VendorLook& look, const std::atomic<bool>& cancel);

}  // namespace nexus::app::engine
