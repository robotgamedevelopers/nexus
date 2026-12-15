// nexus application, layer A7: nexus_rough_edge and its store (see rough_edge.h). Ported from v1
// src/server/house.cpp (nexus 1.0.73): the records, the ids, the receipts, mine and the tells keep v1's words.
#include "app/broker/rough_edge.h"

#include "app/broker/sha256.h"
#include "core/platform/platform.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <ctime>
#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::broker::rough_edge {

namespace {

constexpr const char* kEdgesHeader = "nexus-house-edges 1";

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

std::string trim(std::string_view s) {
    std::size_t b = 0, e = s.size();
    while (b < e && is_space(s[b])) ++b;
    while (e > b && is_space(s[e - 1])) --e;
    return std::string(s.substr(b, e - b));
}

// At most `n` bytes of `s` on one line, cut at a whole character, "..." when cut.
std::string cut(std::string_view s, std::size_t n) {
    std::string one;
    for (char c : s) one += (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
    if (one.size() <= n) return one;
    std::size_t end = n;
    while (end > 0 && (static_cast<unsigned char>(one[end]) & 0xC0) == 0x80) --end;
    return one.substr(0, end) + "...";
}

std::uint64_t number(const std::map<std::string, std::string>& r, const char* key) {
    const auto it = r.find(key);
    if (it == r.end() || it->second.empty() || it->second.size() > 19 ||
        it->second.find_first_not_of("0123456789") != std::string::npos)
        return 0;
    return std::stoull(it->second);
}

std::string get(const std::map<std::string, std::string>& r, const char* key) {
    const auto it = r.find(key);
    return it == r.end() ? std::string() : it->second;
}

std::string short_build(const std::string& build) { return build.substr(0, 8); }

// "nexus 0.2.17, build 3f2a1b9c", or what is known of it.
std::string named(const std::string& version, const std::string& build) {
    if (build.empty()) return "a build run from a build tree";
    return (version.empty() ? std::string("nexus") : "nexus " + version) + ", build " + short_build(build);
}

bool whole_text(const std::string& s) { return s.find('\0') == std::string::npos; }

BrokerInfraResult ok_result(const std::string& action, AccessDomain dom, std::string text) {
    BrokerInfraResult r;
    r.ok = true;
    r.text = std::move(text);
    r.capability = "rough_edge." + action;
    r.action = action;
    r.domain = dom;
    return r;
}

BrokerInfraResult refusal(const std::string& action, AccessDomain dom, std::string text) {
    BrokerInfraResult r;
    r.refused = true;
    r.text = std::move(text);
    r.capability = "rough_edge." + (action.empty() ? std::string("call") : action);
    r.action = action;
    r.domain = dom;
    return r;
}

}  // namespace

const char* const kToolDescription =
    "Report something in nexus that grates, the moment it happens: you get a receipt and are told when a build with "
    "the fix is running. mine lists the edges you reported and their state.";

const char* const kToolSchema =
    R"J({"type":"object","properties":{)J"
    R"J("action":{"type":"string","enum":["report","mine"],"description":"report (the default) or mine"},)J"
    R"J("did":{"type":"string","maxLength":4096,"description":"What you did"},)J"
    R"J("happened":{"type":"string","maxLength":4096,"description":"What happened"},)J"
    R"J("expected":{"type":"string","maxLength":4096,"description":"What you expected"},)J"
    R"J("how_often":{"type":"string","enum":["once","sometimes","often","always"],)J"
    R"J("description":"How often it happens (once when left out)"}},)J"
    R"J("additionalProperties":false})J";

std::string escape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '\t': out += "\\t"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        default: out += c;
        }
    }
    return out;
}

std::string unescape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\\' || i + 1 == text.size()) {
            out += text[i];
            continue;
        }
        const char n = text[++i];
        out += n == 't' ? '\t' : n == 'n' ? '\n' : n == 'r' ? '\r' : n;
    }
    return out;
}

std::string record_line(const Fields& fields) {
    std::string line;
    for (const auto& kv : fields) {
        if (!line.empty()) line += '\t';
        line += kv.first + "=" + escape(kv.second);
    }
    return line + "\n";
}

