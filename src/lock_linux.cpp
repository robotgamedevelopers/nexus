// The Linux part of client_lock_platform.h. The desktop client has no live lock (AGENTS.md, "Access to the client": the
// signed-in OS session is the access control), so the only lock a Linux window ever holds is the --locked screenshot
// fixture's, which draws the lock screen and never authenticates. nexus therefore links no system authenticator on
// Linux (PAM, polkit and fprintd are not asked): a request is answered Unavailable, with why, never left unanswered.

#include "client_lock_platform.h"

namespace nexus {

namespace {

class LinuxAuthenticator final : public LockAuthenticator {
public:
    std::string method(const UiText& words) const override { return words.lock_method_linux; }

    void request(std::uint64_t attempt, const PrSurface&, LockPost post) override {
        post({LockNotice::Kind::Answer, attempt, LockAnswer::Unavailable, LockReason::None,
              "nexus has no unlock of its own on Linux: the signed-in desktop session is the access control"});
    }

    void cancel() override {}
};

} // namespace

#ifndef NEXUS_TEST_AUTHENTICATOR
std::unique_ptr<LockAuthenticator> systemLockAuthenticator() {
    return std::make_unique<LinuxAuthenticator>();
}
#endif

// Prax reports the sleep and the screen lock where its backend sees them; nothing more is watched here.
std::unique_ptr<LockEvents> watchLockEvents(LockPost) {
    return nullptr;
}

} // namespace nexus
