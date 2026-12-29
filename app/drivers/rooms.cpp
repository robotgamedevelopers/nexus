#include "rooms.h"

#include <algorithm>

#include "wall_spec.h"

#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <string>
#include <utility>

#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <fstream>
#endif

namespace nexus::app::drivers {

namespace {

// v1 antigravity_account._MAX_CONFIG: the largest config.json read back.
constexpr std::size_t kMaxUserConfigBytes = 65536;

bool is_effort_word(std::string_view e) {
    if (e.empty() || e.size() > 16) return false;
    for (const char c : e) {
        if (c < 'a' || c > 'z') return false;
    }
    return true;
}

// v1 worker_types._TYPE_NAME: [a-z][a-z0-9-]{0,127}.
bool is_type_name(std::string_view n) {
    if (n.empty() || n.size() > 128 || n.front() < 'a' || n.front() > 'z') return false;
    for (const char c : n) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    return true;
}

#if !defined(_WIN32)

std::string errno_text(int err) { return "errno " + std::to_string(err); }

class Fd {
public:
    Fd() = default;
    explicit Fd(int fd) : fd_(fd) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& o) noexcept : fd_(std::exchange(o.fd_, -1)) {}
    Fd& operator=(Fd&& o) noexcept {
        if (this != &o) {
            reset();
            fd_ = std::exchange(o.fd_, -1);
        }
        return *this;
    }
    ~Fd() { reset(); }
    int get() const { return fd_; }
    bool ok() const { return fd_ >= 0; }
    void reset() {
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }

private:
    int fd_ = -1;
};

constexpr int kDirFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;

// The account home, made (0700, with any missing directory above it, as write_muse_room does) when it is not there
// yet. The home itself must not be a link.
Status open_home(std::string_view account_home, Fd& out) {
    const std::string home(account_home);
    if (home.empty() || home.front() != '/') return Status::refused("account home must be an absolute path: " + home);
    out = Fd(::open(home.c_str(), kDirFlags));
    if (!out.ok() && errno == ENOENT) {
        for (std::size_t pos = home.find('/', 1);; pos = home.find('/', pos + 1)) {
            const std::string part = pos == std::string::npos ? home : home.substr(0, pos);
            if (::mkdir(part.c_str(), 0700) != 0 && errno != EEXIST) {
                return Status::failed("cannot make the account home " + home + ": " + errno_text(errno));
            }
            if (pos == std::string::npos) break;
        }
        out = Fd(::open(home.c_str(), kDirFlags));
    }
    if (!out.ok()) {
        return Status::refused("cannot open the account home " + home + " (a link, or not a directory): " +
                               errno_text(errno));
    }
    struct stat st{};
    if (::fstat(out.get(), &st) != 0 || st.st_uid != ::getuid()) {
        return Status::refused("the account home " + home + " does not belong to this user");
    }
    return Status::ok();
}

// `name` under `parent`, made 0700 when missing, never through a link; it must belong to this user and have no group
// or world write bit (v1 antigravity_account._directory).
Status open_subdir(int parent, const std::string& name, Fd& out, bool tighten = false) {
    if (::mkdirat(parent, name.c_str(), 0700) != 0 && errno != EEXIST) {
        return Status::failed("cannot make " + name + ": " + errno_text(errno));
    }
    out = Fd(::openat(parent, name.c_str(), kDirFlags));
    if (!out.ok()) return Status::refused("cannot open " + name + " (a link, or not a directory): " + errno_text(errno));
    struct stat st{};
    if (::fstat(out.get(), &st) != 0 || st.st_uid != ::getuid()) {
        return Status::refused("directory " + name + " does not belong to this user");
    }
    if (tighten && (st.st_mode & 0077u) != 0) {
        // v1 _open_config_dir: a directory the harness made 0755 is made 0700 again.
        if (::fchmod(out.get(), 0700) != 0) return Status::failed("cannot tighten " + name + ": " + errno_text(errno));
    } else if ((st.st_mode & 0022u) != 0) {
        return Status::refused("directory " + name + " is writable by group or others");
    }
    return Status::ok();
}

Status open_chain(int root, const std::vector<std::string>& parts, Fd& out) {
    Fd cur;
    int at = root;
    for (const auto& part : parts) {
        Fd next;
        Status s = open_subdir(at, part, next);
        if (!s.is_ok()) return s;
        cur = std::move(next);
        at = cur.get();
    }
    out = std::move(cur);
    return Status::ok();
}

// `name` in `dir` replaced whole with `content`, mode 0600: written to a fresh name beside it, then renamed over it
// (a rename never follows a link). A target there now as anything but a plain file is refused and left alone.
Status write_file_at(int dir, const std::string& name, std::string_view content) {
    struct stat st{};
    if (::fstatat(dir, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISREG(st.st_mode)) return Status::refused(name + " is there and is not a plain file (a link?)");
    } else if (errno != ENOENT) {
        return Status::failed("cannot inspect " + name + ": " + errno_text(errno));
    }
    const std::string stage = ".nexus-room-" + name;
    (void)::unlinkat(dir, stage.c_str(), 0);
    Fd fd(::openat(dir, stage.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (!fd.ok()) return Status::failed("cannot stage " + name + ": " + errno_text(errno));
    std::size_t off = 0;
    while (off < content.size()) {
        const ssize_t n = ::write(fd.get(), content.data() + off, content.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            const int err = errno;
            fd.reset();
            (void)::unlinkat(dir, stage.c_str(), 0);
            return Status::failed("cannot write " + name + ": " + errno_text(err));
        }
        off += static_cast<std::size_t>(n);
    }
    if (::fchmod(fd.get(), 0600) != 0 || ::fsync(fd.get()) != 0) {
        const int err = errno;
        fd.reset();
        (void)::unlinkat(dir, stage.c_str(), 0);
        return Status::failed("cannot finish " + name + ": " + errno_text(err));
    }
    fd.reset();
    if (::renameat(dir, stage.c_str(), dir, name.c_str()) != 0) {
        const int err = errno;
        (void)::unlinkat(dir, stage.c_str(), 0);
        return Status::failed("cannot place " + name + ": " + errno_text(err));
    }
    return Status::ok();
}

Status write_in(int root, const std::vector<std::string>& dirs, const std::string& name, std::string_view content) {
    Fd dir;
    Status s = open_chain(root, dirs, dir);
    if (!s.is_ok()) return s;
    return write_file_at(dir.get(), name, content);
}

// config.json as it is: nullopt when there is none; refused when it is a link, not a plain file of this user with one
// link, or larger than v1 reads (antigravity_account._read_json_dict_at).
Status read_user_config(int dir, std::optional<std::string>& out) {
    out.reset();
    Fd fd(::openat(dir, "config.json", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!fd.ok()) {
        if (errno == ENOENT) return Status::ok();
        return Status::refused("cannot open .gemini/config/config.json (a link?): " + errno_text(errno));
    }
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::getuid() || st.st_nlink != 1) {
        return Status::refused(".gemini/config/config.json has unsafe ownership or type");
    }
    if (static_cast<std::uint64_t>(st.st_size) > kMaxUserConfigBytes) {
        return Status::refused(".gemini/config/config.json exceeds its largest size");
    }
    std::string raw;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd.get(), buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            return Status::failed("cannot read .gemini/config/config.json: " + errno_text(errno));
        }
        if (n == 0) break;
        raw.append(buf, static_cast<std::size_t>(n));
        if (raw.size() > kMaxUserConfigBytes) return Status::refused(".gemini/config/config.json exceeds its largest size");
    }
    out = std::move(raw);
    return Status::ok();
}

// v1 grok_account._prepare's removal of typed workers no longer offered: each nexus-worker-<effort>.md in `dir` whose
// type is not in `keep`.
Status remove_gone_workers(int dir, const std::map<std::string, std::string>& keep) {
    const int dup = ::dup(dir);
    if (dup < 0) return Status::failed("cannot list .grok/agents: " + errno_text(errno));
    DIR* d = ::fdopendir(dup);
    if (d == nullptr) {
        const int err = errno;
        ::close(dup);
        return Status::failed("cannot list .grok/agents: " + errno_text(err));
    }
    std::vector<std::string> gone;
    while (const dirent* e = ::readdir(d)) {
        const std::string entry = e->d_name;
        if (entry.size() <= 3 || entry.compare(entry.size() - 3, 3, ".md") != 0) continue;
        const std::string type = entry.substr(0, entry.size() - 3);
        if (type.rfind(std::string(kGrokWorker) + "-", 0) == 0 && grok_worker_effort(type) && keep.count(type) == 0) {
            gone.push_back(entry);
        }
    }
    ::closedir(d);
    for (const auto& entry : gone) {
        if (::unlinkat(dir, entry.c_str(), 0) != 0 && errno != ENOENT) {
            return Status::failed("cannot remove " + entry + ": " + errno_text(errno));
        }
    }
    return Status::ok();
}

#else  // _WIN32: no harness of these runs walled here; the files are written the same way, links refused.

namespace fs = std::filesystem;

Status win_write(const fs::path& dir, const std::string& name, std::string_view content) {
    std::error_code ec;
    for (fs::path p = dir; !p.empty() && p != p.root_path(); p = p.parent_path()) {
        if (fs::is_symlink(p, ec)) return Status::refused("directory is a link: " + p.string());
    }
    fs::create_directories(dir, ec);
    if (ec) return Status::failed("cannot make " + dir.string() + ": " + ec.message());
    const fs::path target = dir / name;
    const auto status = fs::symlink_status(target, ec);
    if (!ec && fs::exists(status) && !fs::is_regular_file(status)) {
        return Status::refused(name + " is there and is not a plain file (a link?)");
    }
    const fs::path stage = dir / (".nexus-room-" + name);
    fs::remove(stage, ec);
    {
        std::ofstream out(stage, std::ios::binary | std::ios::trunc);
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!out) return Status::failed("cannot write " + target.string());
    }
    fs::rename(stage, target, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(stage, ignored);
        return Status::failed("cannot place " + target.string() + ": " + ec.message());
    }
    return Status::ok();
}

