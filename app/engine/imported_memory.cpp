#include "app/engine/imported_memory.h"

#include <algorithm>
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

// Nothing has that name (a home on a disk that is not mounted is not there either). Any other failure to look is not that.
bool not_there(const fs::path& p) {
    std::error_code ec;
    return fs::symlink_status(p, ec).type() == fs::file_type::not_found;
}

// The mark's places, the one the memory is in first, then those it was in before; false when it cannot be read.
bool read_mark(const fs::path& mark, std::vector<fs::path>& places) {
    std::ifstream in(mark, std::ios::binary);
    if (!in) return false;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty()) places.emplace_back(line);
    }
    return !in.bad();
}

// `first` in front of the others.
bool put_first(const fs::path& mark, const fs::path& first, std::vector<fs::path>& places) {
    std::vector<fs::path> now = {first};
    std::string text = first.string() + "\n";
    for (const fs::path& p : places) {
        if (p == first) continue;
        now.push_back(p);
        text += p.string() + "\n";
    }
    if (!write_mark(mark, text)) return false;
    places = std::move(now);
    return true;
}

// Whether another AI's memory is recorded there now (where it was before is not its own any more).
bool another_ais(const fs::path& ais, const std::string& ai_name, const fs::path& place) {
    std::error_code ec;
    for (fs::directory_iterator it(ais, ec), end; !ec && it != end; it.increment(ec)) {
        std::vector<fs::path> places;
        if (it->path().filename() == ai_name || !read_mark(it->path() / std::string(kImportedMemoryMark), places)) continue;
        if (!places.empty() && places.front() == place) return true;
    }
    return false;
}

} // namespace

std::string imported_memory_dir(const std::string& state_dir, const std::string& ai_name, const std::string& home,
                                bool may_move, std::vector<std::string>* notes, ImportedMemoryStop stop,
                                const std::vector<std::string>& others) {
    std::error_code ec;
    const fs::path ours = fs::path(state_dir) / "ais" / ai_name;
    const fs::path mark = ours / std::string(kImportedMemoryMark);
    const fs::path brought = ours / "memory";
    if (!fs::is_regular_file(fs::symlink_status(mark, ec))) return {};
    const auto say = [&](const std::string& line) {
        if (notes != nullptr) notes->push_back("nexus-server: " + ai_name + "'s memory " + line);
    };
    std::vector<fs::path> places;
    if (!read_mark(mark, places)) {
        // Not known, so no other is made: the start is refused, since this is no directory.
        say("cannot be found: " + mark.string() + ", which says where it is, cannot be read");
        return mark.string();
    }
    const fs::path here = home.empty() ? fs::path() : fs::path(home) / "working-memory";
    // Another AI's: in a directory of its own, or recorded as its memory. Never taken, whatever is in it.
    const auto theirs = [&](const fs::path& p) {
        for (const std::string& dir : others) {
            const fs::path rel = p.lexically_relative(dir);
            if (!rel.empty() && *rel.begin() != "..") return true;
        }
        return another_ais(ours.parent_path(), ai_name, p);
    };
    // The answer, with a line when a directory it was in, or its home's, holds something as well.
    const auto use = [&](const fs::path& at) {
        std::vector<fs::path> all = places;
        if (std::find(all.begin(), all.end(), here) == all.end()) all.push_back(here);
        for (const fs::path& p : all) {
            if (!p.empty() && p != at && holds_something(p) && !theirs(p)) {
                say("is used in " + at.string() + ", and " + p.string() + " has files too: put together what is its own");
            }
        }
        return at.string();
    };

    if (holds_something(brought)) {
        if (!may_move) return brought.string();
        if (here.empty()) {
            say("from v1 is used in " + brought.string() + ": the AI has no home to itself");
            return use(brought);
        }
        if (theirs(here) || (!not_there(here) && (!real_dir(here) || holds_something(here)))) {
            if (theirs(here) || !real_dir(here)) {
                say("from v1 is used in " + brought.string() + ": " + here.string() +
                    (theirs(here) ? " is another AI's" : " is no directory"));
            }
            return use(brought);
        }
        if (!put_first(mark, here, places)) {
            say("from v1 is used in " + brought.string() + ": " + mark.string() + " cannot be written");
            return use(brought);
        }
        if (stop == ImportedMemoryStop::Recorded) return {};
        fs::rename(brought, here, ec);  // over an empty directory too, or nothing is changed
        if (!ec) return use(here);
        say("from v1 is used in " + brought.string() + ": it cannot be moved to " + here.string() + " (" + ec.message() + ")");
        return use(brought);
    }

    if (places.empty()) {
        if (make_private(brought)) say("was gone from " + brought.string() + ": made again, empty");
        return use(brought);
    }
    const fs::path at = places.front();
    const bool gone = not_there(at);
    if (!gone && (!real_dir(at) || holds_something(at))) return use(at);
    // Nothing is where it was last. It may be back where it was before, or the person moved the home, its memory with it.
    std::vector<fs::path> candidates(places.begin() + 1, places.end());
    if (!here.empty() && std::find(places.begin(), places.end(), here) == places.end()) candidates.push_back(here);
    for (const fs::path& p : candidates) {
        // One that cannot be listed is no answer: the start would be refused.
        if (!real_dir(p) || fs::is_empty(p, ec) || ec || theirs(p) || !put_first(mark, p, places)) continue;
        say("is in " + p.string() + " now, not in " + at.string());
        return use(p);
    }
    if (!gone) return use(at);
    if (make_private(at)) {
        say("was gone from " + at.string() + ": made again, empty");
        return use(at);
    }
    // The home it was in is gone too. An AI always has a memory: an empty one, where it works now, until the other is back.
    const fs::path fresh = here.empty() ? brought : here;
    const bool empty = real_dir(fresh) && fs::is_empty(fresh, ec) && !ec;
    if (fresh != at && (here.empty() || !theirs(here)) && (empty || make_private(fresh)) && (here.empty() || put_first(mark, here, places))) {
        say("was gone from " + at.string() + ", with the directory it was in: an empty one is used, in " + fresh.string());
        return use(fresh);
    }
    say("is gone from " + at.string() + ", and cannot be made there: put it back, or name another in ais.json");
    return use(at);
}

} // namespace nexus::app::engine
