// What a paste or a drop is taken as. v1.0.80 src/paste_read.h PasteJoin, once both of its
// answers are already in one input: a failed read, else the files, else an image, else the text.
// A paste of files does not also insert the text.
//
// The bytes are read off the window's loop. PromptDropSource keeps a drop's files open until those reads end.
#pragma once

#include "core/platform/platform.h"

#include <cstdint>
#include <map>
#include <memory>
#include <condition_variable>
#include <mutex>
#include <string>
#include <vector>

namespace nexus::app::engine {

enum class PromptFileStep : std::uint8_t {
    Failed,   // say so, and attach nothing
    Files,    // attach the paths, and do not insert the text
    Image,    // read the handle and attach one image
    Text,     // insert the text
    Nothing,
};

inline PromptFileStep prompt_file_step(bool read_failed, bool has_files, bool has_image,
                                       bool has_text) noexcept {
    if (read_failed) return PromptFileStep::Failed;
    if (has_files) return PromptFileStep::Files;
    if (has_image) return PromptFileStep::Image;
    if (has_text) return PromptFileStep::Text;
    return PromptFileStep::Nothing;
}

// One drop's open files. The engine keeps its own copy until that drop's reads finish, so the caller may end its
// copy and remove the paths as soon as take_clipboard returns. Opening does not read the bytes.
struct PromptDropBody {
    PromptDropBody() = default;
    PromptDropBody(const PromptDropBody&) = delete;
    PromptDropBody& operator=(const PromptDropBody&) = delete;
    ~PromptDropBody();

    std::string path;
    std::intptr_t fd = -1;
    std::uint64_t size = 0;
    bool known_size = false;
    bool directory = false;
};

class PromptDropSource {
public:
    PromptDropSource() = default;
    explicit PromptDropSource(std::string path);
    void end() { body.reset(); }

    std::shared_ptr<PromptDropBody> body;
};

// Files of one drop take turns in the order they were given. The stat runs first; the turn is the budget.
struct PromptFileOrder {
    std::mutex mu;
    std::condition_variable cv;
    std::uint64_t admit = 1;
    std::map<std::uint64_t, std::uint64_t> reserved;
};

struct PromptFileJob {
    std::uint64_t load = 0;
    std::uint64_t session = 0;
    std::string name;
    std::string path;
    PromptDropSource source;
    std::shared_ptr<core::platform::Handle> image;
    std::uint64_t image_bytes = 0;
    bool is_image = false;
    std::uint64_t order = 0; // 0: an image, which does not take a file's turn
    std::shared_ptr<PromptFileOrder> gate;
};

struct PromptFileResult {
    std::uint64_t load = 0;
    std::uint64_t session = 0;
    std::string error;
    std::vector<std::uint8_t> bytes;
};

struct PromptFileInbox {
    std::mutex mu;
    std::vector<PromptFileResult> done;
};

struct PromptFileSlot {
    std::shared_ptr<PromptFileInbox> inbox = std::make_shared<PromptFileInbox>();
    std::vector<PromptFileJob> queued;
    std::shared_ptr<PromptFileOrder> gate = std::make_shared<PromptFileOrder>();
    std::uint64_t next = 1;
    std::uint64_t next_order = 1;
};

}  // namespace nexus::app::engine
