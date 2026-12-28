// The window's own sync replica as the elements of its painter read it (app/engine/window_element_facts.h).
//
// Locked, it answers as if there were nothing. A transcript is decoded once for each version of its record, and again
// when older entries of it or a new snapshot came, and kept, by session, until the window locks or its server changes.
#pragma once

#include "app/engine/window_element_facts.h"
#include "app/engine/window_terminals.h"
#include "app/sync/session_cursor.h"
#include "app/sync/sync.h"
#include "app/sync/transcript_log.h"
#include "app/window/window_shell.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::engine {

class WindowSecrets;

class WindowFactsReader final : public WindowFacts {
public:
    // The replica to read (null: none yet), and the window whose drafts, reply images and lock these are, set before each frame and
    // each input: nothing of the painter's runs before it.
    // For a check: how many sealed entries were decoded since the start.
    std::uint64_t entries_decoded() const noexcept { return entries_decoded_; }
    void set_source(const sync::WindowSync* sync, window::WindowShell& shell);

    std::uint64_t version(std::string_view kind, std::string_view key) const override;
    bool record(std::string_view kind, std::string_view key, const BytesFn& read) const override;
    std::optional<TranscriptFacts> transcript(std::uint64_t session_id) const override;
    bool blob(std::string_view blob_id, const BytesFn& read) const override;
    std::string blob_refusal(std::string_view blob_id) const override;
    ReplyImageHeld reply_image(std::uint64_t session_id, std::string_view path, std::string_view alt) const override;
    std::string_view secret_text() const override;
    std::string_view vault_text() const override;
    void set_secrets(const WindowSecrets* secrets) { secrets_ = secrets; }
    std::string home() const override { return home_; }
    void set_home(std::string home) { home_ = std::move(home); }
    bool draft(std::uint64_t session_id, WindowDraft& out) const override;
    bool draft_image(std::uint64_t session_id, std::size_t index, const BytesFn& read) const override;
    const window::SentPicture* sent_picture(std::uint64_t session_id, std::string_view line) const override;
    std::string_view sent_message(std::uint64_t session_id, const std::string& text) const override;
    std::shared_ptr<const terminals::TerminalView> terminal(std::uint64_t tab) const override;
    void set_terminals(const WindowTerminals* terminals) { terminals_ = terminals; }

private:
    struct Decoded {
        std::uint64_t revision = 0;                  // another each time it is read
        // The record's version, the oldest entry the window held, and the snapshots it had taken: one made for another view
        // (hide mode) has other entries at the same version.
        std::uint64_t version = 0, first = 0, snapshots = 0;
        std::uint64_t open_turn_id = 0;
        std::vector<sync::SyncedTranscriptEntry> entries;
        std::uint64_t sealed_revision = 0;           // another each time they are read whole
        std::size_t sealed = 0;                      // how many of them are sealed, before the head's tail
        std::vector<std::uint64_t> versions;         // of each sealed one's record
        std::optional<sync::TranscriptHead> head;    // none for a transcript kept whole in one record
    };
    bool read_tail(const sync::TranscriptHead& head, Decoded& held) const;
    bool read_changed(const sync::TranscriptHead& head, std::uint64_t first, Decoded& held) const;
    mutable std::uint64_t entries_decoded_ = 0;
    mutable std::uint64_t reads_ = 0, whole_reads_ = 0;   // never start again: who reads outlives a lock, and compares
    const sync::WindowSync* sync_ = nullptr;            // null while locked
    window::WindowShell* shell_ = nullptr;              // null while locked
    const WindowSecrets* secrets_ = nullptr;
    std::string home_;
    const WindowTerminals* terminals_ = nullptr;        // null: no server; not read while locked
    mutable std::map<std::uint64_t, Decoded> transcripts_;   // by session; dropped when locked or the server changes
};

// What the elements write, into the window's shell; nothing while it is locked.
class WindowEditsWriter final : public WindowEdits {
public:
    void set_target(window::WindowShell& shell) {
        shell_ = &shell;
        if (!shell.client_lock().draws_content()) clips_.clear();
    }
    void set_terminals(WindowTerminals* terminals) { terminals_ = terminals; }

    bool set_draft(std::uint64_t session_id, const WindowDraft& draft) override;
    bool set_secret(std::string_view text) override;
    bool copy_text(std::string_view text) override;
    bool copy(const WindowClip& clip) override;
    bool hand_over(const std::string& id, WindowClip clip) override;

    // What an element handed over under `id`, or null; and letting all of it go.
    const WindowClip* clip(const std::string& id) const;
    void forget_clips() { clips_.clear(); }
    bool terminal_input(std::uint64_t tab, std::string_view bytes) override;
    bool terminal_resize(std::uint64_t tab, std::uint32_t columns, std::uint32_t rows) override;

private:
    window::WindowShell* shell_ = nullptr;
    std::map<std::string, WindowClip> clips_;
    WindowTerminals* terminals_ = nullptr;
};

}  // namespace nexus::app::engine
