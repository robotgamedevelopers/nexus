// nexus_reserve over the A6 ReservePool and JobManager: a port of v1's tools/reserve (main.go call/operate, run.go
// runProject) into the engine. See reserve_tool.h.
#include "jobs/reserve_tool.h"

#include "starlark/json_lite.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <optional>
#include <system_error>
#include <thread>

#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::jobs {

const char* const kReserveToolDescription =
    "Coordinate cooperating builds and profiling on this nexus host, in the nexus server's own pool (nova-reserve in "
    "a shell keeps a separate one; they do not exclude each other). Acquire before starting work; status answers "
    "capacity and available, the slots free now. If busy, wait and try again. Renew before expiry or release, with "
    "lease set to your_lease.lease. Run an argv in the bound project with run (reserved) or sandbox (unreserved), "
    "without network. Every AI may run; the packaged wall is the gate. A run's result is the command's own exit; no "
    "slot within waitSeconds is a distinct error (helper exit 75, a no-slot line).";

const char* const kReserveToolInputSchema =
    R"j({"type":"object","required":["action"],"additionalProperties":false,"properties":{)j"
    R"j("action":{"type":"string","enum":["status","acquire","renew","release","set","run","sandbox"]},)j"
    R"j("argv":{"type":"array","minItems":1,"items":{"type":"string"}},)j"
    R"j("seconds":{"type":"integer","minimum":1,"maximum":7200},)j"
    R"j("waitSeconds":{"type":"integer","minimum":0,"maximum":3600},)j"
    R"j("slots":{"type":"integer","minimum":1,"maximum":1024,"description":"Slots to take on acquire or run (default 1, up to the host capacity); the host capacity itself for set (requires reserve.set grant)"},)j"
    R"j("minutes":{"type":"integer","minimum":1,"maximum":120,"description":"Lease duration on acquire or renew (default 15 minutes)"},)j"
    R"j("exclusive":{"type":"boolean","description":"Acquire the whole host pool for a profiling run"},)j"
    R"j("lease":{"type":"string","description":"your_lease.lease from acquire, for renew or release"}}})j";