std::map<std::string, std::string> parse_record(std::string_view line) {
    std::map<std::string, std::string> out;
    std::size_t start = 0;
    while (start <= line.size()) {
        const std::size_t tab = line.find('\t', start);
        const std::string_view field =
            line.substr(start, tab == std::string_view::npos ? std::string_view::npos : tab - start);
        const std::size_t eq = field.find('=');
        if (eq != std::string_view::npos && eq > 0) out[std::string(field.substr(0, eq))] = unescape(field.substr(eq + 1));
        if (tab == std::string_view::npos) break;
        start = tab + 1;
    }
    return out;
}

std::vector<std::string_view> complete_lines(std::string_view text) {
    std::vector<std::string_view> lines;
    std::size_t start = 0;
    for (std::size_t nl = text.find('\n'); nl != std::string_view::npos; nl = text.find('\n', start)) {
        lines.push_back(text.substr(start, nl - start));
        start = nl + 1;
    }
    return lines;
}

std::string edge_id(std::string_view did, std::string_view happened) {
    const auto norm = [](std::string_view s) {
        std::string out;
        bool space = false;
        for (char c : s) {
            if (is_space(c)) {
                space = !out.empty();
                continue;
            }
            if (space) out += ' ';
            space = false;
            out += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        }
        while (!out.empty() && out.back() == '.') out.pop_back();
        return out;
    };
    Sha256 h;
    h.update(norm(did) + "\n" + norm(happened));
    return "re-" + h.hex().substr(0, 8);
}

std::map<std::string, std::string> parse_fixed_list(std::string_view text) {
    std::map<std::string, std::string> fixed;
    const std::string whole = std::string(text) + "\n";
    for (std::string_view raw : complete_lines(whole)) {
        const std::string line = trim(raw);
        if (line.empty() || line[0] == '#') continue;
        const std::size_t sp = line.find_first_of(" \t");
        const std::string id = line.substr(0, sp);
        if (id.size() != 11 || id.rfind("re-", 0) != 0 ||
            id.find_first_not_of("0123456789abcdef", 3) != std::string::npos)
            continue;
        fixed[id] = sp == std::string::npos ? std::string() : trim(line.substr(sp));
    }
    return fixed;
}

RunningBuild read_running_build(const std::string& source_dir, const std::string& build) {
    RunningBuild rb;
    rb.build = build;
    std::string facts, fixed;
    if (source_dir.empty() || !core::platform::read_file(source_dir + "/NEXUS-SOURCE", 1u << 20, facts).ok()) return rb;
    for (std::string_view line : complete_lines(facts + "\n")) {
        const std::size_t sp = line.find(' ');
        if (sp != std::string_view::npos && line.substr(0, sp) == "version") rb.version = trim(line.substr(sp + 1));
    }
    if (core::platform::read_file(source_dir + "/docs/rough-edges-fixed.txt", 16u << 20, fixed).ok())
        rb.fixed = parse_fixed_list(fixed);
    return rb;
}

