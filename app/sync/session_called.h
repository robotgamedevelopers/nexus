#pragma once

// The harness's name and the first prompt's, beside the person's own (session_name).
// v1 keeps them on the session: Hub::harnessNamed (src/sync/hub.cpp) and Hub::nameFromPrompt, and the label reads
// the person's, then the harness's, then the prompt's (src/sync/tab_sessions.cpp sessionLabel).

#include "../store/codec.h"
#include "../store/store.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace nexus::app::sync {

inline constexpr const char* kKindSessionCalled = "session_called";
inline constexpr std::size_t kSessionNameChars = 48;
inline constexpr std::string_view kStockOpeningPrompt = "Let's begin";

struct CalledNames {
    std::string harness;
    std::string prompt;
    bool prompt_decided = false;  // a prompt name was stored, the opening was skipped, or a goal line was decided
    bool prompt_kept = false;     // the prompt half is a name, including one equal to the opening that came later
    bool opening_known = false;   // this session was given its opening word (empty: it sends none)
    std::string opening;
};

inline std::string_view trim_session_name(std::string_view text) {
    constexpr std::string_view kSpaces = " \t\n\r\f\v";
    const auto first = text.find_first_not_of(kSpaces);
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(kSpaces) - first + 1);
}

// v1 shortName (src/sync/tab_sessions.cpp): the first line that has anything on it, trimmed, at most 48 characters.
inline std::string kept_session_name(std::string_view text) {
    text = trim_session_name(text);
    text = trim_session_name(text.substr(0, text.find('\n')));
    std::size_t end = 0;
    for (std::size_t chars = 0; end < text.size() && chars < kSessionNameChars; ++chars) {
        ++end;
        while (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) ++end;
    }
    if (end > kSessionNameChars * 4) return {};
    std::string name(text.substr(0, end));
    if (end < text.size()) name += "\u2026";
    return name;
}

inline store::Bytes encode_called_names_v1(std::string_view harness, std::string_view prompt) {
    store::Writer w;
    w.u16(1);
    w.str(std::string(harness));
    w.str(std::string(prompt));
    return w.take();
}

inline store::Bytes encode_called_names(const CalledNames& names) {
    store::Writer w;
    w.u16(2);
    w.str(names.harness);
    w.str(names.prompt);
    std::uint8_t flags = 0;
    if (names.prompt_decided) flags = static_cast<std::uint8_t>(flags | 1u);
    if (names.prompt_kept) flags = static_cast<std::uint8_t>(flags | 2u);
    if (names.opening_known) flags = static_cast<std::uint8_t>(flags | 4u);
    w.u8(flags);
    w.str(names.opening);
    return w.take();
}

inline bool decode_called_names(store::ByteSpan data, CalledNames& out) {
    store::Reader r(data);
    const auto version = r.u16();
    if (version == 1) {
        out.harness = r.str();
        out.prompt = r.str();
        out.prompt_kept = false;
        out.opening_known = false;
        out.opening.clear();
        if (!r.ok() || !r.done()) return false;
        // An opening-only name from v1 is not a decision: the transcript can still name the session.
        const auto prompt = trim_session_name(out.prompt);
        if (!prompt.empty() &&
            (prompt == kStockOpeningPrompt || kept_session_name(prompt) == kept_session_name(kStockOpeningPrompt))) {
            out.prompt.clear();
            out.prompt_decided = false;
        } else {
            out.prompt_decided = !out.prompt.empty();
        }
        return true;
    }
    if (version != 2) return false;
    out.harness = r.str();
    out.prompt = r.str();
    const auto flags = r.u8();
    out.opening = r.str();
    if (!r.ok() || !r.done()) return false;
    out.prompt_decided = (flags & 1u) != 0;
    out.prompt_kept = (flags & 2u) != 0;
    out.opening_known = (flags & 4u) != 0;
    return true;
}

