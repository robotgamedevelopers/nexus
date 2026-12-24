// The window's own sync replica as the elements of its painter read it (app/engine/window_element_facts.h).
//
// Locked, it answers as if there were nothing. A transcript is decoded once for each version of its record and kept, by
// session, until the window locks or its server changes.
#pragma once

#include "app/engine/window_element_facts.h"
#include "app/engine/window_terminals.h"
#include "app/sync/session_cursor.h"
#include "app/sync/sync.h"
#include "app/window/window_shell.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

class WindowFactsReader final : public WindowFacts {
public:
    // The replica to read (null: none yet), and the window whose drafts and lock these are, set before each frame and
    // each input: nothing of the painter's runs before it.
    void set_source(const sync::WindowSync* sync, const window::WindowShell& shell);

    std::uint64_t version(std::string_view kind, std::string_view key) const override;
    bool record(std::string_view kind, std::string_view key, const BytesFn& read) const override;
    std::optional<TranscriptFacts> transcript(std::uint64_t session_id) const override;
    bool blob(std::string_view blob_id, const BytesFn& read) const override;
    std::string blob_refusal(std::string_view blob_id) const override;
    bool draft(std::uint64_t session_id, WindowDraft& out) const override;
    std::shared_ptr<const terminals::TerminalView> terminal(std::uint64_t tab) const override;
    void set_terminals(const WindowTerminals* terminals) { terminals_ = terminals; }

private:
    struct Decoded {
        std::uint64_t revision = 0;
        std::uint64_t open_turn_id = 0;
        std::vector<sync::SyncedTranscriptEntry> entries;
    };
    const sync::WindowSync* sync_ = nullptr;            // null while locked
    const window::WindowShell* shell_ = nullptr;        // null while locked
    const WindowTerminals* terminals_ = nullptr;        // null: no server; not read while locked
    mutable std::map<std::uint64_t, Decoded> transcripts_;   // by session; dropped when locked or the server changes
};

// What the elements write, into the window's shell; nothing while it is locked.
class WindowEditsWriter final : public WindowEdits {
public:
    void set_target(window::WindowShell& shell) { shell_ = &shell; }
    void set_terminals(WindowTerminals* terminals) { terminals_ = terminals; }

    bool set_draft(std::uint64_t session_id, const WindowDraft& draft) override;
    bool copy_text(std::string_view text) override;
    bool terminal_input(std::uint64_t tab, std::string_view bytes) override;
    bool terminal_resize(std::uint64_t tab, std::uint32_t columns, std::uint32_t rows) override;

private:
    window::WindowShell* shell_ = nullptr;
    WindowTerminals* terminals_ = nullptr;
};

}  // namespace nexus::app::engine
