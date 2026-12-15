// The notes' store (sync/notes.h; docs/notes.md): <server dir>/notes/
//
//   notes          the wakes and the board (sync::encodeNotes), replaced whole by a write to notes.tmp, fsync and
//                  rename, so that a crash leaves the old or the new, never half of one
//   files/<id>/    the files a board note carries, copied in when it is posted, removed when it is taken
//
// The server's own: it outlives every driver, swap and install, as the session store does. Files come in only from
// inside the posting AI's work directory or the temporary directory (nexus's file rule: the work dir and tmp, never
// home), checked on the open file itself and copied from it, and go out only into the reader's work directory, never
// over a file or link that is there (O_EXCL, O_NOFOLLOW).
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "server/reply_image.h"
#include "sync/notes.h"

namespace nexus::server {

class NoteStore {
public:
    explicit NoteStore(std::string dir) : dir_(std::move(dir)) {}

    // Read the notes (none yet: empty). An unreadable file is moved aside to notes.unreadable, said in *why, and the
    // notes start empty; false only when even that failed.
    bool open(std::string* why);
    sync::Notes& notes() { return notes_; }
    const sync::Notes& notes() const { return notes_; }
    // Write the notes as they are now; false with why (the caller puts back what it changed).
    bool save(std::string* why);

    // Files checked and held open: what is copied in is what was checked, whatever happens to the paths since (a file
    // swapped for a symbolic link, a directory renamed). Closed when it goes; moved, never copied (a worker takes it).
    class Staged {
    public:
        Staged() = default;
        Staged(const Staged&) = delete;
        Staged& operator=(const Staged&) = delete;
        Staged(Staged&& other) noexcept : files(std::move(other.files)), fds(std::move(other.fds)) { other.fds.clear(); }
        Staged& operator=(Staged&&) = delete;
        ~Staged();
        std::vector<sync::NoteFile> files;   // name and checked size, in order
        std::vector<int> fds;                // each one's open file
    };

    // The files to attach, checked, inside `scope` (Drivers::fileScope: the AI's work directory and the temporary
    // directory, less what the wall keeps out; relative paths are under roots[0]). In this order, so that no path
    // outside is ever opened (a privacy prompt, a dead mount) and the answer never says whether one exists:
    //   - at most kMaxFilesPerNote paths, before anything is looked at;
    //   - each path as written: plain (no ., .. or empty part), under a root, under no denied folder, else one answer,
    //     "outside your work directory", whether or not it exists;
    //   - opened from its root's directory a part at a time (openat, O_NOFOLLOW: never through a symbolic link);
    //   - the open file's own path (F_GETPATH, /proc/self/fd) under a root and no denied folder again; a regular file
    //     with one link (a hard link would carry a file from outside in); named once; within the size caps.
    bool check(const std::vector<std::string>& paths, const ImageScope& scope, Staged* staged, std::string* why) const;
    // Copy checked files into files/<dirName>/ from the files held open, each at most its checked size; false with
    // why, and nothing left of them. Touches only that folder and `staged`: safe on a worker thread.
    bool copyIn(const std::string& dirName, const Staged& staged, std::string* why) const;
    // Rename files/<from>/ (copied in under a name of its own) to note `id`'s; false with why.
    bool adopt(const std::string& from, const std::string& id, std::string* why);
    struct PinnedDir {
        int fd = -1;
        PinnedDir() = default;
        explicit PinnedDir(int f) : fd(f) {}
        PinnedDir(const PinnedDir&) = delete;
        PinnedDir& operator=(const PinnedDir&) = delete;
        PinnedDir(PinnedDir&& other) noexcept : fd(other.fd) { other.fd = -1; }
        PinnedDir& operator=(PinnedDir&& other) noexcept {
            if (this != &other) {
                reset();
                fd = other.fd;
                other.fd = -1;
            }
            return *this;
        }
        ~PinnedDir() { reset(); }
        void reset(int f = -1);
    };

    // Copy note n's files (all, or the one named) into scope.roots[0], the reader's work directory, never over a file
    // or link there: the directory opened without following a last link, its own path checked under the scope, each
    // file made new from it (openat, O_EXCL, O_NOFOLLOW). The names copied, or false with why and nothing copied.
    // When `workDir` is provided, keeps the pinned O_DIRECTORY|O_NOFOLLOW descriptor open for caller rollback.
    // Reads only the store's files: safe on a worker thread.
    bool copyOut(const sync::BoardNote& n, const std::string& name, const ImageScope& scope,
                 std::vector<std::string>* copied, std::string* why, PinnedDir* workDir = nullptr,
                 std::vector<std::pair<std::uint64_t, std::uint64_t>>* copiedInodes = nullptr) const;
    void removeFiles(const std::string& id) const;

    const std::string& dir() const { return dir_; }

private:
    std::string dir_;
    sync::Notes notes_;
};

// Whether `path` is `dir` or under it, by the text alone (both absolute, plain).
bool underDir(const std::string& path, const std::string& dir);

} // namespace nexus::server
