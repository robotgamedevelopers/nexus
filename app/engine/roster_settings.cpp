#include "app/engine/roster_settings.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <system_error>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {
namespace {

namespace fs = std::filesystem;

std::string trim_slashes(std::string p) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    return p;
}

std::string_view trim_space(std::string_view v) {
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.remove_prefix(1);
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.remove_suffix(1);
    return v;
}

// One file, at most `limit` bytes of it; empty when it cannot be read (v1's readSmallFile).
std::string read_small_file(const std::string& path, std::size_t limit) {
    std::string text;
    if (std::ifstream in{path, std::ios::binary}) {
        text.resize(limit);
        in.read(text.data(), static_cast<std::streamsize>(text.size()));
        text.resize(static_cast<std::size_t>(in.gcount()));
    }
    return text;
}

// v1's foldCase (src/policy/host.cpp:664-672): macOS's disks compare without case.
std::string fold_case(std::string_view s) {
    std::string out(s);
#if defined(__APPLE__)
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
#endif
    return out;
}

// macOS's firmlink spelling of the data volume: /System/Volumes/Data/Users/x is /Users/x (as the wall folds it,
// app/wall/policy.cpp fold_firmlink). Without this, an old home spelled so would pass every place check below.
std::string fold_firmlink(std::string p) {
    static const std::string kFirmlink = "/System/Volumes/Data";
    if (p == kFirmlink) return "/";
    if (p.size() > kFirmlink.size() && p.compare(0, kFirmlink.size(), kFirmlink) == 0 && p[kFirmlink.size()] == '/') {
        return p.substr(kFirmlink.size());
    }
    return p;
}

// v1's under (host.cpp:674-678): `path` is `root` or inside it.
bool under(const std::string& path, const std::string& root) {
    const std::string p = fold_case(path);
    const std::string r = fold_case(root);
    return p == r || (p.size() > r.size() && p.compare(0, r.size(), r) == 0 && (r == "/" || p[r.size()] == '/'));
}

// v1's plain (host.cpp:680-691): absolute, no empty, "." or ".." part, no trailing slash.
bool plain(const std::string& path) {
    if (path.size() < 2 || path[0] != '/' || path.back() == '/') return false;
    std::size_t start = 1;
    while (start <= path.size()) {
        const auto end = std::min(path.find('/', start), path.size());
        const auto part = std::string_view(path).substr(start, end - start);
        if (part.empty() || part == "." || part == "..") return false;
        start = end + 1;
    }
    return true;
}

// v1's canonicalOrPlain (host.cpp:692-704).
std::string canonical_or_plain(const std::string& path) {
    std::error_code ec;
    fs::path p = fs::weakly_canonical(path, ec);
    if (ec) p = fs::path(path).lexically_normal();
    return trim_slashes(p.generic_string());
}

// Makes `dir` and every missing level above it, each owner only (0700), as v1's makeDefaultHome does level by level
// (ai_health.cpp:396-406) and v1's drivers make the memory place (mkdirSync recursive, mode 0700). False with `why`
// when a level could not be made.
bool make_private_dirs(const std::string& dir, std::string& why) {
#if defined(_WIN32)
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) why = ec.message();
    return !ec;
#else
    for (std::size_t i = 1; i <= dir.size(); ++i) {
        if (i != dir.size() && dir[i] != '/') continue;
        const std::string level = dir.substr(0, i);
        if (::mkdir(level.c_str(), 0700) == 0) {
            // The umask may have taken bits off the one just made; never through a link put in its place, and
            // never to a directory that was already there.
            const int fd = ::open(level.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (fd >= 0) {
                (void)::fchmod(fd, 0700);
                ::close(fd);
            }
        } else if (errno != EEXIST) {
            why = level + ": " + std::generic_category().message(errno);
            return false;
        }
    }
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) {
        why = dir + ": not a directory";
        return false;
    }
    return true;
#endif
}

} // namespace