namespace {

namespace jl = nexus::starlark::detail;

// v1's poll intervals (run.go): a slot is asked for every 100 ms, the command watched every 250 ms, its one-minute
// job lease renewed every 15 s.
constexpr int kSlotPollMs = 100;
constexpr int kWatchPollMs = 250;
constexpr std::int64_t kRenewEveryMs = 15000;
constexpr int kJobLeaseMinutes = 1;

// The project paths a command may not change (v1 run.go protectedProjectPaths): a hook or config written there
// would run later as the AI, outside any wall.
const char* const kProtectedPaths[] = {".git/hooks", ".git/config", ".git/commondir", ".mcp.json", ".claude"};
const char* const kProtectedLinkPaths[] = {".git", ".git/hooks", ".git/config", ".git/commondir", ".mcp.json",
                                           ".claude"};

struct Args {
    std::string action;
    std::optional<std::vector<std::string>> argv;
    std::optional<int> seconds;
    std::optional<int> wait_seconds;
    std::optional<int> slots;
    std::optional<int> minutes;
    std::optional<bool> exclusive;
    std::string lease;
    bool has_lease = false;
};

ReserveToolAnswer fail(std::string text) {
    // The pool's errors carry the layer's prefix; the AI reads v1's words.
    for (const char* prefix : {"reserve: ", "reserve set: "}) {
        const std::size_t n = std::strlen(prefix);
        if (text.compare(0, n, prefix) == 0) {
            text.erase(0, n);
            break;
        }
    }
    return ReserveToolAnswer{1, true, std::move(text)};
}

ReserveToolAnswer ok_json(std::string json) { return ReserveToolAnswer{0, false, std::move(json) + "\n"}; }

bool int_field(const jl::JsonValue& v, std::optional<int>& out) {
    const auto* i = std::get_if<std::int64_t>(&v.data);
    if (i == nullptr || *i < INT_MIN || *i > INT_MAX) return false;
    out = static_cast<int>(*i);
    return true;
}

// Strict, as v1's decoder (DisallowUnknownFields): a field it does not know, or of the wrong type, refuses the call.
bool parse_args(std::string_view raw, Args& out, std::string& err) {
    if (raw.size() > kReserveRequestMaxBytes) {
        err = "invalid reservation request";
        return false;
    }
    jl::JsonValue root;
    std::string perr;
    if (!jl::parse_json(raw, root, perr)) {
        err = "invalid reservation request";
        return false;
    }
    const jl::JsonObject* obj = root.as_object();
    if (obj == nullptr) {
        err = "invalid reservation arguments";
        return false;
    }
    for (const auto& kv : *obj) {
        const std::string& k = kv.first;
        const jl::JsonValue& v = kv.second;
        bool good = true;
        if (v.is_null()) continue;  // Go leaves a field absent on null
        if (k == "action") {
            good = v.as_string() != nullptr;
            if (good) out.action = *v.as_string();
        } else if (k == "lease") {
            good = v.as_string() != nullptr;
            if (good) out.lease = *v.as_string();
        } else if (k == "argv") {
            const jl::JsonArray* a = v.as_array();
            good = a != nullptr;
            if (good) {
                std::vector<std::string> argv;
                for (const jl::JsonValue& e : *a) {
                    if (e.as_string() == nullptr) { good = false; break; }
                    argv.push_back(*e.as_string());
                }
                out.argv = std::move(argv);
            }
        } else if (k == "seconds") {
            good = int_field(v, out.seconds);
        } else if (k == "waitSeconds") {
            good = int_field(v, out.wait_seconds);
        } else if (k == "slots") {
            good = int_field(v, out.slots);
        } else if (k == "minutes") {
            good = int_field(v, out.minutes);
        } else if (k == "exclusive") {
            const bool* b = std::get_if<bool>(&v.data);
            good = b != nullptr;
            if (good) out.exclusive = *b;
        } else {
            good = false;
        }
        if (!good) {
            err = "invalid reservation arguments";
            return false;
        }
    }
    return true;
}

ReserveRequest to_request(const Args& a, const ReserveCaller& caller, const std::string& action, bool job) {
    ReserveRequest r;
    r.action = action;
    r.owner = caller.owner;
    r.principal = caller.principal;
    r.job = job;
    if (a.slots) { r.has_slots = true; r.slots = *a.slots; }
    if (a.exclusive) { r.has_exclusive = true; r.exclusive = *a.exclusive; }
    if (a.minutes) { r.has_minutes = true; r.minutes = *a.minutes; }
    r.lease = a.lease;
    return r;
}

std::int64_t default_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// A string as Go's encoding/json writes it: \n, \r, \t and the quote and backslash escaped short; other control
// bytes, <, >, &, U+2028 and U+2029 as \u escapes; each byte of invalid UTF-8 as U+FFFD.
std::string go_json_string(std::string_view in) {
    std::string valid;
    valid.reserve(in.size());
    for (std::size_t i = 0; i < in.size();) {
        const auto c = static_cast<unsigned char>(in[i]);
        std::size_t n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xe ? 3 : (c >> 3) == 0x1e ? 4 : 0;
        bool good = n != 0 && i + n <= in.size();
        for (std::size_t k = 1; good && k < n; ++k) good = (static_cast<unsigned char>(in[i + k]) & 0xc0) == 0x80;
        if (good && n == 2) good = c >= 0xc2;
        if (good && n == 3) {
            const auto c1 = static_cast<unsigned char>(in[i + 1]);
            good = !(c == 0xe0 && c1 < 0xa0) && !(c == 0xed && c1 >= 0xa0);
        }
        if (good && n == 4) {
            const auto c1 = static_cast<unsigned char>(in[i + 1]);
            good = c <= 0xf4 && !(c == 0xf0 && c1 < 0x90) && !(c == 0xf4 && c1 >= 0x90);
        }
        if (!good) {
            valid += "\xef\xbf\xbd";
            ++i;
            continue;
        }
        valid.append(in.substr(i, n));
        i += n;
    }
    std::string out = "\"";
    out.reserve(valid.size() + 2);
    for (std::size_t i = 0; i < valid.size(); ++i) {
        const auto ch = static_cast<unsigned char>(valid[i]);
        if (ch == '"') out += "\\\"";
        else if (ch == '\\') out += "\\\\";
        else if (ch == '\n') out += "\\n";
        else if (ch == '\r') out += "\\r";
        else if (ch == '\t') out += "\\t";
        else if (ch < 0x20 || ch == '<' || ch == '>' || ch == '&') {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(ch));
            out += buf;
        } else if (valid.compare(i, 3, "\xe2\x80\xa8") == 0) { out += "\\u2028"; i += 2; }
        else if (valid.compare(i, 3, "\xe2\x80\xa9") == 0) { out += "\\u2029"; i += 2; }
        else out += static_cast<char>(ch);
    }
    out += "\"";
    return out;
}

