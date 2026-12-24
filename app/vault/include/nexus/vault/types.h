#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::vault {

enum class ErrorCode {
    ok,
    invalid_argument,
    classical_recipient_refused,
    mixed_recipients_refused,
    classical_algorithm_refused,
    weak_cipher_refused,
    duplicate_seat,
    duplicate_recipient,
    unknown_seat,
    seat_mismatch,
    registry_drift,
    missing_key,
    tampered_or_corrupt,
    auth_failed,
    secret_not_found,
    exec_denied,
    owner_scope_denied,
    held_pending_durability,
    io_error,
    lock_busy,
    compat_unsupported,
};

const char* error_name(ErrorCode code) noexcept;

struct [[nodiscard]] Status {
    ErrorCode code = ErrorCode::ok;
    int os_error = 0;
    std::string message;
    std::string seat;
    std::string expected_recipient;
    std::string got_recipient;
    std::string fix;

    bool ok() const noexcept { return code == ErrorCode::ok; }

    static Status success() { return Status{}; }
    static Status fail(ErrorCode c, std::string msg, std::string s = {}, std::string expected = {},
                       std::string got = {}, std::string how_to_fix = {}, int err = 0);

    std::string format() const;
};

// Wiped byte buffer for secrets, seeds, symmetric keys, and private keys.
// Intentionally non-streamable and never exposes implicit string conversions.
class SecretBytes {
public:
    SecretBytes() = default;
    explicit SecretBytes(std::size_t size);
    SecretBytes(const std::uint8_t* data, std::size_t size);
    explicit SecretBytes(std::vector<std::uint8_t>&& raw) noexcept;
    explicit SecretBytes(std::string_view utf8);

    SecretBytes(const SecretBytes& other);
    SecretBytes& operator=(const SecretBytes& other);
    SecretBytes(SecretBytes&& other) noexcept;
    SecretBytes& operator=(SecretBytes&& other) noexcept;
    ~SecretBytes();

    void assign(const std::uint8_t* data, std::size_t size);
    void assign_utf8(std::string_view utf8);
    void resize(std::size_t new_size);
    void clear() noexcept;

    bool empty() const noexcept { return data_.empty(); }
    std::size_t size() const noexcept { return data_.size(); }
    const std::uint8_t* data() const noexcept { return data_.data(); }
    std::uint8_t* data() noexcept { return data_.data(); }
    std::string_view view_utf8() const noexcept {
        return std::string_view(reinterpret_cast<const char*>(data_.data()), data_.size());
    }
    const std::vector<std::uint8_t>& raw() const noexcept { return data_; }

private:
    std::vector<std::uint8_t> data_;
};

void wipe_memory(void* ptr, std::size_t len) noexcept;

// A seat's owner: the install owner's name from config (the engine's roster), never a built-in name. Empty is
// "unknown": no owner recorded, so the seat never holds the mas-bandwidth domain.
using Owner = std::string;

// The registry's text for an owner ("unknown" for an empty one) and back.
std::string owner_name(const Owner& owner);
Owner parse_owner(std::string_view text);

enum class KeyScope {
    primary, // ID_<NAME>
    mas,     // ID_<NAME>_MAS (only seats whose owner is the configured mas-bandwidth owner)
};

struct MintedKeyPublic {
    std::string key_name;     // e.g. ID_EMMA or ID_EMMA_MAS
    std::string algorithm;    // "ssh-mldsa65-ed25519@nexus.dev"
    std::string public_line;  // "<alg> <b64> nexus:<seat>:<scope>"
    std::string fingerprint;  // "SHA256:<b64>"
    KeyScope scope = KeyScope::primary;
};

struct SeatRecord {
    std::string seat;
    std::string ai_name;
    Owner owner;
    bool is_admin = false;
    bool is_server = false;
    bool has_vault_file = false;
    std::string pq_recipient; // nxpq1... or validated age1pq1...
    std::vector<MintedKeyPublic> minted_keys;
};

struct AuditEvent {
    std::string action;
    std::string caller;
    std::string seat;
    std::string owner;
    std::vector<std::string> keys;
    std::string outcome;
    std::string detail;
};

} // namespace nexus::app::vault