inline bool load_called_names(const store::Store& store, const std::string& session_id, CalledNames& out) {
    const auto rec = store.get(kKindSessionCalled, session_id);
    if (!rec) {
        out = {};
        return true;
    }
    return decode_called_names(rec->value, out);
}

inline store::Status write_called_names(store::Store& store, const std::string& session_id, const CalledNames& names) {
    const auto bytes = encode_called_names(names);
    if (const auto held = store.get(kKindSessionCalled, session_id); held && held->value == bytes) return store::Status::ok();
    return store.transact([&](store::Transaction& tx) {
        return tx.put(kKindSessionCalled, session_id, bytes);
    });
}

// The opening word this session skips when it is the first prompt. Unknown sessions use the stock word.
inline std::string_view opening_of(const CalledNames& names) {
    return names.opening_known ? std::string_view(names.opening) : kStockOpeningPrompt;
}

inline bool text_is_opening(std::string_view text, std::string_view opening) {
    if (opening.empty()) return false;
    text = trim_session_name(text);
    if (text == opening) return true;
    return kept_session_name(text) == kept_session_name(opening);
}

// What the menu shows from this record before it looks at the transcript. Empty: nothing here.
inline std::string called_label(const CalledNames& names) {
    if (!names.harness.empty()) return names.harness;
    if (names.prompt.empty() || !names.prompt_kept) {
        if (names.prompt.empty()) return {};
        if (text_is_opening(names.prompt, opening_of(names))) return {};
    }
    return names.prompt;
}

// The harness half. Empty clears it. The person's name and the prompt half stay as they are.
inline store::Status note_harness_session_name(store::Store& store, const std::string& session_id,
                                               std::string_view name) {
    CalledNames names;
    if (!load_called_names(store, session_id, names)) return store::Status::ok();
    const std::string kept = name.empty() ? std::string() : kept_session_name(name);
    if (names.harness == kept) return store::Status::ok();
    names.harness = kept;
    return write_called_names(store, session_id, names);
}

// A goal line decides the prompt half empty. A name already kept stays. Once decided, the transcript scans stop.
inline store::Status note_prompt_line_decided(store::Store& store, const std::string& session_id) {
    CalledNames names;
    if (!load_called_names(store, session_id, names)) return store::Status::ok();
    if (names.prompt_kept || names.prompt_decided) return store::Status::ok();
    names.prompt.clear();
    names.prompt_decided = true;
    names.prompt_kept = false;
    return write_called_names(store, session_id, names);
}

// The prompt half, once. A slash command is not a name. The opening word is skipped only when it is the first
// prompt (v1 sessionLabel skips session_new_prompt on the first person line). A later prompt is kept, and a prompt
// after that does not replace it.
inline store::Status note_prompt_session_name_once(store::Store& store, const std::string& session_id,
                                                   std::string_view prompt) {
    CalledNames names;
    if (!load_called_names(store, session_id, names)) return store::Status::ok();
    if (names.prompt_kept || (names.prompt_decided && !names.prompt.empty())) return store::Status::ok();
    const auto text = trim_session_name(prompt);
    if (text.empty() || text.front() == '/') return store::Status::ok();
    const auto kept = kept_session_name(text);
    if (kept.empty()) return store::Status::ok();
    if (!names.prompt_decided && text_is_opening(text, opening_of(names))) {
        names.prompt_decided = true;
        names.prompt.clear();
        names.prompt_kept = false;
        return write_called_names(store, session_id, names);
    }
    names.prompt = kept;
    names.prompt_decided = true;
    names.prompt_kept = true;
    return write_called_names(store, session_id, names);
}

// The opening word this session was given (ui_text session_new_prompt). Empty means a new session sends none.
inline store::Status note_session_opening(store::Store& store, const std::string& session_id,
                                          std::string_view opening) {
    CalledNames names;
    if (!load_called_names(store, session_id, names)) return store::Status::ok();
    if (names.opening_known && names.opening == opening) return store::Status::ok();
    names.opening_known = true;
    names.opening = std::string(opening);
    return write_called_names(store, session_id, names);
}

}  // namespace nexus::app::sync
