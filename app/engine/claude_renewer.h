// One renewal of a Claude account's verified sign-in, as v1.0.80's renewer makes it (src/server/nexus-claude-auth
// `renew`; docs/secrets.md, "Renewing a Claude login"). Model: models/ClaudeRenewal.tla, bound to this code by
// app/tests/claude_renewal_walk.cpp.
//
// Claude's refresh tokens rotate: each may be presented once, and presenting a spent one ends the whole login. So a run:
//   takes the account's lock, held to its end (two servers on one state directory never renew one grant);
//   reads the record and its journal; a revoked or twice-sent login is sent no more;
//   when due (half the access token's life; at its end only, while work runs on it): connects to the endpoint; a
//     failure here is a request that never left: deferred, nothing written;
//   journals "sending", durably, then sends the refresh and reads the answer;
//   a grant: stored whole and at rest in one durable write, before anything uses it: renewed;
//   invalid_grant: journalled "revoked": the person signs in again;
//   any other answer that is the provider's refusal (a 4xx, 429, 503): nothing was spent: at rest again: deferred;
//   no answer, or none that can be used (a timeout, a reset, a crash, another 5xx): the token may or may not be spent.
//     It is sent once more by a later run, journalled "resending" first, and never a third time: whatever answers
//     that resend but a grant, the account is interrupted, and the person signs in again.
//
// v1's second journal (its directory at rest as a guard against older helpers, and the grant left in a temporary file)
// has no counterpart: no older renewer runs beside v2, and the vault's one write is the save and the end of the journal.
//
// BLOCKS: it reads the vault and the Claude CLI's file and waits on the network. Only a job's worker calls it
// (claude_renewals.h), never the engine's loop. Its time and its pauses are arguments.
#pragma once

#include "app/drivers/claude_renewal.h"
#include "app/engine/claude_grant.h"
#include "app/outbound/outbound.h"
#include "nexus/vault/fs.h"
#include "nexus/vault/vault.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

// Where an account's verified sign-in is looked for, by its renewer, its starts and its sign-in alike: the server's seat,
// then the seats of the AIs the roster gives the account to, in the roster's order.
std::vector<std::string> claude_sign_in_seats(const std::vector<std::string>& holders);

enum class RenewalOutcome : std::uint8_t {
    renewed,
    not_due,
    deferred,     // tried again on the next run, the one resend included
    interrupted,  // two sends whose outcome is not known, or a resend refused: sign in again
    revoked,      // the provider ended the login: sign in again
    none,         // the account has no verified sign-in (it may have an oauth-token, which never needs renewing)
    unusable,     // the stored record is not one this server can read: nothing was sent
    other_email,  // the stored sign-in is of another email than the account's (v1's exit 11): nothing was sent
    no_settings,  // the installed Claude CLI's OAuth settings cannot be read (v1's exit 17): nothing was sent
};
std::string_view renewal_outcome_name(RenewalOutcome outcome) noexcept;

// Where the one record of an account is. A store is one run's: it holds the account's lock from open to its end.
class ClaudeSignInStore {
public:
    enum class Found : std::uint8_t { yes, no, busy, failed };
    virtual ~ClaudeSignInStore() = default;
    // Takes the account's lock and reads its record. busy: another run holds the lock.
    virtual Found open(vault::SecretBytes& record, std::string& why) = 0;
    // Replaces the record, durably: when it answers true the new one is on the disk, whole. False: the old one is as
    // it was, or (a directory that could not be synced) the new one may be there. It tries for a bounded time: a grant
    // just received holds the only live refresh token.
    virtual bool write(const vault::SecretBytes& record, std::string& why) = 0;
    // Whether the disk holds `record` now, asked after a write that failed.
    virtual bool holds(const vault::SecretBytes& record) = 0;
};

// The record in the server's vault: its own VaultStore on the engine's root (a worker never touches the engine's), the
// lock <root>/renewals/<NAME>.lock. `seats` are asked in order (claude_sign_in_seats); the first that holds the name is
// the record's. A write that fails (the engine writing that seat at the same moment, a full disk) is tried again, at
// most kSeatTries times with a pause between.
class VaultClaudeSignInStore final : public ClaudeSignInStore {
public:
    struct Where {
        std::string root;                                 // <state_dir>/vault
        std::shared_ptr<vault::WrapKeyStore> wrap_store;  // as the engine opens its own vault
        std::string mas_owner;
        std::string account;
        std::vector<std::string> seats;
    };
    static constexpr int kSeatTries = 50;
    VaultClaudeSignInStore(Where where, std::function<void()> pause, int lock_tries = 1);
    Found open(vault::SecretBytes& record, std::string& why) override;
    bool write(const vault::SecretBytes& record, std::string& why) override;
    bool holds(const vault::SecretBytes& record) override;

    // Where a record of the account goes, for a sign-in: the seat that holds one, else `seats`' first that exists.
    // Takes the lock as open does; busy when it cannot be had.
    Found open_for_sign_in(std::string& why);

private:
    Found lock(std::string& why);
    Where where_;
    std::function<void()> pause_;
    int lock_tries_;
    std::string name_;
    std::string seat_;
    vault::PqIdentity identity_;
    std::unique_ptr<vault::VaultStore> store_;
    vault::fs::SlotLock lock_;
};