Disk platform_disk() {
    Disk d;
#if !defined(_WIN32)
    d.read = [](const std::string& path, std::string* text, std::string* why) {
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            if (errno == ENOENT) return ReadResult::Absent;
            if (why) *why = "cannot open " + path + ": " + std::strerror(errno);
            return ReadResult::Error;
        }
        text->clear();
        char buffer[64 * 1024];
        for (;;) {
            const ssize_t n = ::read(fd, buffer, sizeof buffer);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) {
                if (why) *why = "cannot read " + path + ": " + std::strerror(errno);
                ::close(fd);
                return ReadResult::Error;
            }
            if (n == 0) break;
            text->append(buffer, static_cast<std::size_t>(n));
        }
        ::close(fd);
        return ReadResult::Ok;
    };
    // v1's posixDisk append (src/server/house.cpp), as it was.
    d.append = [](const std::string& path, const std::string& header, const std::string& text, std::string* why) {
        const auto fail = [&](const std::string& what) {
            if (why) *why = what + " " + path + ": " + std::strerror(errno);
            return false;
        };
        for (std::size_t slash = path.find('/', 1); slash != std::string::npos; slash = path.find('/', slash + 1)) {
            const std::string sub = path.substr(0, slash);
            if (::mkdir(sub.c_str(), 0700) == 0) {
                const std::string parent = sub.substr(0, sub.rfind('/'));
                const int pfd = ::open(parent.empty() ? "/" : parent.c_str(), O_RDONLY | O_CLOEXEC);
                if (pfd >= 0) {
                    ::fsync(pfd);
                    ::close(pfd);
                }
            } else if (errno != EEXIST) {
                return fail("cannot make the directory for");
            }
        }
        struct stat st{};
        bool fresh = ::stat(path.c_str(), &st) != 0 || st.st_size == 0;
        const int fd = ::open(path.c_str(), O_RDWR | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
        if (fd < 0) return fail("cannot open");
        // A last line a crash cut (no newline) was never receipted: it goes.
        char last = '\n';
        if (!fresh && ::pread(fd, &last, 1, st.st_size - 1) == 1 && last != '\n') {
            off_t keep = st.st_size - 1;
            for (char c = 0; keep > 0 && ::pread(fd, &c, 1, keep - 1) == 1 && c != '\n';) --keep;
            if (::ftruncate(fd, keep) != 0) {
                ::close(fd);
                return fail("cannot cut the unfinished last line of");
            }
            fresh = keep == 0;
        }
        const std::string all = fresh ? header + "\n" + text : text;
        const char* p = all.data();
        std::size_t left = all.size();
        while (left > 0) {
            const ssize_t n = ::write(fd, p, left);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                ::close(fd);
                return fail("cannot write");
            }
            p += n;
            left -= static_cast<std::size_t>(n);
        }
        if (::fsync(fd) != 0) {
            ::close(fd);
            return fail("cannot make durable");
        }
        ::close(fd);
        if (fresh) {
            const std::string parent = path.substr(0, path.rfind('/'));
            const int pfd = ::open(parent.c_str(), O_RDONLY | O_CLOEXEC);
            if (pfd >= 0) {
                ::fsync(pfd);
                ::close(pfd);
            }
        }
        return true;
    };
#else
    d.read = [](const std::string& path, std::string* text, std::string* why) {
        const core::platform::Status st = core::platform::read_file(path, kFileMax, *text);
        if (st.ok()) return ReadResult::Ok;
        if (st.code == core::platform::Code::not_found) return ReadResult::Absent;
        if (why) *why = st.what;
        return ReadResult::Error;
    };
    d.append = [read = d.read](const std::string& path, const std::string& header, const std::string& text,
                               std::string* why) {
        std::string whole;
        const ReadResult r = read(path, &whole, why);
        if (r == ReadResult::Error) return false;
        const std::size_t nl = whole.rfind('\n');
        whole = nl == std::string::npos ? std::string() : whole.substr(0, nl + 1);
        if (whole.empty()) whole = header + "\n";
        whole += text;
        const std::size_t slash = path.find_last_of("/\\");
        if (slash != std::string::npos && slash > 0 && !core::platform::directory_exists(path.substr(0, slash))) {
            const core::platform::Status st = core::platform::durable_make_directory(path.substr(0, slash));
            if (!st.ok()) {
                if (why) *why = st.what;
                return false;
            }
        }
        const core::platform::Status st = core::platform::durable_replace(path, whole.data(), whole.size());
        if (!st.ok() && why) *why = st.what;
        return st.ok();
    };
#endif
    return d;
}

std::string utc_minute(std::uint64_t ms) {
    const std::time_t t = static_cast<std::time_t>(ms / 1000);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buffer[32];
    std::strftime(buffer, sizeof buffer, "%Y-%m-%d %H:%M UTC", &tm);
    return buffer;
}

std::string utc_day(std::uint64_t ms) { return utc_minute(ms).substr(0, 10); }

Store::Store(std::function<std::string()> house_dir, Disk disk, RunningBuild running)
    : dir_(std::move(house_dir)), disk_(std::move(disk)), running_(std::move(running)) {}

Store::Store(std::string house_dir, Disk disk, RunningBuild running)
    : Store([d = std::move(house_dir)] { return d; }, std::move(disk), std::move(running)) {}

bool Store::load(std::string* why) {
    std::lock_guard<std::mutex> lock(mu_);
    return load_locked(why);
}

