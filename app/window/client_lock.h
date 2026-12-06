// Engine Layer A11: Desktop Client Lock (v2-sec-nexus-lock).
// Models and enforces Touch ID / LocalAuthentication (macOS/iOS), Windows Hello / UserConsentVerifier
// (Windows), PAM/polkit hook (Linux), idle relock timer, immediate content blanking while locked,
// and an absolute security wall: the Game/Starlark layer can NEVER disable, bypass, or spoof the lock overlay.
#pragma once

#include "status.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace nexus::app::window {

using Status = nexus::app::store::Status;

enum class LockState : std::uint8_t {
    Locked,
    Prompting,
    Unlocked,
};

enum class LockReason : std::uint8_t {
    None,
    Launch,
    Sleep,
    ScreenLock,
    SessionSwitch,
    Background,
    Idle,
    Manual,
    Failed,
    Cancelled,
    Unavailable,
};

enum class LockAnswer : std::uint8_t {
    Granted,
    Failed,
    Cancelled,
    Unavailable,
};

enum class PlatformAuthKind : std::uint8_t {
    AppleLocalAuthentication,     // Touch ID / Apple Watch / Login password (LAContext)
    WindowsUserConsentVerifier,   // Windows Hello (WinRT IUserConsentVerifierInterop)
    LinuxPamPolkit,               // PAM / polkit authentication agent hook
};

const char* lock_state_name(LockState s) noexcept;
const char* lock_reason_name(LockReason r) noexcept;
const char* lock_answer_name(LockAnswer a) noexcept;
const char* platform_auth_kind_name(PlatformAuthKind k) noexcept;

// Canonical platform SDK error/status mapping codes:
inline constexpr long kAppleLAErrorAuthenticationFailed = -1;
inline constexpr long kAppleLAErrorUserCancel = -2;
inline constexpr long kAppleLAErrorUserFallback = -3;
inline constexpr long kAppleLAErrorSystemCancel = -4;
inline constexpr long kAppleLAErrorPasscodeNotSet = -5;
inline constexpr long kAppleLAErrorAppCancel = -9;
inline constexpr long kAppleLAErrorInvalidContext = -10;
inline constexpr long kAppleLAErrorNotInteractive = -1004;

inline constexpr int kWinConsentVerified = 0;
inline constexpr int kWinConsentDeviceNotPresent = 1;
inline constexpr int kWinConsentNotConfiguredForUser = 2;
inline constexpr int kWinConsentDisabledByPolicy = 3;
inline constexpr int kWinConsentDeviceBusy = 4;
inline constexpr int kWinConsentRetriesExhausted = 5;
inline constexpr int kWinConsentCanceled = 6;

inline constexpr int kPamPolkitSuccess = 0;
inline constexpr int kPamPolkitAuthErr = 1;
inline constexpr int kPamPolkitCancelled = 2;
inline constexpr int kPamPolkitUnavailable = 3;

LockAnswer map_apple_la_error(long la_error_code) noexcept;
LockAnswer map_windows_consent_result(int consent_result) noexcept;
LockAnswer map_linux_pam_polkit(int pam_status) noexcept;

struct LockAuditEntry {
    std::uint64_t seq = 0;
    std::string actor;
    std::string action;
    bool allowed = false;
    std::string detail;
};

struct LockOverlayDescriptor {
    bool locked = true;
    LockState state = LockState::Locked;
    LockReason reason = LockReason::Launch;
    std::string method_label;
    std::string message;
    bool blank_surface_and_transcript = true;
    bool silence_audio = true;
};

class LockAuthenticator {
public:
    virtual ~LockAuthenticator() = default;
    virtual PlatformAuthKind kind() const noexcept = 0;
    virtual std::string method_label() const = 0;
    using Callback = std::function<void(std::uint64_t attempt, LockAnswer answer, std::string detail)>;
    virtual void request(std::uint64_t attempt, Callback cb) = 0;
    virtual void cancel() = 0;
};

// Factory for platform-native authenticators or custom OS/PAM/polkit bridge hooks.
using NativePromptFn = std::function<void(std::uint64_t attempt, LockAuthenticator::Callback cb)>;
std::unique_ptr<LockAuthenticator> make_platform_authenticator(PlatformAuthKind kind,
                                                               NativePromptFn hook = {});

class ClientLock {
public:
    explicit ClientLock(double idle_seconds = 600.0, bool lock_enabled = true);

    std::uint64_t prompt();
    bool answer(std::uint64_t attempt, LockAnswer ans, double now_sec, std::string detail = {});
    void relock(LockReason why);
    void tick(double now_sec);
    bool input(double now_sec);

    // Content visibility invariant: false whenever state_ != Unlocked (immediate blanking!).
    bool draws_content() const noexcept { return state_ == LockState::Unlocked; }
    bool enabled() const noexcept { return lock_enabled_; }
    LockState state() const noexcept { return state_; }
    LockReason reason() const noexcept { return reason_; }
    std::uint64_t attempt() const noexcept { return attempt_; }
    double idle_seconds() const noexcept { return idle_seconds_; }
    double idle_for(double now_sec) const noexcept;
    const std::string& last_detail() const noexcept { return last_detail_; }

    // Security wall: Engine policy may tighten idle_seconds, while Game/Starlark layer can NEVER
    // disable the lock, override LockState, unlock without authenticator grant, or spoof the lock overlay!
    [[nodiscard]] Status set_idle_seconds_from_engine(double seconds);
    [[nodiscard]] Status reject_game_lock_action(const std::string& caller_layer, const std::string& action);

    LockOverlayDescriptor overlay_descriptor(const LockAuthenticator& auth) const;
    const std::vector<LockAuditEntry>& audit_log() const noexcept { return audit_; }

private:
    void lock_internal(LockReason why);
    void record_audit(std::string actor, std::string action, bool allowed, std::string detail);

    bool lock_enabled_ = true;
    double idle_seconds_ = 600.0;
    LockState state_ = LockState::Locked;
    LockReason reason_ = LockReason::Launch;
    std::uint64_t attempt_ = 0;
    double last_input_sec_ = 0.0;
    std::string last_detail_;
    std::uint64_t audit_seq_ = 0;
    std::vector<LockAuditEntry> audit_;
};

}  // namespace nexus::app::window
