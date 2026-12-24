#include "app/engine/imported_memory.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

namespace fs = std::filesystem;

namespace {

bool real_dir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(fs::symlink_status(p, ec));
}

// A directory with something in it (one that cannot be read counts: it is never written over).
bool holds_something(const fs::path& p) {
    std::error_code ec;
    return real_dir(p) && (!fs::is_empty(p, ec) || ec);
}

#if !defined(_WIN32)
bool synced(int fd) {
#if defined(__APPLE__) && defined(F_FULLFSYNC)
    if (::fcntl(fd, F_FULLFSYNC) == 0) return true;
#endif
    return ::fsync(fd) == 0;
}

bool sync_path(const fs::path& p) {
    const int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const bool ok = synced(fd);
    ::close(fd);
    return ok;
}
#endif

// Made owner only. An AI at work in the home may put a link there at once: its mode is never set through one.
bool make_private(const fs::path& p) {
#if defined(_WIN32)
    std::error_code ec;
    return fs::create_directory(p, ec) && !ec;
#else
    if (::mkdir(p.c_str(), 0700) != 0) return false;
    const int fd = ::open(p.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    const bool ok = ::fchmod(fd, 0700) == 0;
    ::close(fd);
    return ok;
#endif
}

// Replaced whole and on the disk before the caller goes on, so a stop or a power loss leaves the old text or the new, and
// never a moved memory whose place is not recorded.
bool write_mark(const fs::path& mark, const std::string& text) {
    fs::path part = mark;
    part += ".new";
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out.flush()) return false;
    }
    std::error_code ec;
#if !defined(_WIN32)
    if (!sync_path(part)) return false;
#endif
    fs::rename(part, mark, ec);
    if (ec) return false;
#if !defined(_WIN32)
    return sync_path(mark.parent_path());
#else
    return true;
#endif
}

} // namespace

std::string imported_memory_dir(const std::string& state_dir, const std::string& ai_name, const std::string& home,
                                bool may_move, std::vector<std::string>* notes, ImportedMemoryStop stop) {
    std::error_code ec;
    const fs::path ours = fs::path(state_dir) / "ais" / ai_name;
    const fs::path mark = ours / std::string(kImportedMemoryMark);
    const fs::path brought = ours / "memory";
    if (!fs::is_regular_file(fs::symlink_status(mark, ec))) return {};
    const auto say = [&](const std::string& line) {
        if (notes != nullptr) notes->push_back("nexus-server: " + ai_name + "'s memory " + line);
    };

    if (!holds_something(brought)) {
        std::ifstream in(mark, std::ios::binary);
        std::string place((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        while (!place.empty() && place.back() == '\n') place.pop_back();
        if (place.empty()) {
            if (make_private(brought)) say("was gone from " + brought.string() + ": made again, empty");
            return brought.string();
        }
        const fs::path at(place);
        const bool gone = !fs::exists(fs::symlink_status(at, ec));
        if (!gone && (!real_dir(at) || holds_something(at))) return place;
        // Nothing is where it was put. The person may have moved the home, its memory with it.
        const fs::path here = home.empty() ? fs::path() : fs::path(home) / "working-memory";
        if (!here.empty() && here != at && holds_something(here) && write_mark(mark, here.string() + "\n")) {
            say("is in " + here.string() + " now, not in " + place);
            return here.string();
        }
        if (!gone) return place;
        if (make_private(at)) {
            say("was gone from " + place + ": made again, empty");
            return place;
        }
        // The home it was in is gone too. An AI always has a memory: an empty one, where it works now.
        const fs::path fresh = here.empty() ? brought : here;
        if (fresh != at && (real_dir(fresh) || make_private(fresh)) &&
            (here.empty() || write_mark(mark, here.string() + "\n"))) {
            say("was gone from " + place + ", with the directory it was in: made again, empty, in " + fresh.string());
            return fresh.string();
        }
        say("is gone from " + place + ", and cannot be made there: put it back, or name another in ais.json");
        return place;
    }
    if (!may_move) return brought.string();
    if (home.empty()) {
        say("from v1 is used in " + brought.string() + ": the AI has no home to itself");
        return brought.string();
    }
    const fs::path place = fs::path(home) / "working-memory";
    if (fs::exists(fs::symlink_status(place, ec)) && (!real_dir(place) || holds_something(place))) {
        say("from v1 is used in " + brought.string() + ": " + place.string() + " is there already");
        return brought.string();
    }
    if (!write_mark(mark, place.string() + "\n")) {
        say("from v1 is used in " + brought.string() + ": " + mark.string() + " cannot be written");
        return brought.string();
    }
    if (stop == ImportedMemoryStop::Recorded) return {};
    fs::rename(brought, place, ec);  // over an empty directory too, or nothing is changed
    if (!ec) return place.string();
    say("from v1 is used in " + brought.string() + ": it cannot be moved to " + place.string() + " (" + ec.message() + ")");
    return brought.string();
}

} // namespace nexus::app::engine