bool is_machine_name(std::string_view name) {
    if (name.empty() || name.size() > 253 || name.front() == '.' || name.front() == '-') return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.';
    });
}

std::string server_machine(std::string_view configured, std::string_view host_name) {
    if (!configured.empty()) return std::string(configured);
    const std::string_view short_name = host_name.substr(0, host_name.find('.'));
    return is_machine_name(short_name) ? std::string(short_name) : std::string();
}

RosterAiSettings roster_ai_settings(const migration::V1Registry& reg, std::size_t index, std::string_view account) {
    RosterAiSettings out;
    if (index >= reg.ais.size()) return out;  // an AI the registry does not hold: limited, the safe direction
    const migration::V1Ai& ai = reg.ais[index];

    // accounts::limitedFor: the AI's "limit"; else an account the files do not name, or an API-billed one.
    if (ai.limit) {
        out.limited = true;
    } else if (account.empty()) {
        out.limited = false;
    } else {
        const auto acc = std::find_if(reg.accounts.begin(), reg.accounts.end(),
                                      [&](const migration::V1Account& a) { return a.name == account; });
        out.limited = acc == reg.accounts.end() || acc->billing == migration::V1Billing::Api;
    }

    // Registry::maxSubagents.
    out.max_subagents = drivers::clamp_max_subagents(
        ai.max_subagents ? *ai.max_subagents : reg.max_subagents_default.value_or(drivers::kDefaultMaxSubagents));

    // Registry::memoryOn: a directory named is memory on; else the AI's true or false; else the file's default.
    out.memory_on = !ai.memory_dir.empty() || (ai.memory_on.has_value() ? *ai.memory_on : reg.memory_default);
    if (out.memory_on) out.memory_dir = ai.memory_dir;

    out.old_homes = ai.old_homes;
    out.keeps_out = reg.limit_keeps_out;
    out.home_root = reg.home_root;
    out.instances = ai.instances;
    return out;
}

bool same_machine(std::string_view machine, std::string_view self, std::string_view host_name) {
    auto same = [](std::string_view a, std::string_view b) {
        return !b.empty() && a.size() == b.size() &&
               std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                   return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
               });
    };
    return same(machine, self) || same(machine, host_name);
}

std::string ai_home_root(const RosterAiSettings& s, std::string_view login_home) {
    if (!s.home_root.empty()) return s.home_root;
    if (login_home.empty() || login_home.front() != '/') return {};
    const std::string h = trim_slashes(std::string(login_home));
    return (h == "/" ? std::string() : h) + "/" + std::string(kHomeRootUnderHome);
}

std::string default_memory_dir(std::string_view login_home, std::string_view ai_name) {
    if (login_home.empty() || login_home.front() != '/' || ai_name.empty()) return {};
    const std::string h = trim_slashes(std::string(login_home));
    return (h == "/" ? std::string() : h) + "/" + std::string(kAisUnderHome) + "/" + std::string(ai_name) + "/memory";
}

std::vector<std::string> old_homes_granted(const std::vector<std::string>& old_homes, std::string_view done_text) {
    std::vector<std::string> done;
    std::size_t at = 0;
    while (at <= done_text.size()) {
        std::size_t end = done_text.find('\n', at);
        if (end == std::string_view::npos) end = done_text.size();
        std::string_view line = trim_space(done_text.substr(at, end - at));
        while (line.size() > 1 && line.back() == '/') line.remove_suffix(1);
        if (!line.empty()) done.emplace_back(line);
        at = end + 1;
    }
    std::vector<std::string> out;
    for (const std::string& d : old_homes) {
        std::string_view k = d;
        while (k.size() > 1 && k.back() == '/') k.remove_suffix(1);
        if (std::find(done.begin(), done.end(), k) == done.end()) out.push_back(d);
    }
    return out;
}

std::string roster_home(const RosterAiSettings& s, const RosterContext& ctx) {
    if (s.instances.empty()) return {};
    const migration::V1Instance& in = s.instances.front();
    if (!same_machine(in.machine, ctx.machine, ctx.host_name) || in.dir.empty() || in.dir.front() != '/') return {};
    return in.dir;
}