// ---- The project: its binding and its protected paths (v1 run.go) ----

bool under(const std::string& root, const std::string& p) {
    return root == p || (p.size() > root.size() && p.compare(0, root.size(), root) == 0 && p[root.size()] == '/');
}

bool real_path(const std::string& in, std::string& out) {
#if defined(_WIN32)
    (void)in; (void)out;
    return false;
#else
    char* r = ::realpath(in.c_str(), nullptr);
    if (r == nullptr) return false;
    out = r;
    std::free(r);
    return true;
#endif
}

#if !defined(_WIN32)
struct SnapEntry {
    bool is_dir = false;
    bool is_link = false;
    bool is_file = false;
    mode_t mode = 0;
    std::string target;
    std::string data;
    bool operator==(const SnapEntry& o) const {
        return is_dir == o.is_dir && is_link == o.is_link && is_file == o.is_file && mode == o.mode &&
               target == o.target && data == o.data;
    }
};
using SnapTree = std::map<std::string, SnapEntry>;  // path relative to the project -> entry
using Snapshot = std::map<std::string, std::optional<SnapTree>>;  // protected path -> its tree, nullopt when absent

// Reads one protected tree without following a link; false only on an error other than absence.
bool read_tree(const std::string& project, const std::string& rel, SnapTree& out, bool& absent) {
    absent = false;
    struct stat st {};
    const std::string full = project + "/" + rel;
    if (::lstat(full.c_str(), &st) != 0) {
        if (errno == ENOENT || errno == ENOTDIR) {
            absent = true;
            return true;
        }
        return false;
    }
    SnapEntry e;
    e.mode = st.st_mode & 07777;
    if (S_ISLNK(st.st_mode)) {
        e.is_link = true;
        std::string buf(4096, '\0');
        const ssize_t n = ::readlink(full.c_str(), buf.data(), buf.size());
        if (n < 0) return false;
        buf.resize(static_cast<std::size_t>(n));
        e.target = buf;
        out[rel] = e;
        return true;
    }
    if (S_ISDIR(st.st_mode)) {
        e.is_dir = true;
        out[rel] = e;
        DIR* d = ::opendir(full.c_str());
        if (d == nullptr) return false;
        std::vector<std::string> names;
        while (const dirent* de = ::readdir(d)) {
            const std::string n = de->d_name;
            if (n != "." && n != "..") names.push_back(n);
        }
        ::closedir(d);
        for (const std::string& n : names) {
            bool child_absent = false;
            if (!read_tree(project, rel + "/" + n, out, child_absent)) return false;
        }
        return true;
    }
    if (S_ISREG(st.st_mode) && st.st_size <= (4 << 20)) {
        e.is_file = true;
        const int fd = ::open(full.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) return false;
        char buf[65536];
        for (;;) {
            const ssize_t n = ::read(fd, buf, sizeof buf);
            if (n < 0) { ::close(fd); return false; }
            if (n == 0) break;
            e.data.append(buf, static_cast<std::size_t>(n));
        }
        ::close(fd);
    } else {
        e.mode = st.st_mode;  // a large or special file: its type and mode only, as v1
    }
    out[rel] = e;
    return true;
}

