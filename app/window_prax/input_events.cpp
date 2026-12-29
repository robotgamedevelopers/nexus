#include "input_events.h"

#include <algorithm>
#include <cmath>

// The numbers core knows cursors by are Prax's (core/interface/interface.h cursor): WindowOutput::cursor goes to it as it is.
namespace {
namespace shapes = nexus::core::interface::cursor;
static_assert(shapes::arrow == PrAppCursor_Arrow && shapes::hand == PrAppCursor_Hand && shapes::text == PrAppCursor_Text &&
              shapes::grabbing == PrAppCursor_Grabbing && shapes::resize_x == PrAppCursor_ResizeX &&
              shapes::resize_column == PrAppCursor_ResizeColumn && shapes::zoom_out == PrAppCursor_ZoomOut);
}  // namespace

namespace nexus::app::window_prax {

namespace {

// X11 keysyms on Linux, AppKit's function-key characters on macOS, virtual keys on Windows.
PrAppKey key_of_symbol(std::uint32_t sym) {
    switch (sym) {
#if defined(_WIN32)
    case 0x25u: return PrAppKey_Left;
    case 0x26u: return PrAppKey_Up;
    case 0x27u: return PrAppKey_Right;
    case 0x28u: return PrAppKey_Down;
    case 0x24u: return PrAppKey_Home;
    case 0x23u: return PrAppKey_End;
    case 0x21u: return PrAppKey_PageUp;
    case 0x22u: return PrAppKey_PageDown;
    case 0x2eu: return PrAppKey_Delete;
#endif
    case 0xFF51u: case 0xF702u: return PrAppKey_Left;
    case 0xFF52u: case 0xF700u: return PrAppKey_Up;
    case 0xFF53u: case 0xF703u: return PrAppKey_Right;
    case 0xFF54u: case 0xF701u: return PrAppKey_Down;
    case 0xFF50u: case 0xF729u: return PrAppKey_Home;
    case 0xFF57u: case 0xF72Bu: return PrAppKey_End;
    case 0xFF55u: case 0xF72Cu: return PrAppKey_PageUp;
    case 0xFF56u: case 0xF72Du: return PrAppKey_PageDown;
    case 0xFF0Du: case '\n': case '\r': return PrAppKey_Enter;
    case 0xFF1Bu: case 27u: return PrAppKey_Escape;
    case 0xFF08u: case 8u: case 127u: return PrAppKey_Backspace;
    case 0xFFFFu: case 0xF728u: return PrAppKey_Delete;
    case 0xFF09u: case '\t': return PrAppKey_Tab;
    case 0xFF63u: case 0xF727u: return PrAppKey_Insert;
    default: break;
    }
    // F1 to F12: X11's, and AppKit's function keys.
    if (sym >= 0xFFBEu && sym <= 0xFFC9u) return static_cast<PrAppKey>(PrAppKey_F1 + (sym - 0xFFBEu));
    if (sym >= 0xF704u && sym <= 0xF70Fu) return static_cast<PrAppKey>(PrAppKey_F1 + (sym - 0xF704u));
    // A printable key is its ASCII character, uppercase for letters.
    if (sym >= 'a' && sym <= 'z') return static_cast<PrAppKey>(sym - 'a' + 'A');
    if (sym >= 32u && sym < 127u) return static_cast<PrAppKey>(sym);
    return PrAppKey_Unknown;
}

PrAppModifierFlags modifiers_of(std::uint32_t held) {
    namespace mod = core::interface::mod;
    unsigned out = 0;
    if ((held & mod::shift) != 0) out |= PrAppModifierFlag_Shift;
    if ((held & mod::control) != 0) out |= PrAppModifierFlag_Control;
    if ((held & mod::alt) != 0) out |= PrAppModifierFlag_Alt;
    if ((held & mod::super) != 0) out |= PrAppModifierFlag_Super;
    if ((held & mod::caps_lock) != 0) out |= PrAppModifierFlag_CapsLock;
    return static_cast<PrAppModifierFlags>(out);
}

// Where a trackpad's scroll is in its gesture, so that all of it goes to the box it began on.
PrAppScrollPhase phase_of(std::uint32_t phase) {
    namespace at = core::interface::scroll_phase;
    switch (phase) {
    case at::begin: return PrAppScrollPhase_Begin;
    case at::change: return PrAppScrollPhase_Change;
    case at::end: return PrAppScrollPhase_End;
    case at::momentum: return PrAppScrollPhase_Momentum;
    default: return PrAppScrollPhase_None;
    }
}

}  // namespace

bool prax_event(const core::interface::Input& input, PrAppEvent& out) {
    using core::interface::InputKind;
    out = PrAppEvent{};
    out.modifiers = modifiers_of(input.modifiers);
    const auto pointer = [&](PrAppEventKind kind) {
        if (!std::isfinite(input.x) || !std::isfinite(input.y)) return false;
        out.kind = kind;
        out.pointer.position = PrVec2{input.x, input.y};
        out.pointer.button = static_cast<std::uint8_t>(std::min(input.button, 255u));
        out.pointer.primary = true;
        out.pointer.type = PrAppPointerType_Mouse;
        // A core before interface minor 1 counts no clicks: each press is a first one.
        out.pointer.clicks = kind == PrAppEventKind_PointerDown ? static_cast<std::uint8_t>(std::clamp(input.clicks, 1u, 255u)) : 0u;
        return true;
    };
    const PrStringView text(input.text.data(), input.text.size());
    switch (input.kind) {
    case InputKind::pointer_move: return pointer(PrAppEventKind_PointerMove);
    case InputKind::pointer_down: return pointer(PrAppEventKind_PointerDown);
    case InputKind::pointer_up: return pointer(PrAppEventKind_PointerUp);
    case InputKind::pointer_cancel: return pointer(PrAppEventKind_PointerCancel);
    case InputKind::scroll:
        if (!std::isfinite(input.x) || !std::isfinite(input.y) || !std::isfinite(input.dx) || !std::isfinite(input.dy)) {
            return false;
        }
        out.kind = PrAppEventKind_Scroll;
        out.scroll.position = PrVec2{input.x, input.y};
        // The window's deltas move the content; Prax's move the view of it.
        out.scroll.delta = PrVec2{-input.dx, -input.dy};
        out.scroll.unit = PrAppScrollUnit_Pixel;
        if (input.scroll_lines) {
            // A wheel's notches are Prax's to smooth, as in v1; a trackpad's points move at once.
            out.scroll.unit = PrAppScrollUnit_Line;
            out.scroll.delta.x /= core::interface::kScrollLinePoints;
            out.scroll.delta.y /= core::interface::kScrollLinePoints;
        }
        out.scroll.phase = phase_of(input.scroll_phase);
        return true;
    case InputKind::key_down:
    case InputKind::key_up:
        out.kind = input.kind == InputKind::key_down ? PrAppEventKind_KeyDown : PrAppEventKind_KeyUp;
        out.keyboard.key = key_of_symbol(input.key_sym);
        out.keyboard.repeat = input.repeated;
        out.keyboard.composing = input.composing;
        out.keyboard.text = text;
        return true;
    case InputKind::text:
        // Typed text holds no line break (Enter is a key): one that does was pasted, which a terminal asks about first
        // and gives to a program that wants to know. Until core says itself what is a paste (piece P2).
        out.kind = input.composing ? PrAppEventKind_CompositionUpdate
                   : input.text.find_first_of("\r\n") != std::string::npos ? PrAppEventKind_Paste : PrAppEventKind_Text;
        out.input.text = text;
        if (input.composing) {
            // The composition's selection: its start and its caret, in bytes of the whole of it.
            const auto end = static_cast<std::uint32_t>(input.text.size());
            const std::uint32_t a = std::min(input.selection_start, end), b = std::min(input.key_sym, end);
            out.input.selection = PrAppTextRange{std::min(a, b), std::max(a, b)};
        }
        return true;
    case InputKind::paste:
        out.kind = PrAppEventKind_Paste;
        out.input.text = text;
        return !input.text.empty();
    case InputKind::focus:
    case InputKind::resize:
    case InputKind::pointer_leave:   // PraxWindow::leave
    case InputKind::drop: return false;
    }
    return false;
}

}  // namespace nexus::app::window_prax