#endif

// v1 antigravity_account.write_project_agents: the room's agents for `room`, the instructions as AntigravityRoomConfig
// carries them to the renderers.
AntigravityRoomConfig agents_config(const AntigravityStartRoom& room) {
    AntigravityRoomConfig cfg;
    cfg.home_dir = room.account_home;
    cfg.project_dir = room.project_dir;
    cfg.instructions = room.standing_instructions;
    cfg.include_project_tools = room.project_tools;
    return cfg;
}

} // namespace

std::optional<std::string> grok_worker_effort(std::string_view type_name) {
    if (type_name == kGrokWorker) return std::string(kDefaultChildEffort);
    const std::string prefix = std::string(kGrokWorker) + "-";
    if (type_name.size() <= prefix.size() || type_name.substr(0, prefix.size()) != prefix) return std::nullopt;
    const std::string_view effort = type_name.substr(prefix.size());
    if (!is_effort_word(effort)) return std::nullopt;
    return std::string(effort);
}

std::map<std::string, std::string> grok_worker_types(const std::vector<std::string>& efforts) {
    std::vector<std::string> levels;
    for (const auto& e : efforts) {
        if (!is_effort_word(e)) continue;
        bool seen = false;
        for (const auto& l : levels) seen = seen || l == e;
        if (!seen) levels.push_back(e);
    }
    bool has_default = false;
    for (const auto& l : levels) has_default = has_default || l == kDefaultChildEffort;
    std::map<std::string, std::string> types;
    types[std::string(kGrokWorker)] =
        has_default || levels.empty() ? std::string(kDefaultChildEffort) : levels.front();
    for (const auto& l : levels) types[std::string(kGrokWorker) + "-" + l] = l;
    for (auto it = types.begin(); it != types.end();) {
        it = is_type_name(it->first) ? std::next(it) : types.erase(it);
    }
    return types;
}

