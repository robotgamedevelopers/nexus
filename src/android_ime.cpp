#include "android_ime.h"

namespace nexus::android {

std::vector<ImeAction> ImeSession::end(std::string committed) {
    std::vector<ImeAction> out;
    if (composing_) out.push_back({ImeAction::Kind::CompositionEnd, committed, 0, 0});
    composing_ = false;
    composed_.clear();
    if (!committed.empty()) out.push_back({ImeAction::Kind::Text, committed, 0, 0});
    return out;
}

std::vector<ImeAction> ImeSession::commit(const std::string& text) {
    if (text == "\n" && !composing_) return {{ImeAction::Kind::Key, {}, 0, kKeycodeEnter}};
    if (text == "\n") {
        std::vector<ImeAction> out = end(composed_);
        out.push_back({ImeAction::Kind::Key, {}, 0, kKeycodeEnter});
        return out;
    }
    if (text.empty() && !composing_) return {};
    return end(text);
}

std::vector<ImeAction> ImeSession::compose(const std::string& text) {
    if (text.empty()) return composing_ ? end({}) : std::vector<ImeAction>{};
    composing_ = true;
    composed_ = text;
    return {{ImeAction::Kind::CompositionUpdate, text, uint32_t(text.size()), 0}};
}

std::vector<ImeAction> ImeSession::finishComposing() {
    if (!composing_) return {};
    return end(composed_);
}

std::vector<ImeAction> ImeSession::deleteAround(int before, int after) {
    std::vector<ImeAction> out = finishComposing();
    for (int i = 0; i < before; ++i) out.push_back({ImeAction::Kind::Key, {}, 0, kKeycodeDel});
    for (int i = 0; i < after; ++i) out.push_back({ImeAction::Kind::Key, {}, 0, kKeycodeForwardDel});
    return out;
}

std::vector<ImeAction> ImeSession::editorAction() {
    std::vector<ImeAction> out = finishComposing();
    out.push_back({ImeAction::Kind::Key, {}, 0, kKeycodeEnter});
    return out;
}

std::string keyText(uint32_t unicode, bool control, bool alt, bool meta) {
    if (control || alt || meta) return {};
    if (unicode < 0x20 || unicode == 0x7f || (unicode >= 0x80 && unicode < 0xa0)) return {};
    if (unicode > 0x10ffff || (unicode >= 0xd800 && unicode <= 0xdfff)) return {};
    std::string s;
    if (unicode < 0x80) {
        s += char(unicode);
    } else if (unicode < 0x800) {
        s += char(0xc0 | (unicode >> 6));
        s += char(0x80 | (unicode & 0x3f));
    } else if (unicode < 0x10000) {
        s += char(0xe0 | (unicode >> 12));
        s += char(0x80 | ((unicode >> 6) & 0x3f));
        s += char(0x80 | (unicode & 0x3f));
    } else {
        s += char(0xf0 | (unicode >> 18));
        s += char(0x80 | ((unicode >> 12) & 0x3f));
        s += char(0x80 | ((unicode >> 6) & 0x3f));
        s += char(0x80 | (unicode & 0x3f));
    }
    return s;
}

} // namespace nexus::android
