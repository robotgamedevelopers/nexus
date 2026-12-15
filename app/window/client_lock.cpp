#include "client_lock.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace nexus::app::window {

const char* lock_state_name(LockState s) noexcept {
    switch (s) {
    case LockState::Locked: return "locked";
    case LockState::Prompting: return "prompting";
    case LockState::Unlocked: return "unlocked";
    }
    return "locked";
}

const char* lock_reason_name(LockReason r) noexcept {
    switch (r) {
    case LockReason::None: return "none";
    case LockReason::Launch: return "launch";
    case LockReason::Sleep: return "sleep";
    case LockReason::ScreenLock: return "screen";
    case LockReason::SessionSwitch: return "switch";
    case LockReason::Background: return "background";
    case LockReason::Idle: return "idle";
    case LockReason::Manual: return "manual";
    case LockReason::Failed: return "failed";
    case LockReason::Cancelled: return "cancelled";
    case LockReason::Unavailable: return "unavailable";
    }
    return "launch";
}

const char* lock_answer_name(LockAnswer a) noexcept {
    switch (a) {
    case LockAnswer::Granted: return "granted";
    case LockAnswer::Failed: return "failed";
    case LockAnswer::Cancelled: return "cancelled";
    case LockAnswer::Unavailable: return "unavailable";
    }
    return "failed";
}

const char* platform_auth_kind_name(PlatformAuthKind k) noexcept {
    switch (k) {
    case PlatformAuthKind::AppleLocalAuthentication: return "apple_local_authentication";
    case PlatformAuthKind::WindowsUserConsentVerifier: return "windows_user_consent_verifier";
    case PlatformAuthKind::LinuxPamPolkit: return "linux_pam_polkit";
    }
    return "apple_local_authentication";
}

LockAnswer map_apple_la_error(long la_error_code) noexcept {
    switch (la_error_code) {
    case kAppleLAErrorUserCancel:
    case kAppleLAErrorSystemCancel:
    case kAppleLAErrorAppCancel:
        return LockAnswer::Cancelled;
    case kAppleLAErrorPasscodeNotSet:
    case kAppleLAErrorInvalidContext:
    case kAppleLAErrorNotInteractive:
        return LockAnswer::Unavailable;
    case kAppleLAErrorAuthenticationFailed:
    case kAppleLAErrorUserFallback:
    default:
        return LockAnswer::Failed;
    }
}

LockAnswer map_windows_consent_result(int consent_result) noexcept {
    switch (consent_result) {
    case kWinConsentVerified:
        return LockAnswer::Granted;
    case kWinConsentDeviceNotPresent:
    case kWinConsentNotConfiguredForUser:
    case kWinConsentDisabledByPolicy:
        return LockAnswer::Unavailable;
    case kWinConsentCanceled:
        return LockAnswer::Cancelled;
    case kWinConsentDeviceBusy:
    case kWinConsentRetriesExhausted:
    default:
        return LockAnswer::Failed;
    }
}

LockAnswer map_linux_pam_polkit(int pam_status) noexcept {
    switch (pam_status) {
    case kPamPolkitSuccess:
        return LockAnswer::Granted;
    case kPamPolkitCancelled:
        return LockAnswer::Cancelled;
    case kPamPolkitUnavailable:
        return LockAnswer::Unavailable;
    case kPamPolkitAuthErr:
    default:
        return LockAnswer::Failed;
    }
}

namespace {

class BridgeAuthenticator final : public LockAuthenticator {
public:
    BridgeAuthenticator(PlatformAuthKind kind, NativePromptFn hook)
        : kind_(kind), hook_(std::move(hook)) {}

    PlatformAuthKind kind() const noexcept override { return kind_; }

    std::string method_label() const override {
        switch (kind_) {
        case PlatformAuthKind::AppleLocalAuthentication: return "Touch ID or login password";
        case PlatformAuthKind::WindowsUserConsentVerifier: return "Windows Hello";
        case PlatformAuthKind::LinuxPamPolkit: return "Linux PAM / polkit authentication";
        }
        return "System authentication";
    }

    void request(std::uint64_t attempt, Callback cb) override {
        if (hook_) {
            hook_(attempt, std::move(cb));
            return;
        }
        std::string reason = "no interactive OS authenticator attached";
        if (kind_ == PlatformAuthKind::LinuxPamPolkit) {
            reason = "no PAM/polkit authentication agent hook attached";
        } else if (kind_ == PlatformAuthKind::WindowsUserConsentVerifier) {
            reason = "Windows Hello UserConsentVerifier unavailable in headless context";
        } else {
            reason = "LocalAuthentication context unavailable in headless context";
        }
        cb(attempt, LockAnswer::Unavailable, std::move(reason));
    }