Status snapshot_protected(const std::string& project, Snapshot& snap) {
    for (const char* p : kProtectedPaths) {
        SnapTree t;
        bool absent = false;
        if (!read_tree(project, p, t, absent)) return Status{Code::os, errno, "reserve: reading protected path " + std::string(p)};
        if (absent) snap[p] = std::nullopt;
        else snap[p] = std::move(t);
    }
    return Status{};
}

void remove_all_nofollow(const std::string& path) {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);  // removes a link itself, never what it names
}

// Puts one protected tree back as it was. Each parent is made a real directory first, so nothing is written
// through a link the command left behind.
void restore_tree(const std::string& project, const std::string& p, const std::optional<SnapTree>& want) {
    const std::string full = project + "/" + p;
    remove_all_nofollow(full);
    if (!want) return;
    std::string parent_rel;
    for (std::size_t at = p.find('/'); at != std::string::npos; at = p.find('/', at + 1)) {
        parent_rel = p.substr(0, at);
        const std::string parent = project + "/" + parent_rel;
        struct stat st {};
        if (::lstat(parent.c_str(), &st) == 0 && !S_ISDIR(st.st_mode)) remove_all_nofollow(parent);
        (void)::mkdir(parent.c_str(), 0755);
    }
    std::vector<std::string> keys;
    for (const auto& kv : *want) keys.push_back(kv.first);
    std::sort(keys.begin(), keys.end(), [](const std::string& a, const std::string& b) {
        return a.size() != b.size() ? a.size() < b.size() : a < b;
    });
    for (const std::string& k : keys) {
        const SnapEntry& e = want->at(k);
        const std::string path = project + "/" + k;
        if (e.is_dir) {
            (void)::mkdir(path.c_str(), e.mode);
            (void)::chmod(path.c_str(), e.mode);
        } else if (e.is_link) {
            (void)::symlink(e.target.c_str(), path.c_str());
        } else if (e.is_file) {
            const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, e.mode);
            if (fd >= 0) {
                std::size_t off = 0;
                while (off < e.data.size()) {
                    const ssize_t n = ::write(fd, e.data.data() + off, e.data.size() - off);
                    if (n <= 0) break;
                    off += static_cast<std::size_t>(n);
                }
                (void)::fchmod(fd, e.mode);
                ::close(fd);
            }
        }
    }
}

// Every protected path the command changed is put back (v1 stopped at the first); answers the first, empty when
// none changed.
std::string verify_and_restore(const std::string& project, const Snapshot& snap) {
    std::string first;
    for (const char* p : kProtectedPaths) {
        SnapTree cur;
        bool absent = false;
        const bool readable = read_tree(project, p, cur, absent);
        const std::optional<SnapTree>& want = snap.at(p);
        const bool same = readable && (absent ? !want.has_value() : (want.has_value() && *want == cur));
        if (!same) {
            restore_tree(project, p, want);
            if (first.empty()) first = p;
        }
    }
    return first;
}

Status make_scratch(std::string& out) {
    const char* tmp = std::getenv("TMPDIR");
    std::string base = (tmp != nullptr && tmp[0] == '/') ? tmp : "/tmp";
    while (base.size() > 1 && base.back() == '/') base.pop_back();
    std::string templ = base + "/nexus-project-XXXXXX";
    std::vector<char> buf(templ.begin(), templ.end());
    buf.push_back('\0');
    if (::mkdtemp(buf.data()) == nullptr) return Status{Code::os, errno, "reserve: making the scratch directory"};
    out = buf.data();
    return Status{};
}
#endif

}  // namespace