bool Store::load_locked(std::string* why) {
    edges_.clear();
    loaded_ = true;
    broken_.clear();
    const auto refuse = [&](const std::string& what) {
        broken_ = what;
        trouble_ = what;
        if (why) *why = what;
        return false;
    };
    std::string text, problem;
    const ReadResult rr = disk_.read(dir_() + "/edges", &text, &problem);
    if (rr == ReadResult::Absent) return true;
    if (rr == ReadResult::Error)
        return refuse(problem.empty() ? "cannot read " + dir_() + "/edges" : problem);
    const std::string want = std::string(kEdgesHeader).substr(0, std::string(kEdgesHeader).rfind(' ') + 1);
    if (!text.empty() && text.rfind(want, 0) != 0)
        return refuse(dir_() + "/edges does not start with \"" + want + "\": it is not this server's house file");
    const auto lines = complete_lines(text);
    for (std::size_t i = 1; i < lines.size(); ++i) {
        const auto r = parse_record(lines[i]);
        const std::string kind = get(r, "kind"), id = get(r, "id");
        if (id.empty()) continue;
        if (kind == "report") {
            Edge& e = edges_[id];
            e.id = id;
            e.reports.push_back({get(r, "ai"), get(r, "harness"), get(r, "build"), get(r, "version"), get(r, "often"),
                                 number(r, "at"), get(r, "did"), get(r, "happened"), get(r, "expected")});
        } else if (kind == "fixed") {
            const auto e = edges_.find(id);
            if (e != edges_.end() && e->second.fixed_build.empty()) {
                e->second.fixed_build = get(r, "build");
                e->second.fixed_version = get(r, "version");
                e->second.fixed_line = get(r, "line");
                e->second.fixed_at = number(r, "at");
            }
        } else if (kind == "told") {
            const auto e = edges_.find(id);
            if (e != edges_.end()) e->second.told.insert(get(r, "ai"));
        }
    }
    return true;
}

bool Store::ready_locked(std::string* why) {
    if (!loaded_) (void)load_locked(nullptr);
    if (broken_.empty()) return true;
    if (why) *why = broken_;
    return false;
}

bool Store::write_locked(const Fields& fields, std::string* why) {
    std::string problem;
    if (!ready_locked(&problem)) {
        if (why) *why = problem;
        return false;
    }
    if (!disk_.append(dir_() + "/edges", kEdgesHeader, record_line(fields), &problem)) {
        trouble_ = problem.empty() ? std::string("cannot write ") + dir_() + "/edges" : problem;
        if (why) *why = trouble_;
        return false;
    }
    return true;
}

Reply Store::report(const std::string& ai, const std::string& harness, const std::string& did,
                    const std::string& happened, const std::string& expected, const std::string& often,
                    std::uint64_t now, const std::function<std::string(const std::string&)>& keep) {
    const std::string how = often.empty() ? "once" : often;
    if (how != "once" && how != "sometimes" && how != "often" && how != "always")
        return {{}, "how_often is once, sometimes, often or always; \"" + cut(how, 40) + "\" is none of them."};
    for (const auto& field : {std::pair<const char*, const std::string*>{"did", &did}, {"happened", &happened},
                              {"expected", &expected}}) {
        if (trim(*field.second).empty())
            return {{}, std::string("Say ") + field.first +
                            ": a rough edge is what you did, what happened and what you expected."};
        if (field.second->size() > kEdgeTextMax || !whole_text(*field.second))
            return {{}, std::string(field.first) + " is past " + std::to_string(kEdgeTextMax) +
                            " bytes, or holds a NUL; say it shorter."};
    }
    const std::string id = edge_id(did, happened);
    const std::string kept_did = keep ? keep(did) : did, kept_happened = keep ? keep(happened) : happened,
                      kept_expected = keep ? keep(expected) : expected;
    std::lock_guard<std::mutex> lock(mu_);
    std::string problem;
    if (!write_locked({{"kind", "report"}, {"id", id}, {"ai", ai}, {"harness", harness}, {"build", running_.build},
                       {"version", running_.version}, {"at", std::to_string(now)}, {"often", how}, {"did", kept_did},
                       {"happened", kept_happened}, {"expected", kept_expected}},
                      &problem))
        return {{}, "Not recorded: " + problem + ". Nothing was kept; call again."};
    Edge& e = edges_[id];
    e.id = id;
    e.reports.push_back({ai, harness, running_.build, running_.version, how, now, kept_did, kept_happened, kept_expected});
    std::string receipt;
    if (e.reports.size() == 1) {
        receipt = "Rough edge " + id + " recorded at " + utc_minute(now) + ", on " + named(running_.version, running_.build) +
                  ". The builders see it in their list of rough edges. When a build with its fix is serving you, nexus "
                  "sends you a message saying so. nexus_rough_edge mine lists yours.";
    } else {
        std::set<std::string> who;
        for (const Report& r : e.reports) who.insert(r.ai);
        receipt = "Added to rough edge " + id + ", first reported on " + utc_day(e.reports.front().at) + " by " +
                  e.reports.front().ai + ": " + std::to_string(e.reports.size()) + " reports from " +
                  std::to_string(who.size()) + (who.size() == 1 ? " AI" : " AIs") +
                  " now. You will be told when a build with its fix is serving you.";
    }
    if (const auto f = running_.fixed.find(id); f != running_.fixed.end())
        receipt += " Note: " + named(running_.version, running_.build) + ", serving you now, lists it as fixed (" +
                   f->second + "). Your report tells the builders the fix did not hold.";
    return {receipt, {}};
}