    void cancel() override {}

private:
    PlatformAuthKind kind_;
    NativePromptFn hook_;
};

LockReason reason_for_refusal(LockAnswer a) noexcept {
    switch (a) {
    case LockAnswer::Granted: return LockReason::None;
    case LockAnswer::Failed: return LockReason::Failed;
    case LockAnswer::Cancelled: return LockReason::Cancelled;
    case LockAnswer::Unavailable: return LockReason::Unavailable;
    }
    return LockReason::Failed;
}

}  // namespace

std::unique_ptr<LockAuthenticator> make_platform_authenticator(PlatformAuthKind kind, NativePromptFn hook) {
    return std::make_unique<BridgeAuthenticator>(kind, std::move(hook));
}

ClientLock::ClientLock(double idle_seconds, bool lock_enabled)
    : lock_enabled_(lock_enabled),
      idle_seconds_((!std::isfinite(idle_seconds) || idle_seconds < 1.0)
                        ? 1.0
                        : (idle_seconds > 86400.0 ? 86400.0 : idle_seconds)),
      state_(lock_enabled ? LockState::Locked : LockState::Unlocked),
      reason_(lock_enabled ? LockReason::Launch : LockReason::None) {}

std::uint64_t ClientLock::prompt() {
    if (state_ != LockState::Locked) return 0;
    state_ = LockState::Prompting;
    ++attempt_;
    last_detail_.clear();
    record_audit("window", "lock_prompt", true, "attempt=" + std::to_string(attempt_));
    return attempt_;
}

bool ClientLock::answer(std::uint64_t attempt, LockAnswer ans, double now_sec, std::string detail) {
    if (state_ != LockState::Prompting || attempt == 0 || attempt != attempt_) {
        record_audit("authenticator", "lock_answer_ignored", false,
                     "stale_or_unexpected attempt=" + std::to_string(attempt));
        return false;
    }
    last_detail_ = std::move(detail);
    if (ans == LockAnswer::Granted) {
        state_ = LockState::Unlocked;
        reason_ = LockReason::None;
        last_input_sec_ = std::isfinite(now_sec) ? now_sec : 0.0;
        record_audit("authenticator", "lock_unlock", true, "attempt=" + std::to_string(attempt));
        return true;
    }
    lock_internal(reason_for_refusal(ans));
    record_audit("authenticator", "lock_refused", true,
                 std::string(lock_answer_name(ans)) + " " + last_detail_);
    return true;
}

void ClientLock::relock(LockReason why) {
    if (!lock_enabled_) return;
    if (why == LockReason::None) why = LockReason::Manual;
    lock_internal(why);
    record_audit("os", "lock_relock", true, lock_reason_name(why));
}

void ClientLock::tick(double now_sec) {
    if (!lock_enabled_ || state_ != LockState::Unlocked || !std::isfinite(now_sec)) return;
    if (now_sec - last_input_sec_ >= idle_seconds_) {
        lock_internal(LockReason::Idle);
        record_audit("timer", "lock_idle_relock", true, "idle");
    }
}

bool ClientLock::input(double now_sec) {
    if (!std::isfinite(now_sec)) return false;
    tick(now_sec);
    if (state_ != LockState::Unlocked) return false;
    last_input_sec_ = now_sec;
    return true;
}

double ClientLock::idle_for(double now_sec) const noexcept {
    if (state_ != LockState::Unlocked || !std::isfinite(now_sec)) return 0.0;
    return std::max(0.0, now_sec - last_input_sec_);
}

Status ClientLock::set_idle_seconds_from_engine(double seconds) {
    if (!std::isfinite(seconds) || seconds < 1.0 || seconds > 86400.0) {
        return Status::refused("idle_seconds must be within [1, 86400]");
    }
    idle_seconds_ = seconds;
    return Status::ok();
}

Status ClientLock::reject_game_lock_action(const std::string& caller_layer, const std::string& action) {
    record_audit(caller_layer, action, false, "Game/Starlark cannot disable, bypass, or spoof ClientLock");
    return Status::refused("security invariant (v2-sec-nexus-lock): Game/Starlark layer cannot modify or spoof client lock");
}

LockOverlayDescriptor ClientLock::overlay_descriptor(const LockAuthenticator& auth) const {
    LockOverlayDescriptor d;
    d.locked = !draws_content();
    d.state = state_;
    d.reason = reason_;
    d.method_label = auth.method_label();
    d.blank_surface_and_transcript = !draws_content();
    d.silence_audio = !draws_content();
    if (d.locked) {
        if (state_ == LockState::Prompting) {
            d.message = "Unlock nexus with " + d.method_label;
        } else {
            d.message = std::string("Locked (") + lock_reason_name(reason_) + ") — Press key or click to unlock with " + d.method_label;
        }
    }
    return d;
}

void ClientLock::lock_internal(LockReason why) {
    state_ = LockState::Locked;
    reason_ = why;
    last_input_sec_ = 0.0;
}

void ClientLock::record_audit(std::string actor, std::string action, bool allowed, std::string detail) {
    audit_.push_back(LockAuditEntry{++audit_seq_, std::move(actor), std::move(action), allowed, std::move(detail)});
}

}  // namespace nexus::app::window
