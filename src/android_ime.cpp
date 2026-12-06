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

namespace {

void appendUtf8(std::string& s, uint32_t cp) {
    if (cp < 0x80) {
        s += char(cp);
    } else if (cp < 0x800) {
        s += char(0xc0 | (cp >> 6));
        s += char(0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
        s += char(0xe0 | (cp >> 12));
        s += char(0x80 | ((cp >> 6) & 0x3f));
        s += char(0x80 | (cp & 0x3f));
    } else {
        s += char(0xf0 | (cp >> 18));
        s += char(0x80 | ((cp >> 12) & 0x3f));
        s += char(0x80 | ((cp >> 6) & 0x3f));
        s += char(0x80 | (cp & 0x3f));
    }
}

} // namespace

std::string keyText(uint32_t unicode, bool control, bool alt, bool meta) {
    if (control || alt || meta) return {};
    if (unicode < 0x20 || unicode == 0x7f || (unicode >= 0x80 && unicode < 0xa0)) return {};
    if (unicode > 0x10ffff || (unicode >= 0xd800 && unicode <= 0xdfff)) return {};
    std::string s;
    appendUtf8(s, unicode);
    return s;
}

std::string utf8FromUtf16(const uint16_t* chars, std::size_t length) {
    std::string out;
    if (chars == nullptr || length == 0) return out;
    out.reserve(length);
    for (std::size_t i = 0; i < length; ++i) {
        uint32_t cp = chars[i];
        if (cp >= 0xd800 && cp <= 0xdbff) {
            if (i + 1 < length && chars[i + 1] >= 0xdc00 && chars[i + 1] <= 0xdfff) {
                cp = 0x10000 + (((cp - 0xd800) << 10) | (uint32_t(chars[i + 1]) - 0xdc00));
                ++i;
            } else {
                cp = 0xfffd;
            }
        } else if (cp >= 0xdc00 && cp <= 0xdfff) {
            cp = 0xfffd;
        }
        appendUtf8(out, cp);
    }
    return out;
}

std::vector<uint16_t> utf16FromUtf8(std::string_view utf8) {
    std::vector<uint16_t> out;
    out.reserve(utf8.size());
    for (std::size_t i = 0; i < utf8.size();) {
        const uint8_t b0 = static_cast<uint8_t>(utf8[i]);
        uint32_t cp = 0xfffd;
        std::size_t need = 1;
        uint32_t minCp = 0;
        if (b0 < 0x80) {
            cp = b0;
        } else if ((b0 & 0xe0) == 0xc0) {
            need = 2;
            minCp = 0x80;
            cp = b0 & 0x1f;
        } else if ((b0 & 0xf0) == 0xe0) {
            need = 3;
            minCp = 0x800;
            cp = b0 & 0x0f;
        } else if ((b0 & 0xf8) == 0xf0) {
            need = 4;
            minCp = 0x10000;
            cp = b0 & 0x07;
        } else {
            out.push_back(0xfffd);
            ++i;
            continue;
        }
        bool ok = i + need <= utf8.size();
        for (std::size_t k = 1; ok && k < need; ++k) {
            const uint8_t bk = static_cast<uint8_t>(utf8[i + k]);
            if ((bk & 0xc0) != 0x80) ok = false;
            else cp = (cp << 6) | (bk & 0x3f);
        }
        if (!ok || cp < minCp || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
            out.push_back(0xfffd);
            ++i;
            continue;
        }
        i += need;
        if (cp <= 0xffff) {
            out.push_back(static_cast<uint16_t>(cp));
        } else {
            cp -= 0x10000;
            out.push_back(static_cast<uint16_t>(0xd800 | (cp >> 10)));
            out.push_back(static_cast<uint16_t>(0xdc00 | (cp & 0x3ff)));
        }
    }
    return out;
}

} // namespace nexus::android