std::string merge_antigravity_user_config(const std::optional<std::string>& existing) {
    JsonValue::Object config;
    if (existing.has_value()) {
        JsonValue parsed;
        if (parse_json(*existing, parsed).is_ok() && parsed.as_object() != nullptr) config = *parsed.as_object();
    }
    JsonValue::Object merged;
    if (auto legacy = config.find("user_settings"); legacy != config.end()) {
        if (const auto* o = legacy->second.as_object()) merged = *o;
        config.erase(legacy);
    }
    if (auto current = config.find("userSettings"); current != config.end()) {
        if (const auto* o = current->second.as_object()) {
            for (const auto& [k, v] : *o) merged[k] = v;
        }
    }
    merged.erase("use_ai_credits");
    merged["useAiCredits"] = true;
    config["userSettings"] = JsonValue(std::move(merged));
    return JsonValue(std::move(config)).dump() + "\n";
}

Status write_grok_profiles(std::string_view account_home, bool project_tools,
                           const std::optional<std::map<std::string, std::string>>& workers) {
    if (account_home.empty()) return Status::refused("Grok requires an account home");
    const std::string profile = project_tools ? "nexus-bus-agent.md" : "nexus-agent.md";
    const std::string worker_file = std::string(kGrokWorker) + ".md";
#if !defined(_WIN32)
    Fd home;
    Status s = open_home(account_home, home);
    if (!s.is_ok()) return s;
    for (const std::vector<std::string>& dirs :
         {std::vector<std::string>{".grok"}, std::vector<std::string>{".grok", "tmp"},
          std::vector<std::string>{".grok", "agents"}, std::vector<std::string>{"room"}}) {
        Fd dir;
        s = open_chain(home.get(), dirs, dir);
        if (!s.is_ok()) return s;
    }
    Fd room;
    s = open_chain(home.get(), {"room"}, room);
    if (!s.is_ok()) return s;
    s = write_file_at(room.get(), profile, render_grok_agent_md(project_tools));
    if (!s.is_ok()) return s;
    Fd agents;
    s = open_chain(home.get(), {".grok", "agents"}, agents);
    if (!s.is_ok()) return s;
    s = write_file_at(agents.get(), worker_file, render_grok_worker_md());
    if (!s.is_ok()) return s;
    if (workers.has_value()) {
        for (const auto& [name, effort] : *workers) {
            if (name == kGrokWorker || grok_worker_effort(name) != effort) continue;
            s = write_file_at(agents.get(), name + ".md", render_grok_worker_md(name, effort));
            if (!s.is_ok()) return s;
        }
        s = remove_gone_workers(agents.get(), *workers);
        if (!s.is_ok()) return s;
    }
    return Status::ok();
#else
    const fs::path home{std::string(account_home)};
    std::error_code ec;
    for (const char* d : {".grok/tmp", ".grok/agents", "room"}) {
        fs::create_directories(home / d, ec);
        if (ec) return Status::failed("cannot make " + std::string(d) + ": " + ec.message());
    }
    Status s = win_write(home / "room", profile, render_grok_agent_md(project_tools));
    if (!s.is_ok()) return s;
    s = win_write(home / ".grok" / "agents", worker_file, render_grok_worker_md());
    if (!s.is_ok()) return s;
    if (workers.has_value()) {
        for (const auto& [name, effort] : *workers) {
            if (name == kGrokWorker || grok_worker_effort(name) != effort) continue;
            s = win_write(home / ".grok" / "agents", name + ".md", render_grok_worker_md(name, effort));
            if (!s.is_ok()) return s;
        }
        for (const auto& e : fs::directory_iterator(home / ".grok" / "agents", ec)) {
            const std::string entry = e.path().filename().string();
            if (entry.size() <= 3 || entry.compare(entry.size() - 3, 3, ".md") != 0) continue;
            const std::string type = entry.substr(0, entry.size() - 3);
            if (type.rfind(std::string(kGrokWorker) + "-", 0) == 0 && grok_worker_effort(type) &&
                workers->count(type) == 0) {
                std::error_code ignored;
                fs::remove(e.path(), ignored);
            }
        }
    }
    return Status::ok();
#endif
}

