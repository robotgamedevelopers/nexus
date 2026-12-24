// What the window remembers of the transcript's moving part between the game and the element that draws it (piece W2):
// the last thing asked of the element, whether something is selected, and the find bar. v1.0.80: View::find,
// View::sessionOutputs' find, and followSession (src/view.cpp). WindowShell holds one. Pure.
//
// The find bar belongs to one session of one tab: another tab in front closes it; another session of the same tab puts
// it away with that session, and it comes back with it, its query as it was.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace nexus::app::window {

struct TranscriptControl {
    static constexpr std::size_t kMaxQueryBytes = 256;   // v1: TranscriptFind::kMaxQueryBytes

    // The request the element carries out when the serial moves, for the session it was made in.
    std::uint64_t serial = 0;
    std::uint64_t asked_session = 0;
    std::string what;

    bool selected = false;

    bool find_open = false;
    std::uint64_t focus = 0;       // moves each time the bar is opened: its field takes the keyboard, all selected
    std::string query;             // kept while the bar is closed: opening it again offers it
    std::uint64_t current = 0, total = 0;
    bool capped = false;

    void ask(std::string_view request) {
        ++serial;
        asked_session = session_;
        what = std::string(request);
    }

    // The tab in front and the session it shows (0: none, or no AI's tab).
    void follow(std::uint64_t tab, std::uint64_t session) {
        if (tab == tab_ && session == session_) return;
        const bool same_tab = tab == tab_;
        if (same_tab && session_ != 0) {
            if (find_open) queries_[session_] = query;
            find_open = false;
            const auto kept = queries_.find(session);
            if (kept != queries_.end()) {
                find_open = true;
                query = kept->second;
                queries_.erase(kept);
            }
        } else {
            find_open = false;
        }
        tab_ = tab;
        session_ = session;
        selected = false;
        count(0, 0, false);
    }

    std::uint64_t session() const noexcept { return session_; }

    bool open_find() {
        if (session_ == 0) return false;
        find_open = true;
        ++focus;
        ask("find_open");
        return true;
    }
    void close_find() { find_open = false; }

    void set_query(std::string_view text) {
        if (text.size() > kMaxQueryBytes) {
            std::size_t n = kMaxQueryBytes;   // the cut falls before a character's first byte
            while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0) == 0x80) --n;
            text = text.substr(0, n);
        }
        query = std::string(text);
    }

    void count(std::uint64_t at, std::uint64_t of, bool more) {
        current = at;
        total = of;
        capped = more;
    }

private:
    std::uint64_t tab_ = 0, session_ = 0;
    std::map<std::uint64_t, std::string> queries_;   // of the sessions put away with their bar open
};

}  // namespace nexus::app::window