// A completed sign-in's save (v1 keep_sign_in): `record` (v1's verified-claude.json shape, no "renewal" member) becomes
// the account's, at rest, under the renewer's lock, waited for at most `lock_tries` pauses (v1: 1500 of 0.1 s, longer
// than a renewal may run: a person's completed sign-in is never dropped for one). For a job's worker. The caller then
// tells the engine (claude_sign_in_stored), which feeds the redactor and releases the account's sessions.
inline constexpr int kSignInLockTries = 1500;
bool store_claude_sign_in(VaultClaudeSignInStore::Where where, const vault::SecretBytes& record,
                          std::function<void()> pause, std::string& why, int lock_tries = kSignInLockTries);

// Claude's token endpoint: one refresh request.
class TokenEndpoint {
public:
    enum class Sent : std::uint8_t {
        never_left,  // no byte of the request left this machine
        unknown,     // some may have, and no whole answer was read
        answered,
    };
    struct Answer {
        Sent sent = Sent::never_left;
        int status = 0;
        vault::SecretBytes body;
        std::string why;  // for the log: never a token
    };
    virtual ~TokenEndpoint() = default;
    // `commit` is called once, after the connection is made and checked and before any byte of the request is sent;
    // when it answers false nothing is sent. `cancel` ends only the connecting: once committed the request runs to its
    // own bound, because a request cut short is a refresh token perhaps spent for nothing.
    virtual Answer refresh(const drivers::claude_renewal::OAuthSettings& settings, const ClaudeSignIn& signed_in,
                           const std::function<bool()>& commit, const std::atomic<bool>& cancel) = 0;
};

// The endpoint over the outbound client: TLS 1.3 with a hybrid post-quantum key exchange or nothing, the certificate
// checked, the CLI's own request (grant_type, refresh_token, client_id, scope). v1's bounds: 10 s to connect, 30 s
// for the exchange, 64 KiB of answer.
class HttpsTokenEndpoint final : public TokenEndpoint {
public:
    static constexpr std::uint64_t kConnectMs = 10000;
    static constexpr std::uint64_t kExchangeMs = 30000;
    HttpsTokenEndpoint(outbound::TlsBackend& backend, outbound::ClockMsFn clock)
        : backend_(backend), clock_(std::move(clock)) {}
    Answer refresh(const drivers::claude_renewal::OAuthSettings& settings, const ClaudeSignIn& signed_in,
                   const std::function<bool()>& commit, const std::atomic<bool>& cancel) override;

private:
    outbound::TlsBackend& backend_;
    outbound::ClockMsFn clock_;
};

// The endpoint of this build's TLS library. With none linked every request is one that never left, and says why.
std::shared_ptr<TokenEndpoint> make_system_token_endpoint();

// The longest one renewal runs after it started, on a disk that answers: to connect, to exchange, and the tries of its two
// writes. And the longest it goes on, told to stop, while its request has not left.
inline constexpr std::uint64_t kRenewalWorstMs = HttpsTokenEndpoint::kConnectMs + HttpsTokenEndpoint::kExchangeMs +
                                                 2ULL * VaultClaudeSignInStore::kSeatTries * 100;
inline constexpr std::uint64_t kRenewalStopMs = 1000;

// 0.1 s on a worker's thread, never on the engine's loop.
void renewal_pause();
// The pauses of a finished sign-in's save. Cancelled by the person or by the server's stop meanwhile (`stopped`), it still
// waits for a renewal that holds the account's lock, as long as one can last, and no longer: the login is there, and is
// never asked for again. `pause`: renewal_pause.
std::function<void()> sign_in_save_pause(std::function<bool()> stopped, std::function<void()> pause);

// v1's comparison of an account's configured email with a login's: case of ASCII letters aside, the same bytes.
bool same_email(std::string_view a, std::string_view b);

struct RenewalAsk {
    bool busy = false;    // work runs on the account's access token: renewed only at the token's end
    bool forced = false;  // a driver's token was refused: renewed though not due (v1 --now)
    double now_ms = 0;    // wall clock, milliseconds since 1970
    std::string email = {};  // the account's configured email; a login of another is left alone (v1's exit 11)
};

struct RenewalPorts {
    ClaudeSignInStore& store;
    TokenEndpoint& endpoint;
    std::function<std::optional<drivers::claude_renewal::OAuthSettings>()> settings;
    std::function<void(std::string_view step)> step;  // after each of the model's steps; may be empty
    // Asked once, connected, just before the journal is written: false ends the run with nothing written or sent. May be
    // empty.
    std::function<bool()> may_send = {};
};

struct RenewalResult {
    RenewalOutcome outcome = RenewalOutcome::unusable;
    std::string why;                    // for the server's log; never a token
    vault::SecretBytes access_token;    // renewed: the new pair, for the engine's redactor
    vault::SecretBytes refresh_token;
};

RenewalResult renew_claude_sign_in(RenewalPorts ports, const RenewalAsk& ask, const std::atomic<bool>& cancel);

// What a Claude start may have now (v1 `access`): the stored access token while more than a minute of its life is
// left. Never renews. wait: it has ended and the renewer is due to renew it; sign_in: only the person can.
enum class ClaudeAccess : std::uint8_t { token, wait, sign_in };
ClaudeAccess claude_access(const ClaudeSignIn& signed_in, double now_ms);

}  // namespace nexus::app::engine