Status write_antigravity_start_room(const AntigravityStartRoom& room) {
    if (room.account_home.empty()) return Status::refused("Antigravity requires an account home");
    const AntigravityRoomConfig agents = agents_config(room);
#if !defined(_WIN32)
    Fd home;
    Status s = open_home(room.account_home, home);
    if (!s.is_ok()) return s;
    {
        Fd tmp;
        s = open_chain(home.get(), {"tmp"}, tmp);
        if (!s.is_ok()) return s;
    }
    Fd chat_room;
    std::vector<std::string> room_parts{"room"};
    if (!room.tab_room.empty()) room_parts.push_back(room.tab_room);
    s = open_chain(home.get(), room_parts, chat_room);
    if (!s.is_ok()) return s;
    s = write_in(chat_room.get(), {".agents", "agents", "nexus-dialogue"}, "agent.md",
                 render_antigravity_dialogue_agent_md());
    if (!s.is_ok()) return s;
    s = write_in(home.get(), {".gemini", "antigravity-cli"}, "settings.json", render_antigravity_settings_json());
    if (!s.is_ok()) return s;
    {
        Fd gemini;
        s = open_chain(home.get(), {".gemini"}, gemini);
        if (!s.is_ok()) return s;
        Fd config;
        s = open_subdir(gemini.get(), "config", config, /*tighten=*/true);
        if (!s.is_ok()) return s;
        std::optional<std::string> existing;
        s = read_user_config(config.get(), existing);
        if (!s.is_ok()) return s;
        s = write_file_at(config.get(), "config.json", merge_antigravity_user_config(existing));
        if (!s.is_ok()) return s;
    }
    if (room.project_tools) {
        s = write_in(chat_room.get(), {".agents", "agents", "nexus-project"}, "agent.md",
                     render_antigravity_project_agent_md(agents));
        if (!s.is_ok()) return s;
        s = write_in(chat_room.get(), {".agents", "agents", std::string(kGrokWorker)}, "agent.md",
                     render_antigravity_worker_agent_md(agents));
        if (!s.is_ok()) return s;
    }
    return Status::ok();
#else
    const fs::path home{room.account_home};
    std::error_code ec;
    fs::create_directories(home / "tmp", ec);
    if (ec) return Status::failed("cannot make tmp: " + ec.message());
    fs::path chat_room = home / "room";
    if (!room.tab_room.empty()) chat_room /= room.tab_room;
    const fs::path agents_dir = chat_room / ".agents" / "agents";
    Status s = win_write(agents_dir / "nexus-dialogue", "agent.md", render_antigravity_dialogue_agent_md());
    if (!s.is_ok()) return s;
    s = win_write(home / ".gemini" / "antigravity-cli", "settings.json", render_antigravity_settings_json());
    if (!s.is_ok()) return s;
    std::optional<std::string> existing;
    {
        const fs::path cfg = home / ".gemini" / "config" / "config.json";
        if (fs::is_symlink(cfg, ec)) return Status::refused(".gemini/config/config.json is a link");
        std::ifstream in(cfg, std::ios::binary);
        if (in) {
            std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (raw.size() > kMaxUserConfigBytes) return Status::refused(".gemini/config/config.json exceeds its largest size");
            existing = std::move(raw);
        }
    }
    s = win_write(home / ".gemini" / "config", "config.json", merge_antigravity_user_config(existing));
    if (!s.is_ok()) return s;
    if (room.project_tools) {
        s = win_write(agents_dir / "nexus-project", "agent.md", render_antigravity_project_agent_md(agents));
        if (!s.is_ok()) return s;
        s = win_write(agents_dir / std::string(kGrokWorker), "agent.md", render_antigravity_worker_agent_md(agents));
        if (!s.is_ok()) return s;
    }
    return Status::ok();
#endif
}

