// A nexus_* tool's answer too large for one turn, given as v1.0.80's drivers give it (drivers/rpc/nexus_rpc/result_cap.py,
// drivers/claude/src/result-cap.ts; docs/policy.md, "A tool answer too large for one turn"): one of up to 64 KiB of text is
// given whole. Of a larger one the AI is given the start, and a note that names a file in its own work directory with the
// whole of it: a harness that is handed more cuts it itself, or keeps it where the AI's wall hides it.
#pragma once

#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>

namespace nexus::app::broker {

inline constexpr std::size_t kLongAnswerBytes = 64u * 1024u;          // the largest given whole
inline constexpr std::size_t kLongAnswerHeadBytes = 8u * 1024u;       // of a larger one, what is shown
inline constexpr std::size_t kLongAnswerFileBytes = 64u * 1024u * 1024u;  // the most a file holds
inline constexpr std::size_t kLongAnswerFilesKept = 32;               // a session's newest

// One session's files: <work_dir>/.nexus-spill-<random>/<n>-<tool>.txt, private to the login and never shown by git. The
// folder is made for the first; once quiet, housekeeping removes it (app/jobs/housekeep.cpp), and a later file has a new one.
class LongAnswerFiles {
public:
    // `suffix` ends the folder's name; unset: 12 random hex digits.
    explicit LongAnswerFiles(std::string work_dir, std::function<std::string()> suffix = {});

    [[nodiscard]] const std::string& work_dir() const { return work_dir_; }
    // Writes `text` (its first kLongAnswerFileBytes) to a new file. False: nothing is there, and `why` says why. It waits for
    // the disk, so never on the server's loop; one file at a time.
    bool write(std::string_view tool, std::string_view text, std::string& path, std::string& why);

private:
    const std::string work_dir_;
    const std::function<std::string()> suffix_;
    std::mutex mu_;
    std::string root_, folder_;  // work_dir_ as the disk names it, and the folder in it
    std::size_t count_ = 0;
    std::deque<std::string> files_;
};

// A tools/call's JSON-RPC response as the AI is given it: unchanged when its text fits. With no `files` nothing is written,
// and the note says `why_none`. A failed call's last lines, and a nexus_secrets exec's exit line, are shown too: its error
// is there.
std::string fit_long_answer(std::string response, std::string_view tool, LongAnswerFiles* files, const std::string& why_none);

}  // namespace nexus::app::broker
