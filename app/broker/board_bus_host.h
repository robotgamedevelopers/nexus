// nexus application: the board's BoardHost over v2's own parts. Notes are the A9 bus's (BusEngine board_post /
// board_take, one winner by the bus's CAS); a note's files are in BoardFiles, beside the store, and the note's record
// names each one's place, size and SHA-256. An import, and a store of a build before this one, hold the files as store
// records "bus.board_attachment" keyed "<note id>/<name>" (the layout app/migration/importer_board.cpp writes);
// open_files moves them out at the start.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>

#include "app/broker/board_tools.h"
#include "app/bus/bus.h"
#include "app/store/store.h"

namespace nexus::app::broker {

class BusBoardHost final : public BoardHost {
public:
    using OwnTempFn = std::function<std::string(const CallerContext&)>;

    BusBoardHost(bus::BusEngine& bus, store::Store& store, OwnTempFn own_temp = {})
        : bus_(bus), store_(store), own_temp_(std::move(own_temp)) {}

    // Keeps the notes' files under `root`, before any verb: files still in the store are moved there, one at a time, and
    // directories no note names (a post cut short, a drop cut short) are swept. While a note is set aside
    // (bus.quarantine: damaged, or a newer build's), which may name files and cannot say so, nothing unnamed is removed.
    // False with why: the board then takes no files. True with why: a file could not be moved, and stays in the store.
    bool open_files(const std::string& root, std::string& why);

    bool visible(const std::string& ai, std::vector<BoardNoteInfo>& out, std::string& why) override;
    bool is_ai(const std::string& name, std::string& canonical) override;
    // After each tick of the bus, which drops the records of notes taken 30 days ago: the files a taker never had whole
    // are doomed with them. True when a worker has directories to remove (BoardFiles::remove_doomed).
    bool doom_outdated();

    bool may_post(const std::string& ai, const std::string& to, const std::string& text, std::string& why) override;
    bool post(const std::string& ai, const std::string& to, const std::string& text,
              const std::vector<BoardFileInfo>& files, BoardFiles::Stage* stage, std::string& id,
              std::string& why) override;
    std::shared_ptr<BoardFiles> files() override { return files_; }
    bool take(const std::string& ai, const std::string& note_id, std::string& why) override;
    std::string own_temp(const CallerContext& caller) override { return own_temp_ ? own_temp_(caller) : std::string(); }

    static constexpr const char* kAttachmentKind = "bus.board_attachment";

private:
    bus::BusEngine& bus_;
    store::Store& store_;
    OwnTempFn own_temp_;
    std::shared_ptr<BoardFiles> files_;
    std::map<std::string, std::string> stuck_;  // places open_files could not move, and why
};

}  // namespace nexus::app::broker