Status write_start_room(Harness harness, std::string_view account_home, std::string_view project_dir,
                        bool project_tools, std::string_view standing_instructions, std::string_view tab_room) {
    if (account_home.empty()) return Status::ok();
    switch (harness) {
        case Harness::Grok:
            // No account catalog reaches a start yet (ModelCatalogStore keeps none per account for Grok): the typed
            // workers already written stay, as v1 keeps them when it has no catalog.
            return write_grok_profiles(account_home, project_tools, std::nullopt);
        case Harness::Antigravity: {
            AntigravityStartRoom room;
            room.account_home = std::string(account_home);
            room.project_dir = std::string(project_dir);
            room.project_tools = project_tools;
            room.standing_instructions = std::string(standing_instructions);
            room.tab_room = std::string(tab_room);
            return write_antigravity_start_room(room);
        }
        case Harness::Claude:
        case Harness::Codex:
        case Harness::Muse:
        case Harness::Mock:
            return Status::ok();
    }
    return Status::ok();
}

std::string harness_home(const std::string& state_dir, Harness harness, const std::string& ai, const std::string& account) {
    const auto plain = [](const std::string& s) {
        return !s.empty() && s != "." && s != ".." &&
               std::none_of(s.begin(), s.end(), [](unsigned char c) { return c == '/' || c == '\\' || c < 0x20u || c == 0x7Fu; });
    };
    if (state_dir.empty() || !plain(ai) || (!account.empty() && !plain(account))) return {};
    const std::filesystem::path root = std::filesystem::path(state_dir);
    const std::string name(harness_name(harness));
    if (account.empty()) return (root / "harness" / name / ai).string();
    return (root / "harness-accounts" / name / ai / account).string();
}

std::string driver_tab_room(Harness harness, std::string_view session_id, bool project_tools) {
    if (harness != Harness::Antigravity || !project_tools) return {};
    constexpr std::string_view allowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_";
    if (session_id.empty() || session_id.size() > 236 || session_id.find_first_not_of(allowed) != std::string_view::npos) {
        return {};
    }
    return "tab-" + std::string(session_id);
}

std::string driver_working_dir(Harness harness, std::string_view account_home, std::string_view project_dir,
                               std::string_view session_id, bool project_tools) {
    if (account_home.empty() ||
        (harness != Harness::Antigravity && harness != Harness::Grok && harness != Harness::Muse)) {
        return std::string(project_dir);
    }
    std::filesystem::path room = std::filesystem::path(account_home) / "room";
    if (harness == Harness::Antigravity && project_tools) {
        const auto tab = driver_tab_room(harness, session_id, project_tools);
        if (tab.empty()) return {};
        room /= tab;
    }
    return room.string();
}

} // namespace nexus::app::drivers
