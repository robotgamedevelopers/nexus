#include "app/engine/imported_memory.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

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

bool make_private(const fs::path& p) {
    std::error_code ec;
    if (!fs::create_directory(p, ec) || ec) return false;
    fs::permissions(p, fs::perms::owner_all, ec);
    return !ec;
}

// Replaced whole, so a stop leaves the old text or the new.
bool write_mark(const fs::path& mark, const std::string& text) {
    fs::path part = mark;
    part += ".new";
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out.flush()) return false;
    }
    std::error_code ec;
    fs::rename(part, mark, ec);
    return !ec;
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
        const fs::path at = place.empty() ? brought : fs::path(place);
        if (!fs::exists(fs::symlink_status(at, ec)) && make_private(at)) say("was gone from " + at.string() + ": made again, empty");
        return at.string();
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