Reply Store::mine(const std::string& ai) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (!loaded_) (void)const_cast<Store*>(this)->load_locked(nullptr);
    std::string out;
    std::size_t n = 0;
    for (const auto& kv : edges_) {
        const std::string& id = kv.first;
        const Edge& e = kv.second;
        const auto r = std::find_if(e.reports.begin(), e.reports.end(), [&](const Report& x) { return x.ai == ai; });
        if (r == e.reports.end()) continue;
        ++n;
        std::string state;
        if (running_.fixed.count(id)) {
            state = "fixed in " + named(running_.version, running_.build) + ", serving you now" +
                    (e.told.count(ai) ? "" : " (the message telling you is on its way)");
        } else if (!e.fixed_build.empty()) {
            state = "fixed in " + named(e.fixed_version, e.fixed_build) + ", which is not the build serving you now";
        } else {
            state = "open, " + std::to_string(e.reports.size()) + (e.reports.size() == 1 ? " report" : " reports");
        }
        out += id + "  " + utc_day(r->at) + "  " + state + "\n    " + cut(r->happened, 160) + "\n";
    }
    if (n == 0)
        return {"You have reported no rough edges. When something grates, nexus_rough_edge report says so in one call.",
                {}};
    return {std::to_string(n) + (n == 1 ? " rough edge" : " rough edges") + " you reported:\n" + out, {}};
}

std::vector<Tell> Store::pass(std::uint64_t now, const std::vector<std::string>& ais) {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<Tell> owed;
    if (!ready_locked(nullptr) || running_.build.empty()) return owed;
    // The edges the running build lists as fixed, noted once each.
    for (const auto& kv : running_.fixed) {
        const auto e = edges_.find(kv.first);
        if (e == edges_.end() || !e->second.fixed_build.empty()) continue;
        if (write_locked({{"kind", "fixed"}, {"id", kv.first}, {"build", running_.build}, {"version", running_.version},
                          {"at", std::to_string(now)}, {"line", kv.second}},
                         nullptr)) {
            e->second.fixed_build = running_.build;
            e->second.fixed_version = running_.version;
            e->second.fixed_line = kv.second;
            e->second.fixed_at = now;
        }
    }
    const std::set<std::string> here(ais.begin(), ais.end());
    for (const auto& kv : edges_) {
        const Edge& e = kv.second;
        const auto f = running_.fixed.find(kv.first);
        if (f == running_.fixed.end()) continue;
        std::set<std::string> seen;
        for (const Report& r : e.reports) {
            if (!here.count(r.ai) || e.told.count(r.ai) || !seen.insert(r.ai).second) continue;
            Tell t;
            t.to = r.ai;
            t.edge = kv.first;
            t.subject = "Rough edge " + kv.first + " is fixed";
            t.body = "The rough edge you reported on " + utc_day(r.at) + " (" + kv.first + ": \"" + cut(r.happened, 200) +
                     "\") is fixed in " + named(running_.version, running_.build) + ", which is serving you now" +
                     (f->second.empty() ? std::string(".") : ": " + f->second + ".") +
                     " If it still grates, report it again with nexus_rough_edge.";
            owed.push_back(std::move(t));
        }
    }
    return owed;
}

