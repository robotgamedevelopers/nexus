// What a window and the server say to each other about secrets and sign-ins, and its bytes: the state a window receives
// (the open secret requests and the sign-in offers, v1.0.80's Sessions::requests and Sessions::offers) and the actions
// it sends (v1's ActionKind SecretAnswer to SignInCallback, SignInCancel and SignInCode, src/sync/actions.h:28-95).
//
// In v1 these rode in the same state and actions as everything else. v2's sync keeps what it carries: its commands are
// held until they are answered and are written into a window's checkpoint and handover, and its records are the store's.
// So none of this rides there: it has a channel of its own (private_link.h), which keeps nothing across a link.
//
// Every buffer here is made at its full size before a value is put in it, and wiped before it is freed.
#pragma once

#include "secrets.h"
#include "signin.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nexus::app::signin {

// A byte buffer that may hold a value: wiped when it is freed, cleared or moved from. It never grows in place, so no
// smaller copy of its bytes is ever left behind: room() is asked for first, and put() past it is refused.
class PrivateBytes {
public:
    PrivateBytes() = default;
    explicit PrivateBytes(std::size_t room) { bytes_.reserve(room); }
    PrivateBytes(const PrivateBytes&) = delete;
    PrivateBytes& operator=(const PrivateBytes&) = delete;
    PrivateBytes(PrivateBytes&& other) noexcept : bytes_(std::move(other.bytes_)) { other.bytes_.clear(); }
    PrivateBytes& operator=(PrivateBytes&& other) noexcept;
    ~PrivateBytes() { wipe(); }

    bool put(const void* data, std::size_t size);
    bool u8(std::uint8_t v) { return put(&v, 1); }
    bool u32(std::uint32_t v);
    bool u64(std::uint64_t v);
    bool text(std::string_view s);

    const std::uint8_t* data() const { return bytes_.data(); }
    std::size_t size() const { return bytes_.size(); }
    bool empty() const { return bytes_.empty(); }
    void wipe();

private:
    std::vector<std::uint8_t> bytes_;
};

// The state one window receives: whole each time, as v1's Hub::stateFor gives it. An offer another window holds carries
// no URL and its holder as kSignInHeldBy (SignInDesk::offersFor).
struct PrivateState {
    std::string self;                       // this window's own claim token: what an offer it holds is held by
    std::vector<SecretRequest> requests;    // oldest first
    std::vector<SignInOffer> offers;        // oldest first
};

enum class PrivateActionKind : std::uint8_t {
    SecretAnswer = 1,   // the value the person pasted (`secret`) for request `request`
    SecretCancel = 2,   // the person cancelled request `request` (Escape)
    SignInClaim = 3,    // this window claims flow `request`; or, with 0, the sign-in of `account` for `session`
    SignInOpened = 4,   // this window opened flow `request`'s page in the browser
    SignInCallback = 5, // this window's gate took flow `request`'s callback: its query (`secret`)
    SignInCancel = 6,   // stop flow `request`, which this window holds
    SignInCode = 7,     // the code the vendor's page showed (`secret`), for flow `request`, from the tab of `session`
    // The person's own pages of an AI's vault (/secrets): of `session`, which must still be `ai`'s, on `account`. The
    // answer to the first two carries the names, one a line, or the entry's value.
    VaultNames = 8,
    VaultShow = 9,      // the entry `name`
    VaultSet = 10,      // `secret` into the entry `name`
};
constexpr PrivateActionKind kLastPrivateActionKind = PrivateActionKind::VaultSet;
constexpr const char* kNoVault = "no-vault";    // an answer: this server opens no vault for a window
constexpr bool asks_vault(PrivateActionKind kind) { return kind >= PrivateActionKind::VaultNames; }

struct PrivateAction {
    std::uint64_t num = 0;          // the window's number for it, from 1, never reused in one window's life
    PrivateActionKind kind = PrivateActionKind::SecretCancel;
    std::uint64_t request = 0;
    SessionId session = 0;
    std::string account;
    std::string ai;                 // a claim's, when it enrolls an account without moving its session (v1 aiName); a vault's
    std::string name;               // a vault's entry
    bool pastes_code = false;       // a claim's: this window takes a vendor's pasted code
    bool off_machine = false;       // a claim's: this window's browser cannot reach the server's loopback
    SecretValue secret{};
};

// An action's name for a log line: never its value, nor how long it is.
std::string describe(const PrivateAction& action);

// Encoding never fails for what the desks make. Decoding refuses anything malformed, any text or list past its bound,
// and bytes left over; the output is then empty.
PrivateBytes encode_state(const PrivateState& state);
bool decode_state(const std::uint8_t* data, std::size_t size, PrivateState& out);
PrivateBytes encode_action(const PrivateAction& action);
bool decode_action(const std::uint8_t* data, std::size_t size, PrivateAction& out);

// The largest encoding either way takes: a value at its bound (kVaultValueBytes) and the names beside it; and a state of
// offers each with two URLs. What a frame may hold follows from it (private_link.h).
constexpr std::size_t kPrivateNameBytes = 256;
constexpr std::size_t kPrivateStateBytes = 4 * 1024 * 1024;
constexpr std::size_t kPrivateActionBytes = kVaultValueBytes + 5 * kPrivateNameBytes;

}  // namespace nexus::app::signin
