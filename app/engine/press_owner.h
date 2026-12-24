// Who has the press being held in the window, and so its moves and its release, wherever they go (models/
// EngineWindowPress.tla; roadmap row 4.3). While part of the window is drawn by hand (the page), a press that begins there
// is the hand-drawn window's to its end, and one that begins on the window's own is the window's.
//
// Only this decides it; the painter (app/window_prax/prax_painter.cpp) asks, and does what it says.
#pragma once

#include <cstdint>
#include <utility>

namespace nexus::app::engine {

class PressOwner {
public:
    enum class Owner : std::uint8_t {
        None,      // nothing is held
        Page,      // the hand-drawn window
        Element,   // one element, whose event() took the press
        Kit,       // Prax's kit
    };
    // Where an input goes.
    struct Route {
        Owner to = Owner::None;   // Page: not the window's. Element: taken already. Kit: give it to the kit.
        bool leave = false;       // the pointer's hover over the window ends
    };

    // A press of the primary button; `taken` by an element, or else over the page or not.
    Route down(bool taken, bool on_page) {
        owner_ = taken ? Owner::Element : on_page ? Owner::Page : Owner::Kit;
        return {owner_, owner_ == Owner::Page && std::exchange(hover_, false)};
    }
    Route move(bool taken, bool on_page) {
        if (owner_ != Owner::None) return {owner_, false};
        if (taken) return {Owner::Element, false};
        if (on_page) return {Owner::Page, std::exchange(hover_, false)};
        hover_ = true;
        return {Owner::Kit, false};
    }
    // The primary button's release, or the press cancelled by the platform. With nothing held (its press was
    // cancelled), it is the window's or the page's by where it is.
    Route up(bool taken, bool on_page) {
        const Owner owner = std::exchange(owner_, Owner::None);
        if (owner != Owner::None) return {owner, false};
        return {taken ? Owner::Element : on_page ? Owner::Page : Owner::Kit, false};
    }
    // The element that holds the press gives it to the kit, which has its moves and its release from here on (a press on
    // a tab that was its menu's until it moved sideways: elements/drop_menu.cpp).
    void give_to_kit() {
        if (owner_ == Owner::Element) owner_ = Owner::Kit;
    }
    // The window's press is cancelled, and its hover ends. A press of the page's goes on, unless the window is `covered`:
    // its release then may go to what opened over it, so it is forgotten too. `to` says who held what was let go, and
    // `leave` that a hover ended.
    Route cancel(bool covered) {
        const bool gone = held() || covered;
        return {gone ? std::exchange(owner_, Owner::None) : Owner::None, std::exchange(hover_, false)};
    }

    Owner owner() const noexcept { return owner_; }
    bool hovering() const noexcept { return hover_; }
    // Whether the window, not the page, holds a press.
    bool held() const noexcept { return owner_ == Owner::Element || owner_ == Owner::Kit; }

private:
    Owner owner_ = Owner::None;
    bool hover_ = false;
};

}  // namespace nexus::app::engine
