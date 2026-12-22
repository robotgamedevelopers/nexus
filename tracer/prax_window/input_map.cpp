#include "input_map.h"

#include <cstring>

#include "pr/app_input.h"

namespace tracer {

namespace {

// macOS virtual key codes (Carbon's kVK_*, what NSEvent.keyCode gives) to Prax's physical key codes. Prax's own NSView
// backend has this table inside lib/app and exposes no function for it, so it is written again here.
PrAppKeyCode codeOf(std::uint32_t mac) {
    switch (mac) {
        case 0: return PrAppKeyCode_KeyA;
        case 1: return PrAppKeyCode_KeyS;
        case 2: return PrAppKeyCode_KeyD;
        case 3: return PrAppKeyCode_KeyF;
        case 4: return PrAppKeyCode_KeyH;
        case 5: return PrAppKeyCode_KeyG;
        case 6: return PrAppKeyCode_KeyZ;
        case 7: return PrAppKeyCode_KeyX;
        case 8: return PrAppKeyCode_KeyC;
        case 9: return PrAppKeyCode_KeyV;
        case 11: return PrAppKeyCode_KeyB;
        case 12: return PrAppKeyCode_KeyQ;
        case 13: return PrAppKeyCode_KeyW;
        case 14: return PrAppKeyCode_KeyE;
        case 15: return PrAppKeyCode_KeyR;
        case 16: return PrAppKeyCode_KeyY;
        case 17: return PrAppKeyCode_KeyT;
        case 18: return PrAppKeyCode_Digit1;
        case 19: return PrAppKeyCode_Digit2;
        case 20: return PrAppKeyCode_Digit3;
        case 21: return PrAppKeyCode_Digit4;
        case 22: return PrAppKeyCode_Digit6;
        case 23: return PrAppKeyCode_Digit5;
        case 24: return PrAppKeyCode_Equal;
        case 25: return PrAppKeyCode_Digit9;
        case 26: return PrAppKeyCode_Digit7;
        case 27: return PrAppKeyCode_Minus;
        case 28: return PrAppKeyCode_Digit8;
        case 29: return PrAppKeyCode_Digit0;
        case 30: return PrAppKeyCode_BracketRight;
        case 31: return PrAppKeyCode_KeyO;
        case 32: return PrAppKeyCode_KeyU;
        case 33: return PrAppKeyCode_BracketLeft;
        case 34: return PrAppKeyCode_KeyI;
        case 35: return PrAppKeyCode_KeyP;
        case 36: return PrAppKeyCode_Enter;
        case 37: return PrAppKeyCode_KeyL;
        case 38: return PrAppKeyCode_KeyJ;
        case 39: return PrAppKeyCode_Quote;
        case 40: return PrAppKeyCode_KeyK;
        case 41: return PrAppKeyCode_Semicolon;
        case 42: return PrAppKeyCode_Backslash;
        case 43: return PrAppKeyCode_Comma;
        case 44: return PrAppKeyCode_Slash;
        case 45: return PrAppKeyCode_KeyN;
        case 46: return PrAppKeyCode_KeyM;
        case 47: return PrAppKeyCode_Period;
        case 48: return PrAppKeyCode_Tab;
        case 49: return PrAppKeyCode_Space;
        case 50: return PrAppKeyCode_Backquote;
        case 51: return PrAppKeyCode_Backspace;
        case 53: return PrAppKeyCode_Escape;
        case 54: return PrAppKeyCode_MetaRight;
        case 55: return PrAppKeyCode_MetaLeft;
        case 56: return PrAppKeyCode_ShiftLeft;
        case 57: return PrAppKeyCode_CapsLock;
        case 58: return PrAppKeyCode_AltLeft;
        case 59: return PrAppKeyCode_ControlLeft;
        case 60: return PrAppKeyCode_ShiftRight;
        case 61: return PrAppKeyCode_AltRight;
        case 62: return PrAppKeyCode_ControlRight;
        case 63: return PrAppKeyCode_Fn;
        case 76: return PrAppKeyCode_NumpadEnter;
        case 96: return PrAppKeyCode_F5;
        case 97: return PrAppKeyCode_F6;
        case 98: return PrAppKeyCode_F7;
        case 99: return PrAppKeyCode_F3;
        case 100: return PrAppKeyCode_F8;
        case 101: return PrAppKeyCode_F9;
        case 103: return PrAppKeyCode_F11;
        case 109: return PrAppKeyCode_F10;
        case 111: return PrAppKeyCode_F12;
        case 115: return PrAppKeyCode_Home;
        case 116: return PrAppKeyCode_PageUp;
        case 117: return PrAppKeyCode_Delete;
        case 118: return PrAppKeyCode_F4;
        case 119: return PrAppKeyCode_End;
        case 120: return PrAppKeyCode_F2;
        case 121: return PrAppKeyCode_PageDown;
        case 122: return PrAppKeyCode_F1;
        case 123: return PrAppKeyCode_ArrowLeft;
        case 124: return PrAppKeyCode_ArrowRight;
        case 125: return PrAppKeyCode_ArrowDown;
        case 126: return PrAppKeyCode_ArrowUp;
        default: return PrAppKeyCode_Unidentified;
    }
}

// key_sym is the first UTF-16 unit of NSEvent.charactersIgnoringModifiers: a character, a control code, or one of
// AppKit's function-key characters (0xF700 on).
PrAppKey keyOf(std::uint32_t sym, PrAppKeyCode code) {
    switch (sym) {
        case 0x03: case 0x0D: return PrAppKey_Enter;
        case 0x1B: return PrAppKey_Escape;
        case 0x08: case 0x7F: return PrAppKey_Backspace;
        case 0x09: case 0x19: return PrAppKey_Tab;
        case 0xF700: return PrAppKey_Up;
        case 0xF701: return PrAppKey_Down;
        case 0xF702: return PrAppKey_Left;
        case 0xF703: return PrAppKey_Right;
        case 0xF728: return PrAppKey_Delete;
        case 0xF729: return PrAppKey_Home;
        case 0xF72B: return PrAppKey_End;
        case 0xF72C: return PrAppKey_PageUp;
        case 0xF72D: return PrAppKey_PageDown;
        default: break;
    }
    if (sym >= 0xF704 && sym <= 0xF717) return PrAppKey(PrAppKey_F1 + (sym - 0xF704));
    if (sym == 0) {
        // A modifier's own key has no character.
        switch (code) {
            case PrAppKeyCode_ShiftLeft: case PrAppKeyCode_ShiftRight: return PrAppKey_Shift;
            case PrAppKeyCode_ControlLeft: case PrAppKeyCode_ControlRight: return PrAppKey_Control;
            case PrAppKeyCode_AltLeft: case PrAppKeyCode_AltRight: return PrAppKey_Alt;
            case PrAppKeyCode_MetaLeft: case PrAppKeyCode_MetaRight: return PrAppKey_Meta;
            case PrAppKeyCode_CapsLock: return PrAppKey_CapsLock;
            default: return PrAppKey_Unknown;
        }
    }
    // Prax's printable keys are their code point; its named keys start at 256, so a character there has no key.
    return sym < 256 ? PrAppKey(sym) : PrAppKey_Unknown;
}

} // namespace

bool mapInput(const V2Input& in, double time, PrAppEvent* out, std::string* text, InputGaps* gaps) {
    PrAppEvent e{};
    e.time = time;
    e.modifiers = PrAppModifierFlags(in.modifiers);     // core's mod:: bits are Prax's: shift, control, alt, super, caps
    ++gaps->events;
    switch (in.kind) {
        case 1:
        case 2: {
            e.kind = in.kind == 1 ? PrAppEventKind_KeyDown : PrAppEventKind_KeyUp;
            e.keyboard.code = codeOf(in.keyCode);
            e.keyboard.key = keyOf(in.keySym, e.keyboard.code);
            e.keyboard.repeat = in.repeated;
            e.keyboard.composing = in.composing;
            if (e.keyboard.code == PrAppKeyCode_Unidentified) ++gaps->unknownKeyCode;
            if (in.keySym >= 0xD800 && in.keySym <= 0xDFFF) ++gaps->keySymOutsideBmp;
            break;
        }
        case 3: {
            *text = in.text;
            if (in.composing) {
                // Marked text: core sends it with composing set and the caret's byte offset in key_sym; an empty one
                // clears it. Committed text comes as plain text after.
                if (text->empty()) {
                    e.kind = PrAppEventKind_CompositionEnd;
                    ++gaps->compositionEnds;
                } else {
                    e.kind = PrAppEventKind_CompositionUpdate;
                    e.input.selection.start = in.keySym;
                    e.input.selection.end = in.keySym;
                    ++gaps->compositionUpdates;
                }
            } else {
                e.kind = PrAppEventKind_Text;
            }
            e.input.text = PrStringView{text->data(), text->size()};
            break;
        }
        case 4:
        case 5:
        case 6:
        case 7: {
            e.kind = in.kind == 4 ? PrAppEventKind_PointerDown : in.kind == 5 ? PrAppEventKind_PointerUp :
                     in.kind == 6 ? PrAppEventKind_PointerMove : PrAppEventKind_PointerCancel;
            e.pointer.position = PrVec2{in.x, in.y};
            e.pointer.button = std::uint8_t(in.button);
            e.pointer.primary = true;
            e.pointer.clicks = in.kind == 4 ? 1 : 0;    // core sends no click count: a double click is two singles
            ++gaps->pointerEvents;
            break;
        }
        case 8: {
            e.kind = PrAppEventKind_Scroll;
            e.scroll.position = PrVec2{in.x, in.y};
            e.scroll.delta = PrVec2{in.dx, in.dy};
            e.scroll.unit = PrAppScrollUnit_Pixel;
            ++gaps->scrollEvents;
            break;
        }
        default:
            ++gaps->dropped;
            return false;
    }
    *out = e;
    return true;
}

namespace {

struct UsKey {
    std::uint32_t code;
    char plain, shifted;
};

// A US keyboard's printable keys by mac key code, for the scripted typist.
constexpr UsKey kUsKeys[] = {
    {0, 'a', 'A'}, {1, 's', 'S'}, {2, 'd', 'D'}, {3, 'f', 'F'}, {4, 'h', 'H'}, {5, 'g', 'G'}, {6, 'z', 'Z'},
    {7, 'x', 'X'}, {8, 'c', 'C'}, {9, 'v', 'V'}, {11, 'b', 'B'}, {12, 'q', 'Q'}, {13, 'w', 'W'}, {14, 'e', 'E'},
    {15, 'r', 'R'}, {16, 'y', 'Y'}, {17, 't', 'T'}, {18, '1', '!'}, {19, '2', '@'}, {20, '3', '#'}, {21, '4', '$'},
    {22, '6', '^'}, {23, '5', '%'}, {24, '=', '+'}, {25, '9', '('}, {26, '7', '&'}, {27, '-', '_'}, {28, '8', '*'},
    {29, '0', ')'}, {30, ']', '}'}, {31, 'o', 'O'}, {32, 'u', 'U'}, {33, '[', '{'}, {34, 'i', 'I'}, {35, 'p', 'P'},
    {37, 'l', 'L'}, {38, 'j', 'J'}, {39, '\'', '"'}, {40, 'k', 'K'}, {41, ';', ':'}, {42, '\\', '|'}, {43, ',', '<'},
    {44, '/', '?'}, {45, 'n', 'N'}, {46, 'm', 'M'}, {47, '.', '>'}, {49, ' ', ' '}, {50, '`', '~'},
};

} // namespace

V2Input keyInput(bool down, char c, std::uint32_t modifiers) {
    V2Input in;
    in.kind = down ? 1 : 2;
    in.modifiers = modifiers;
    in.keySym = static_cast<unsigned char>(c);  // charactersIgnoringModifiers keeps Shift's effect
    in.keyCode = 0xFFFF;
    for (const UsKey& k : kUsKeys) {
        if (k.plain == c) in.keyCode = k.code;
        if (k.shifted == c && k.plain != c) {
            in.keyCode = k.code;
            in.modifiers |= 1u;     // shift
        }
    }
    return in;
}

V2Input textInput(const std::string& text) {
    V2Input in;
    in.kind = 3;
    in.text = text;
    return in;
}

V2Input returnInput(bool down, std::uint32_t modifiers) {
    V2Input in;
    in.kind = down ? 1 : 2;
    in.modifiers = modifiers;
    in.keyCode = 36;
    in.keySym = 13;
    return in;
}

} // namespace tracer
