#include "client_lock.h"

#include <cmath>
#include <utility>

namespace nexus {

ClientLock::ClientLock(double idleSeconds)
    : idleSeconds_((!std::isfinite(idleSeconds) || idleSeconds < 1.0)
                       ? 1.0
                       : (idleSeconds > 86400.0 ? 86400.0 : idleSeconds)) {}

std::uint64_t ClientLock::prompt() {
    if (state_ != LockState::Locked) {
        return 0;
    }
    state_ = LockState::Prompting;
    return ++attempt_;
}

bool ClientLock::answer(std::uint64_t attempt, LockAnswer a, double now) {
    if (state_ != LockState::Prompting || attempt != attempt_) {
        return false;
    }
    switch (a) {
    case LockAnswer::Granted:
        state_ = LockState::Unlocked;
        reason_ = LockReason::None;
        lastInput_ = std::isfinite(now) ? now : 0.0;
        break;
    case LockAnswer::Failed: lock(LockReason::Failed); break;
    case LockAnswer::Cancelled: lock(LockReason::Cancelled); break;
    case LockAnswer::Unavailable: lock(LockReason::Unavailable); break;
    }
    return true;
}

void ClientLock::relock(LockReason why) {
    lock(why == LockReason::None ? LockReason::Launch : why);
}

void ClientLock::tick(double now) {
    if (!std::isfinite(now)) {
        return;
    }
    if (state_ == LockState::Unlocked && now - lastInput_ >= idleSeconds_) {
        lock(LockReason::Idle);
    }
}

bool ClientLock::input(double now) {
    if (!std::isfinite(now)) {
        return false;
    }
    tick(now);
    if (state_ != LockState::Unlocked) {
        return false;
    }
    lastInput_ = now;
    return true;
}

void ClientLock::lock(LockReason why) {
    state_ = LockState::Locked;
    reason_ = why;
    lastInput_ = 0;
}

std::string lockTitle(LockState state, const UiText& words) {
    return state == LockState::Prompting ? words.lock_title_prompting : words.lock_title;
}

std::string lockMessage(LockState state, LockReason why, const std::string& method, const std::string& detail,
                        LockInput input, const UiText& words) {
    if (state == LockState::Prompting) {
        return uiFormat(words.lock_prompting, {{"method", method}});
    }
    const bool tap = input == LockInput::Tap;
    const std::string again = uiFormat(tap ? words.lock_again_tap : words.lock_again_key, {{"method", method}});
    const std::string said = detail.empty() ? std::string() : uiFormat(words.lock_detail, {{"detail", detail}});
    const auto reason = [&](const std::string& pattern) {
        return uiFormat(pattern, {{"method", method}, {"detail", said}, {"again", again},
                                  {"retry", tap ? words.lock_retry_tap : words.lock_retry_key}});
    };
    switch (why) {
    case LockReason::None:
    case LockReason::Launch: return again;
    case LockReason::Sleep: return reason(words.lock_sleep);
    case LockReason::ScreenLock: return reason(words.lock_screen_lock);
    case LockReason::SessionSwitch: return reason(words.lock_session_switch);
    case LockReason::Background: return reason(words.lock_background);
    case LockReason::Idle: return reason(words.lock_idle);
    case LockReason::Failed: return reason(words.lock_failed);
    case LockReason::Cancelled: return reason(words.lock_cancelled);
    case LockReason::Unavailable: return reason(words.lock_unavailable);
    }
    return again;
}

void LockMailbox::post(LockNotice notice) {
    std::lock_guard<std::mutex> hold(mutex_);
    notices_.push_back(std::move(notice));
}

std::deque<LockNotice> LockMailbox::take() {
    std::lock_guard<std::mutex> hold(mutex_);
    return std::exchange(notices_, {});
}

bool applyLockNotices(ClientLock& lock, std::deque<LockNotice> notices, double now, std::string* detail) {
    bool counted = false;
    for (auto& n : notices) {
        if (n.kind == LockNotice::Kind::Relock) {
            lock.relock(n.why);
            counted = true;
        } else if (lock.answer(n.attempt, n.answer, now)) {
            counted = true;
            if (detail != nullptr) *detail = n.answer == LockAnswer::Granted ? std::string() : std::move(n.detail);
        }
    }
    return counted;
}

} // namespace nexus

namespace nexus {

LockAnswer lockAnswerForLAError(long code) {
    switch (code) {
    case kLocalAuthErrorUserCancel:
    case kLocalAuthErrorUserFallback:
    case kLocalAuthErrorSystemCancel:
    case kLocalAuthErrorAppCancel:
    case kLocalAuthErrorInvalidContext:
        return LockAnswer::Cancelled;
    case kLocalAuthErrorPasscodeNotSet:
    case kLocalAuthErrorNotInteractive:
        return LockAnswer::Unavailable;
    case kLocalAuthErrorAuthenticationFailed:
    default:
        return LockAnswer::Failed;
    }
}

LockAnswer lockAnswerForConsent(int result) {
    switch (result) {
    case kConsentVerified: return LockAnswer::Granted;
    case kConsentDeviceNotPresent:
    case kConsentNotConfiguredForUser:
    case kConsentDisabledByPolicy:
        return LockAnswer::Unavailable;
    case kConsentCanceled: return LockAnswer::Cancelled;
    case kConsentDeviceBusy:
    case kConsentRetriesExhausted:
    default:
        return LockAnswer::Failed;
    }
}

LockReason lockReasonForSessionChange(unsigned long event) {
    switch (event) {
    case kWtsConsoleDisconnect:
    case kWtsRemoteDisconnect:
    case kWtsSessionLogoff:
    case kWtsSessionRemoteControl:
        return LockReason::SessionSwitch;
    case kWtsSessionLock: return LockReason::ScreenLock;
    default: return LockReason::None;
    }
}

} // namespace nexus
