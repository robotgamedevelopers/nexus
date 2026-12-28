// A Claude account's verified sign-in as the vault keeps it, and the token endpoint's answer: read, checked and made
// again. v1.0.80 kept the record in accounts/<account>/verified-claude.json (src/server/nexus-claude-auth: validate,
// granted, save); v2 keeps the same JSON, byte for byte as the migration brings it, as one secret
// (canonical_vault_secret_name(account, "verified-claude.json")):
//   {"version":1,"email":"...","credential":{"accessToken","refreshToken","expiresAt","scopes",...},"obtainedAt":ms}
//
// v1 kept the renewal's journal beside it, in a directory of its own. Here the journal is a member of the record,
// "renewal": absent at rest, "sending" (a first request may have left, its outcome not known), "resending" (the one
// resend may have left) or "revoked" (the provider ended the login). The vault stores a seat whole, durably and at
// once, so the grant and the journal change together: no journal of another grant, no half of a save.
//
// Every token here stays in wiped memory (vault::SecretBytes) or is a view into it: nothing is parsed into strings.
// Pure: no file, no clock, no network. `why` never holds a value.
#pragma once

#include "nexus/vault/types.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

inline constexpr std::string_view kVerifiedClaudeFile = "verified-claude.json";  // v1's STORE
inline constexpr std::size_t kMaxClaudeRecordBytes = 65536;                       // v1's BOUND, and the vault's

// The vault name an account's verified Claude sign-in is kept under.
std::string verified_claude_secret_name(std::string_view account);

enum class RenewalPhase : std::uint8_t { rest, sending, resending, revoked };
std::string_view renewal_phase_name(RenewalPhase phase) noexcept;  // the record's word; "rest" for none

// One record, read. Moving it keeps the tokens in wiped memory.
struct ClaudeSignIn {
    vault::SecretBytes record;         // the whole JSON text
    vault::SecretBytes access_token;
    vault::SecretBytes refresh_token;
    double expires_at_ms = 0;          // finite and above 0
    std::optional<double> obtained_at_ms;
    std::vector<std::string> scopes;   // holds "user:inference"
    std::string email;
    RenewalPhase phase = RenewalPhase::rest;
};

// v1's read_store and validate: false, with why, for anything but one whole record. A member named twice is refused.
bool read_claude_sign_in(const vault::SecretBytes& record, ClaudeSignIn& out, std::string& why);

// The same record with its journal in `phase` (rest: none). Every other member is kept as it was written.
vault::SecretBytes claude_record_in_phase(const ClaudeSignIn& signed_in, RenewalPhase phase);

// v1's `granted`: the record a 200 answer makes of the old one, at rest, or empty when the answer holds no refresh
// token that could be sent next (the old one is spent). A refresh token that can be used is always kept: with no usable
// access token or life the grant is given ten minutes (renewed again soon), and scopes without inference keep the old
// ones. An answer with an access token and no refresh token keeps the old refresh token. `now_ms`: when the run began.
vault::SecretBytes claude_record_granted(const ClaudeSignIn& old, const vault::SecretBytes& answer, double now_ms);

inline constexpr double kShortLifeMs = 10.0 * 60.0 * 1000.0;            // v1's SHORT_LIFE
inline constexpr double kMaxLifeSeconds = 366.0 * 86400.0;

}  // namespace nexus::app::engine