std::string roster_memory_dir(const RosterAiSettings& s, std::string_view ai_name, std::string_view login_home) {
    if (!s.memory_on) return {};
    return s.memory_dir.empty() ? default_memory_dir(login_home, ai_name) : s.memory_dir;
}

std::string imported_memory_dir(const std::string& state_dir, const std::string& ai_name, const std::string& home,
                                bool may_move, std::vector<std::string>* notes) {
    std::error_code ec;
    const fs::path ours = fs::path(state_dir) / "ais" / ai_name;
    if (!fs::is_regular_file(fs::symlink_status(ours / std::string(kImportedMemoryMark), ec))) return {};
    const fs::path brought = ours / "memory";
    const bool still_here = fs::exists(fs::symlink_status(brought, ec));
    std::string why;
    if (home.empty()) {
        why = "it has no home of its own";
    } else {
        const fs::path place = fs::path(trim_slashes(home)) / "working-memory";
        if (!still_here) return place.string();
        if (!may_move) return brought.string();
        const fs::file_status at = fs::symlink_status(place, ec);
        if (fs::exists(at) && !(fs::is_directory(at) && fs::is_empty(place, ec) && !ec)) {
            why = place.string() + " is there already";
        } else {
            fs::rename(brought, place, ec);  // over an empty directory too, or nothing is changed
            if (!ec) return place.string();
            why = "it cannot be moved to " + place.string() + " (" + ec.message() + ")";
        }
    }
    if (notes != nullptr) {
        notes->push_back("nexus-server: " + ai_name + "'s memory from v1 is used in " + brought.string() + ": " + why);
    }
    return brought.string();
}

std::vector<std::string> login_temp_dirs(const char* tmpdir) {
    std::vector<std::string> out;
    auto add = [&](std::string p) {
        p = trim_slashes(std::move(p));
        if (!p.empty() && std::find(out.begin(), out.end(), p) == out.end()) out.push_back(std::move(p));
    };
    if (tmpdir != nullptr && tmpdir[0] == '/') {
        const std::string given(tmpdir);
        add(given);
        std::error_code ec;
        const fs::path real = fs::canonical(given, ec);
        if (!ec) {
            add(real.string());
            const std::string parent = real.parent_path().string();
            if (parent.rfind("/private/var/folders/", 0) == 0 && real.filename() == "T") add(parent);
        }
    }
    add("/tmp");
    add("/private/tmp");
    return out;
}

std::string old_home_place_refusal(const std::string& path, std::string_view login_home,
                                   const std::vector<std::string>& writers) {
    const std::string p = fold_firmlink(path);
    const std::string home = fold_firmlink(trim_slashes(std::string(login_home)));
    if (!plain(home)) return "has no home directory to be checked against";
    for (const std::string& h : {home, fold_firmlink(canonical_or_plain(home))}) {
        if (under(h, p)) return "is the home directory or holds it";
        for (const std::string_view store : kOldHomeFloorStores) {
            const std::string place = h + "/" + std::string(store);
            if (under(p, place) || under(place, p)) {
                return "is, holds or is inside ~/" + std::string(store) + ", which no AI's wall reaches";
            }
        }
    }
    for (const std::string& w : writers) {
        if (!plain(w)) continue;
        for (const std::string& form : {fold_firmlink(w), fold_firmlink(canonical_or_plain(w))}) {
            if (fold_case(form) != fold_case(p) && under(p, form)) {
                return "is inside " + form + ", a directory an AI writes, which could rename it and put a link in "
                       "its place; give a directory no AI writes the parent of";
            }
        }
    }
    return {};
}

