// nexus application, layer A7: the files board notes carry, as v1.0.80 kept them (src/server/note_store.h): in a
// directory beside the store, <state dir>/notes/files, one directory a note, never in the store or in memory.
//
// A note's files are staged first, whole and synced, in a directory of their own with a random name; then the note's
// one store commit names them ("<directory>/<name>", bus::NoteAttachment::content_id). So a note on the board always
// has its files, and a cut before the commit leaves only a directory no note names, which the next start sweeps
// (BusBoardHost::open_files). They are dropped once a taker has them all, or when the note's record goes.
// Imported files keep v1's layout, "<note id>/<name>" (engine/models/BoardFiles.tla).
//
// Copies and removals run on a worker thread; open, put and sweep at the start. A directory that the loop, or whoever
// drops a job, is done with is only named (doom), at the cost of a list's push; a worker then removes what is named
// (remove_doomed). Any number of threads may call these at once.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "app/broker/confined_io.h"

namespace nexus::app::broker {

class BoardFiles : public std::enable_shared_from_this<BoardFiles> {
public:
    // The directory, made (0700) when it is not there; null with why.
    static std::shared_ptr<BoardFiles> open(const std::string& root, std::string& why);

    // The files of one post on their way in. Its directory is doomed with it, unless the note's commit kept it.
    class Stage {
    public:
        ~Stage();
        Stage(const Stage&) = delete;
        Stage& operator=(const Stage&) = delete;
        // Copies the workspace file at <root>/<rel> in under name (confined_copy_new).
        bool add(const std::string& root, const std::string& rel, const std::string& name, std::uint64_t max_bytes,
                 const std::atomic<bool>& cancel, ConfinedCopy& out);
        // Makes the names durable, after the last add and before the commit.
        bool sync();
        // What the note's record says for name.
        std::string place(const std::string& name) const { return dir_ + "/" + name; }
        // The note is committed, or may be: its files stay.
        void keep() { kept_ = true; }

    private:
        friend class BoardFiles;
        Stage(std::shared_ptr<const BoardFiles> store, std::string dir)
            : store_(std::move(store)), dir_(std::move(dir)) {}
        const std::shared_ptr<const BoardFiles> store_;
        const std::string dir_;
        bool kept_ = false;
    };
    std::unique_ptr<Stage> stage(std::string& why) const;

    // Copies the file at place, whose bytes must hash to sha256, to a new file in a work directory.
    bool copy_out(const std::string& place, const std::string& sha256, const std::string& to_root,
                  const std::string& to_rel, const std::atomic<bool>& cancel, ConfinedCopy& out) const;
    // Removes the directory of a note's files, given any one's place.
    void drop(const std::string& place) const;
    // Names it for remove_doomed; cut before that, the next start's sweep has it.
    void doom(const std::string& place) const;
    bool has_doomed() const;
    void remove_doomed() const;

    // Writes one file at place, unless it is there whole already.
    bool put(const std::string& place, const std::string& bytes, const std::string& sha256, std::string& why) const;
    // Removes every directory but those the places are in; how many went.
    std::size_t sweep(const std::set<std::string>& places) const;

    const std::string& root() const { return root_; }
    // "<directory>/<name>", each a plain name.
    static bool place_ok(const std::string& place);

private:
    explicit BoardFiles(std::string root) : root_(std::move(root)) {}
    const std::string root_;
    mutable std::mutex mu_;
    mutable std::vector<std::string> doomed_;  // places
};

}  // namespace nexus::app::broker