std::string reserve_no_slot_message(int want, int capacity, int free_slots, int waited_seconds) {
    return "no slot: the run asked for " + std::to_string(want) + " of this host's " + std::to_string(capacity) +
           " slots, " + std::to_string(free_slots) + " were free after waiting " + std::to_string(waited_seconds) +
           " s; the command did not run. Try again later, or give waitSeconds to wait longer";
}

std::string reserve_reply_json(const ReserveReply& r) {
    std::string out = "{\"state\":" + jl::json_escape(r.state) + ",\"pool\":" + jl::json_escape(r.pool) +
                      ",\"capacity\":" + std::to_string(r.capacity) + ",\"available\":" + std::to_string(r.available);
    if (r.has_lease) {
        const ReserveLease& l = r.your_lease;
        // v1 held: the token as "lease", slots only when more than one was asked and not exclusive, job only when set.
        out += ",\"your_lease\":{\"lease\":" + jl::json_escape(l.token) +
               ",\"expires_unix\":" + std::to_string(l.expires_unix) +
               ",\"exclusive\":" + (l.exclusive ? "true" : "false");
        if (!l.exclusive && l.slots > 1) out += ",\"slots\":" + std::to_string(l.slots);
        if (l.job) out += ",\"job\":true";
        out += "}";
    }
    out += "}";
    return out;
}

namespace {
bool grant_identifier(const std::string& s) {
    if (s.empty() || s.size() > 128 || !std::isalnum(static_cast<unsigned char>(s[0]))) return false;
    for (char c : s) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}
}  // namespace

bool ToolGrantsFile::granted(const std::string& principal, const std::string& capability) const {
#if defined(_WIN32)
    (void)principal; (void)capability;
    return false;
#else
    if (!grant_identifier(principal)) return false;
    const int fd = ::open(path().c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st {};
    std::string raw;
    bool ok = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0077) == 0 && st.st_uid == ::geteuid() &&
              st.st_nlink == 1;
    char buf[8192];
    while (ok) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0) ok = false;
        if (n <= 0) break;
        raw.append(buf, static_cast<std::size_t>(n));
        if (raw.size() > 65536) ok = false;
    }
    ::close(fd);
    if (!ok) return false;
    bool allow = false;
    std::size_t at = 0;
    while (at <= raw.size()) {
        std::size_t nl = raw.find('\n', at);
        if (nl == std::string::npos) nl = raw.size();
        const std::string line = raw.substr(at, nl - at);
        at = nl + 1;
        std::vector<std::string> fields;
        std::string cur;
        for (char c : line) {
            if (std::isspace(static_cast<unsigned char>(c))) {
                if (!cur.empty()) fields.push_back(cur);
                cur.clear();
            } else {
                cur += c;
            }
        }
        if (!cur.empty()) fields.push_back(cur);
        if (fields.empty() || fields[0][0] == '#') continue;
        if (fields.size() != 2 || !grant_identifier(fields[0]) || !grant_identifier(fields[1])) return false;
        if (fields[0] == principal && fields[1] == capability) allow = true;
    }
    return allow;
#endif
}

std::string ToolGrantsFile::grant_how(const std::string& principal, const std::string& capability) const {
    const std::string line = (principal.empty() ? std::string("<your AI name>") : principal) + " " + capability;
    return "adding the line \"" + line + "\" to " + path();
}

Status JobManagerReserveHost::start(const JobSpec& spec, std::uint64_t& id) {
    JobRecord rec;
    Status s = jobs_.submit(spec, rec);
    if (s.ok()) id = rec.id;
    return s;
}

Status JobManagerReserveHost::poll(std::uint64_t id, Progress& out) {
    JobRecord rec;
    Status s = jobs_.poll(id, rec);
    if (!s.ok()) return s;
    out.ended = rec.state != JobState::running && rec.state != JobState::starting;
    if (out.ended) {
        (void)jobs_.drain_exited_logs(id);
        (void)jobs_.get(id, rec);
        out.exit = (rec.has_exit_status && !rec.exit_status.signaled) ? rec.exit_status.code : -1;
        out.output = jobs_.tail_log(id);
        out.truncated = rec.log_truncated;
    }
    return Status{};
}