std::string old_home_refusal(const std::string& path, std::string_view login_home,
                             const std::vector<std::string>& writers) {
    if (!plain(path) || path.find(':') != std::string::npos) return "is not a plain absolute path";
#if defined(_WIN32)
    (void)login_home;
    (void)writers;
    return "is not granted: the walls are POSIX ones";
#else
    std::error_code ec;
    const fs::path real = fs::canonical(path, ec);
    if (ec || !fs::is_directory(real, ec) || ec) return "is not an existing directory";
    if (real.string() != path) {
        return "is not its own real path (it resolves to " + real.string() +
               "): a link in it would grant whatever it names; name the directory itself, by its real path";
    }
    return old_home_place_refusal(path, login_home, writers);
#endif
}

void apply_roster_settings(const RosterAiSettings& s, std::string_view ai_name, const RosterContext& ctx,
                           drivers::SessionConfig& cfg, std::vector<std::string>* notes) {
    auto note = [&](std::string line) {
        if (notes != nullptr) notes->push_back(std::move(line));
    };
    const std::string ai(ai_name);
    const std::string home = trim_slashes(ctx.login_home);

    // The AI's home: its default instance's directory, when that instance is on this machine.
    if (!s.instances.empty()) {
        const std::string dir = roster_home(s, ctx);
        if (!dir.empty()) {
            cfg.project_dir = dir;
            const bool default_home = plain(home) && trim_slashes(dir) == home + "/" +
                                                                          std::string(kDefaultHomeUnderHome) + "/" + ai;
            std::error_code ec;
            if (default_home && !fs::exists(dir, ec) && !ec) {
                std::string why;
                if (!make_private_dirs(trim_slashes(dir), why)) {
                    note("nexus-server: cannot make " + ai + "'s home " + dir + " (" + why + ")");
                }
            }
            // A home that is a link is the directory it names, as v1's opening says it (docs/one-home.md): the wall
            // grants real directories only, and a harness files its conversations by the real path.
            if (fs::is_symlink(fs::symlink_status(trim_slashes(dir), ec))) {
                const fs::path real = fs::canonical(dir, ec);
                if (!ec) cfg.project_dir = real.string();
            }
        } else {
            const migration::V1Instance& in = s.instances.front();
            note("nexus-server: " + ai + "'s instance " + in.name + " is on the machine " + in.machine +
                 ", not this one (" + (ctx.machine.empty() ? std::string("which has no name") : ctx.machine) +
                 "); it works in " + cfg.project_dir + " here");
        }
    }

    cfg.limited = s.limited;
    cfg.max_subagents = drivers::clamp_max_subagents(s.max_subagents);
    cfg.keep_out = s.keeps_out;

    // Memory: the directory named, else nexus's own place, made (every level owner only) when missing.
    cfg.memory_off = !s.memory_on;
    cfg.memory_dir.clear();
    if (s.memory_on) {
        cfg.memory_dir = roster_memory_dir(s, ai, ctx.login_home);
        if (s.memory_dir.empty()) {
            std::error_code ec;
            if (!cfg.memory_dir.empty() && !fs::is_directory(cfg.memory_dir, ec)) {
                std::string why;
                if (!make_private_dirs(cfg.memory_dir, why)) {
                    note("nexus-server: cannot make " + ai + "'s memory directory " + cfg.memory_dir + " (" + why + ")");
                }
            }
        }
    }

    // Old homes, read only: those not marked done, and not refused as v1's wall refuses a configured directory.
    cfg.read_dirs.clear();
    if (!s.old_homes.empty()) {
        const std::string root = ai_home_root(s, ctx.login_home);
        std::string done;
        if (!root.empty()) {
            done = read_small_file(trim_slashes(root) + "/" + ai + "/" + std::string(kOldHomesDone),
                                   kOldHomesDoneMaxBytes);
        }
        for (const std::string& d : old_homes_granted(s.old_homes, done)) {
            const std::string why = old_home_refusal(d, ctx.login_home, ctx.writers);
            if (why.empty()) {
                cfg.read_dirs.push_back(d);
            } else {
                note("nexus-server: " + ai + "'s old home " + d + " " + why + "; its driver starts without it");
            }
        }
    }
}

} // namespace nexus::app::engine
