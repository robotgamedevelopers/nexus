// The key that pressed a button, until it is let go (models/EngineWindowKeptKey.tla): it types nothing and presses once.
// The press may take the button away and give the keyboard to a text field, so neither the space the key types nor its
// repeats may go by who has the keyboard then. Everything else does: a paste or a composition comes as text of its own,
// with no key before it (core/window/apple.mm), and Enter types nothing at all.
//
// Only this decides it; the window's host (window_host.cpp) asks, and drops what it says.
#pragma once

#include <cstdint>
#include <string_view>

namespace nexus::app::engine {

class KeptKey {
public:
    // A key goes down; true: it is the repeat of the key that pressed a button, and goes nowhere.
    bool down(std::uint32_t key, bool repeated) {
        const bool again = repeated && held_ && key == key_;
        held_ = again;
        types_ = again && key_ == kSpace;
        return again;
    }
    // The key that went down last pressed a button.
    void pressed(std::uint32_t key) {
        held_ = true;
        key_ = key;
        types_ = key == kSpace;
    }
    // Text comes; true: it is what that key typed, and goes nowhere: a space, in the width its input source gives it
    // (U+3000, U+00A0).
    bool text(std::string_view typed, bool composing) {
        const bool its = types_ && !composing && (typed == " " || typed == "\xE3\x80\x80" || typed == "\xC2\xA0");
        types_ = false;
        return its;
    }
    void up(std::uint32_t key) {
        if (key == key_) forget();
    }
    // The window lost the focus: the release may never come.
    void forget() { held_ = types_ = false; }

    bool held() const noexcept { return held_; }
    bool types() const noexcept { return types_; }

    static constexpr std::uint32_t kSpace = ' ';

private:
    std::uint32_t key_ = 0;
    bool held_ = false;    // key_ pressed a button and is down still
    bool types_ = false;   // its text comes next
};

}  // namespace nexus::app::engine