Status JobManagerReserveHost::cancel(std::uint64_t id) {
    JobRecord rec;
    return jobs_.cancel(id, rec);
}

namespace {

ReserveToolAnswer run_project(ReserveToolEnv& env, const ReserveCaller& caller, const Args& a) {
#if defined(_WIN32)
    (void)env; (void)caller; (void)a;
    return fail("project jobs are not available on this platform");
#else
    if (!a.argv || a.argv->empty() || a.argv->size() > kReserveJobMaxArgv || (*a.argv)[0].empty() || a.has_lease ||
        a.minutes) {
        return fail("supply argv for a project job");
    }
    if (a.action == "sandbox" && (a.exclusive || a.slots || a.wait_seconds)) {
        return fail("reservation options require run");
    }
    const int seconds = a.seconds.value_or(kReserveJobDefaultSeconds);
    const int wait = a.wait_seconds.value_or(0);
    if (seconds < 1 || seconds > kReserveJobMaxSeconds || wait < 0 || wait > kReserveJobMaxWaitSeconds) {
        return fail("invalid job duration");
    }
    if (caller.project.empty() || caller.project[0] != '/') return fail("missing bound project");
    if (env.jobs == nullptr) return fail("project jobs are not available on this server");
    std::string project;
    std::string state;
    if (!real_path(caller.project, project)) return fail("invalid project binding");
    if (caller.state_dir.empty() || !real_path(caller.state_dir, state)) return fail("invalid project binding");
    // A project must not contain nexus state or be inside it.
    bool overlaps = project == "/" || under(project, state);
    if (!overlaps && under(state, project)) {
        std::string own;
        overlaps = caller.work_root.empty() || !real_path(caller.work_root + "/" + caller.principal, own) ||
                   caller.principal.empty() || caller.principal.find('/') != std::string::npos ||
                   !under(own, project) || !under(state, own);
    }
    if (overlaps) return fail("project overlaps server state");
    for (const char* rel : kProtectedLinkPaths) {
        struct stat st {};
        if (::lstat((project + "/" + rel).c_str(), &st) == 0 && S_ISLNK(st.st_mode)) {
            return fail("protected path " + std::string(rel) + " cannot be a symbolic link");
        }
    }

    auto now_ms = env.now_ms ? env.now_ms : default_now_ms;
    auto sleep_ms = env.sleep_ms ? env.sleep_ms
                                 : [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
    auto stopped = [&env]() { return env.stop_requested && env.stop_requested(); };

    // run: a one-minute job lease, asked for until it is held or the wait is over (v1 runProject).
    std::string held;
    if (a.action == "run") {
        const std::int64_t until = now_ms() + static_cast<std::int64_t>(wait) * 1000;
        for (;;) {
            if (stopped()) return fail("project run cancelled");
            Args acq = a;
            acq.minutes = kJobLeaseMinutes;
            ReserveReply rep;
            Status s = env.pool->execute(to_request(acq, caller, "acquire", true), rep);
            if (!s.ok()) return fail(s.what);
            if (rep.state == "held" && rep.has_lease) {
                held = rep.your_lease.token;
                break;
            }
            if (now_ms() >= until) {
                int want = a.slots.value_or(1);
                if (a.exclusive && *a.exclusive) want = rep.capacity;
                return ReserveToolAnswer{kReserveNoSlotExit, true,
                                         reserve_no_slot_message(want, rep.capacity, rep.available, wait)};
            }
            sleep_ms(kSlotPollMs);
        }
    }
    auto release = [&]() {
        if (held.empty()) return;
        ReserveRequest r;
        r.action = "release";
        r.owner = caller.owner;
        r.principal = caller.principal;
        r.lease = held;
        r.job = true;
        ReserveReply rep;
        (void)env.pool->execute(r, rep);
    };

    std::string scratch;
    if (Status s = make_scratch(scratch); !s.ok()) {
        release();
        return fail(s.what);
    }
    auto cleanup = [&]() {
        remove_all_nofollow(scratch);
        release();
    };
    Snapshot snap;
    if (Status s = snapshot_protected(project, snap); !s.ok()) {
        cleanup();
        return fail(s.what);
    }

    JobSpec spec;
    spec.principal = caller.principal;
    spec.name = "reserve-" + a.action;
    spec.session_id = caller.owner;
    spec.argv = *a.argv;
    spec.inherit_environment = false;
    spec.environment = {"PATH=/usr/bin:/bin", "HOME=" + scratch, "TMPDIR=" + scratch, "LANG=C"};
    spec.directory = project;
    spec.wall.profile_id = caller.principal;
    spec.wall.rw_paths = {project, scratch};
    spec.wall.allow_network = false;
    spec.max_drain_bytes = kReserveJobOutputCap;
    spec.log_capacity_bytes = kReserveJobOutputCap + 64;
    std::uint64_t id = 0;
    if (Status s = env.jobs->start(spec, id); !s.ok()) {
        cleanup();
        return fail("project job: " + s.what);
    }

    const std::int64_t deadline = now_ms() + static_cast<std::int64_t>(seconds) * 1000;
    std::int64_t renew_at = now_ms() + kRenewEveryMs;
    std::string reason;
    ReserveJobHost::Progress prog;
    for (;;) {
        if (Status s = env.jobs->poll(id, prog); !s.ok()) {
            (void)env.jobs->cancel(id);
            (void)verify_and_restore(project, snap);
            cleanup();
            return fail("project job: " + s.what);
        }
        if (prog.ended) break;
        if (reason.empty()) {
            if (stopped()) {
                reason = "caller stopped";
            } else if (now_ms() >= deadline) {
                reason = "project job timed out after " + std::to_string(seconds) + " s (the limit), killed";
            } else if (!held.empty() && now_ms() >= renew_at) {
                ReserveRequest r;
                r.action = "renew";
                r.owner = caller.owner;
                r.principal = caller.principal;
                r.lease = held;
                r.job = true;
                r.has_minutes = true;
                r.minutes = kJobLeaseMinutes;
                ReserveReply rep;
                if (!env.pool->execute(r, rep).ok()) reason = "reservation lost";
                renew_at = now_ms() + kRenewEveryMs;
            }
            if (!reason.empty()) (void)env.jobs->cancel(id);
        }
        sleep_ms(kWatchPollMs);
    }
    const std::string changed = verify_and_restore(project, snap);
    cleanup();
    if (!reason.empty()) return fail(reason);
    if (!changed.empty()) return fail("protected path " + changed + " cannot be modified inside the sandbox");
    // v1 encoded a Go map: keys sorted, and <, > and & escaped as encoding/json does.
    return ok_json("{\"exit\":" + std::to_string(prog.exit) + ",\"output\":" + go_json_string(prog.output) +
                   ",\"state\":\"finished\",\"truncated\":" + (prog.truncated ? "true" : "false") + "}");
#endif
}

}  // namespace

ReserveToolAnswer reserve_tool_call(ReserveToolEnv& env, const ReserveCaller& caller, std::string_view arguments_json) {
    if (env.pool == nullptr) return fail("reservations are not available on this server");
    if (caller.owner.empty()) return fail("invalid reservation context");
    Args a;
    std::string err;
    if (!parse_args(arguments_json, a, err)) return fail(err);
    a.has_lease = !a.lease.empty();
    if (a.action == "run" || a.action == "sandbox") return run_project(env, caller, a);
    if (a.argv || a.wait_seconds || a.seconds) return fail("execution arguments apply only to a job");
    ReserveReply rep;
    Status s = env.pool->execute(to_request(a, caller, a.action, false), rep);
    if (!s.ok()) return fail(s.what);
    return ok_json(reserve_reply_json(rep));
}

}  // namespace nexus::app::jobs