bool Store::delivered(const Tell& t, std::uint64_t now, std::string* why) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto e = edges_.find(t.edge);
    if (e == edges_.end() || e->second.told.count(t.to)) return true;
    if (!write_locked({{"kind", "told"}, {"id", t.edge}, {"ai", t.to}, {"build", running_.build},
                       {"at", std::to_string(now)}},
                      why))
        return false;
    e->second.told.insert(t.to);
    return true;
}

std::size_t Store::deliver_owed(std::uint64_t now, const std::vector<std::string>& ais,
                                const std::function<Sent(const Tell&)>& send) {
    std::size_t recorded = 0;
    for (const Tell& t : pass(now, ais)) {
        const Sent s = send(t);
        if (s == Sent::NotYet) continue;
        if (delivered(t, now, nullptr)) ++recorded;
    }
    return recorded;
}

std::map<std::string, Store::Edge> Store::edges() const {
    std::lock_guard<std::mutex> lock(mu_);
    return edges_;
}

std::string Store::trouble() const {
    std::lock_guard<std::mutex> lock(mu_);
    return trouble_;
}

const char* const kNoHouse = "This server keeps no house (its log says why).";

// v1's driver checks (drivers/claude/src/house.ts houseFields, drivers/rpc/nexus_rpc/house_tool.py), in their order and
// words, then v1's server (src/server/server.cpp houseCall, House::report). In v2 no driver stands in front of the
// broker, so these are the words the AI sees.
BrokerInfraResult handle_rough_edge(const CallerContext& caller, const JsonValue& args, Store* store,
                                    const std::string& harness, std::uint64_t now_ms, const SecretRedactor* red) {
    const AccessDomain dom = caller.access_domain();
    static const char* const kKnown[] = {"action", "did", "happened", "expected", "how_often"};
    if (!args.is_object()) return refusal("", dom, "Unknown field \"\".");
    for (const auto& kv : args.object_val)
        if (std::find_if(std::begin(kKnown), std::end(kKnown), [&](const char* k) { return kv.first == k; }) ==
            std::end(kKnown))
            return refusal("", dom, "Unknown field \"" + kv.first + "\".");
    // args['action'] ?? 'report': missing or null is report; a non-string is shown as JSON.
    std::string action = "report";
    if (const JsonValue* a = args.find("action"); a != nullptr && !a->is_null()) {
        if (a->is_string()) {
            action = a->string_val;
        } else {
            return refusal("", dom, "Unknown action \"" + dump_json(*a) + "\": use report or mine.");
        }
    }
    if (action != "report" && action != "mine")
        return refusal("", dom, "Unknown action \"" + action + "\": use report or mine.");
    std::string did, happened, expected, often;
    if (action == "report") {
        for (const char* k : {"did", "happened", "expected"})
            if (args.find(k) == nullptr) return refusal(action, dom, "A report needs did, happened and expected.");
        for (const auto& field : {std::pair<const char*, std::string*>{"did", &did}, {"happened", &happened},
                                  {"expected", &expected}}) {
            const JsonValue* v = args.find(field.first);
            if (!v->is_string()) return refusal(action, dom, std::string(field.first) + " is text.");
            if (v->string_val.size() > kEdgeTextMax)
                return refusal(action, dom, std::string(field.first) + " is " + std::to_string(v->string_val.size()) +
                                                " bytes; at most " + std::to_string(kEdgeTextMax) + ".");
            *field.second = v->string_val;
        }
        if (const JsonValue* v = args.find("how_often"); v != nullptr) {
            if (!v->is_string() || (v->string_val != "once" && v->string_val != "sometimes" && v->string_val != "often" &&
                                    v->string_val != "always"))
                return refusal(action, dom, "how_often is once, sometimes, often or always.");
            often = v->string_val;
        }
    }
    if (store == nullptr || caller.ai_name.empty()) return refusal(action, dom, kNoHouse);
    if (action == "mine") return ok_result(action, dom, store->mine(caller.ai_name).receipt);
    // The words are checked and the id made from them as given (v1's id); a secret in them is scrubbed from what is
    // kept, since the house file is read by the builders.
    std::function<std::string(const std::string&)> keep;
    if (red != nullptr) keep = [red](const std::string& t) { return red->redact(t); };
    const Reply r = store->report(caller.ai_name, harness, did, happened, expected, often, now_ms, keep);
    if (!r.error.empty()) return refusal(action, dom, r.error);
    return ok_result(action, dom, r.receipt);
}

}  // namespace nexus::app::broker::rough_edge
