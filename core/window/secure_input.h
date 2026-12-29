#pragma once

#include <functional>
#include <utility>

namespace nexus::core::window {

// The platform's secure keyboard entry, which keeps other processes from reading the keys while a secret is typed. The
// system counts the holds, and while one stands no other program's shortcuts work: at most one is held, only while the
// window with the secret has the keyboard, and it goes with this object.
class SecureInput {
public:
    SecureInput(std::function<void()> hold, std::function<void()> release) : hold_(std::move(hold)), release_(std::move(release)) {}
    ~SecureInput() { want(false, false); }
    SecureInput(const SecureInput&) = delete;
    SecureInput& operator=(const SecureInput&) = delete;

    void want(bool secret, bool has_keyboard) {
        const bool now = secret && has_keyboard;
        if (now == held_) return;
        held_ = now;
        (now ? hold_ : release_)();
    }
    bool held() const noexcept { return held_; }

private:
    std::function<void()> hold_, release_;
    bool held_ = false;
};

}  // namespace nexus::core::window
