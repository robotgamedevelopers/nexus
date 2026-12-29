// What a paste or a drop is taken as. v1.0.80 src/paste_read.h PasteJoin, once both of its
// answers are already in one input: a failed read, else the files, else an image, else the text.
// A paste of files does not also insert the text.
//
// The bytes are read off the window's loop. PromptDropSource keeps a drop's files open until those reads end.
#pragma once

#include "core/platform/platform.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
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

enum class PromptFileWork : std::uint8_t { Stat, Read };

struct PromptFileJob {
    std::uint64_t load = 0;
    std::uint64_t session = 0;
    std::string name;
    std::string path;
    PromptDropSource source;
    std::shared_ptr<core::platform::Handle> image;
    std::uint64_t image_bytes = 0;
    bool is_image = false;
    PromptFileWork work = PromptFileWork::Stat;
    std::uint64_t order = 0;
    std::uint64_t admitted_size = 0;
};

// What a reader posts. The reader never holds the window. The window admits a stat and starts the read.
struct PromptFileNote {
    PromptFileWork work = PromptFileWork::Stat;
    std::uint64_t load = 0;
    std::uint64_t session = 0;
    std::uint64_t order = 0;
    bool directory = false;
    bool known = false;
    std::uint64_t size = 0;
    std::string error;
    std::vector<std::uint8_t> bytes;
    PromptFileJob job;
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
    std::map<std::uint64_t, std::uint64_t> reserved;
    // Orders still waiting on a stat, and the frame time they were listed, in seconds.
    std::map<std::uint64_t, double> awaiting;
    // Stats that arrived before every earlier order had arrived or aged out.
    std::map<std::uint64_t, PromptFileNote> held;
    std::map<std::uint64_t, std::uint64_t> order_of_load;
    std::uint64_t next = 1;
    std::uint64_t next_order = 1;
};

// v1.0.80 src/frame_host.h kAttachmentReaders, src/frame_host.cpp startReads. Four readers, one queue.
// They share this pool and nothing of the window. A reader blocked in one file leaves the other three free.
struct PromptFilePool : std::enable_shared_from_this<PromptFilePool> {
    static constexpr int kReaders = 4;

    std::mutex mu;
    std::condition_variable cv;
    std::deque<PromptFileJob> queue;
    std::vector<PromptFileNote> notes;
    std::unordered_set<std::uint64_t> skipped;
    int busy = 0;
    int live = 0;
    int spawned = 0;
    int exited = 0;
    int spawn_limit = -1;
    bool stopping = false;
    bool started = false;
    std::vector<std::thread> threads;

    void ensure_started();
    // False when no reader could start. The caller fails the chip.
    bool enqueue(PromptFileJob job);
    void set_spawn_limit_for_test(int limit);
    void skip(std::uint64_t load);
    std::vector<PromptFileNote> drain();
    void shutdown();
    void wait_until_exited();
    // Wakes when a note is posted, a reader goes idle, or the pool is stopping. Not for the window's thread.
    void wait_until_progress();

private:
    void reader();
};


// The read after a size was admitted. A test calls it with 0 against a file that is no longer empty.
bool prompt_file_read_admitted(const std::string& path, const std::string& name, std::uint64_t admitted,
                               std::string& bytes, std::string& error);

}  // namespace nexus::app::engine
