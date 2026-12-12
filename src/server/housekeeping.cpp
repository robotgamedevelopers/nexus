// nexus keeps house: the pure part (server/housekeeping.h, docs/housekeeping.md, models/Housekeeping.tla).

#include "server/housekeeping.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <ctime>
#include <map>
#include <sstream>

namespace nexus::housekeeping {

namespace {

bool plain(std::string_view path) {
    if (path.empty() || path.front() != '/' || path == "/" || path.back() == '/') return false;
    std::size_t start = 1;
    while (start <= path.size()) {
        const auto end = std::min(path.find('/', start), path.size());
        const auto part = path.substr(start, end - start);
        if (part.empty() || part == "." || part == "..") return false;
        start = end + 1;
    }
    for (const char c : path)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) return false;
    return true;
}

bool startsWith(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

std::string baseName(const std::string& path) {
    const auto slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string parentOf(const std::string& path) {
    const auto slash = path.rfind('/');
    return slash == std::string::npos || slash == 0 ? std::string("/") : path.substr(0, slash);
}

bool isHex16(std::string_view name) {
    if (name.size() != 16) return false;
    return std::all_of(name.begin(), name.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

// TLC's states directory for one run: yy-MM-dd-HH-mm-ss, sometimes with .<milliseconds>.
bool isTlcRun(std::string_view name) {
    if (name.size() < 17) return false;
    for (std::size_t i = 0; i < 17; ++i) {
        const char c = name[i];
        if ((i + 1) % 3 == 0) {
            if (c != '-') return false;
        } else if (c < '0' || c > '9') {
            return false;
        }
    }
    if (name.size() == 17) return true;
    if (name[17] != '.' || name.size() == 18) return false;
    return std::all_of(name.begin() + 18, name.end(), [](char c) { return c >= '0' && c <= '9'; });
}

bool parseInt(const std::string& text, std::int64_t* out) {
    const auto end = text.data() + text.size();
    const auto r = std::from_chars(text.data(), end, *out);
    return r.ec == std::errc() && r.ptr == end;
}

} // namespace

const char* kindName(Kind kind) {
    switch (kind) {
    case Kind::Build: return "build output";
    case Kind::NodeModules: return "node_modules";
    case Kind::Cache: return "cache";
    case Kind::Temp: return "nexus temporary directory";
    case Kind::Tlc: return "TLC states";
    case Kind::Spill: return "tool output spill";
    case Kind::Job: return "ssh job";
    case Kind::Clone: return "clone";
    case Kind::Leftover: return "set aside by an earlier run";
    }
    return "?";
}

const char* kindKey(Kind kind) {
    switch (kind) {
    case Kind::Build: return "build";
    case Kind::NodeModules: return "node_modules";
    case Kind::Cache: return "cache";
    case Kind::Temp: return "temp";
    case Kind::Tlc: return "tlc";
    case Kind::Spill: return "spill";
    case Kind::Job: return "jobs";
    case Kind::Clone: return "clones";
    case Kind::Leftover: return "leftover";
    }
    return "?";
}

const char* outcomeName(Outcome outcome) {
    switch (outcome) {
    case Outcome::Removed: return "removed";
    case Outcome::Would: return "would remove";
    case Outcome::Listed: return "listed";
    case Outcome::Kept: return "kept";
    case Outcome::Failed: return "failed";
    }
    return "?";
}

bool removes(const Settings& s, Kind kind) {
    switch (kind) {
    case Kind::Build: return s.build;
    case Kind::NodeModules: return s.nodeModules;
    case Kind::Cache: return s.cache;
    case Kind::Temp: return s.temp;
    case Kind::Tlc: return s.tlc;
    case Kind::Spill: return s.spill;
    case Kind::Job: return s.jobs;
    case Kind::Clone: return s.clones;
    case Kind::Leftover: return true;
    }
    return false;
}

bool within(std::string_view path, std::string_view root) {
    if (root.empty()) return false;
    if (path == root) return true;
    if (root == "/") return !path.empty() && path.front() == '/';
    return path.size() > root.size() && path.substr(0, root.size()) == root && path[root.size()] == '/';
}

std::vector<std::string> rootFloor(const std::vector<std::string>& paths, const std::string& home,
    std::vector<std::string>* dropped) {
    std::vector<std::string> kept;
    const bool homeOK = plain(home);
    // A person's own folders in the home directory: never a root, nor anything in them, whatever the policy says.
    static constexpr std::string_view kPersonal[] = {"/.nexus", "/.ssh", "/.config", "/Library", "/Documents",
        "/Desktop", "/Downloads", "/Pictures", "/Movies", "/Music", "/Public", "/Applications", "/.Trash",
        "/.gnupg", "/.aws", "/.kube", "/.docker"};
    for (const auto& path : paths) {
        bool bad = !homeOK || !plain(path) || within(home, path);
        for (const auto suffix : kPersonal)
            bad = bad || within(path, home + std::string(suffix));
        if (bad) {
            if (dropped) dropped->push_back(path);
        } else if (std::find(kept.begin(), kept.end(), path) == kept.end()) {
            kept.push_back(path);
        }
    }
    // A root inside another is already covered by it.
    std::vector<std::string> out;
    for (const auto& path : kept) {
        const bool inside = std::any_of(kept.begin(), kept.end(), [&](const std::string& o) {
            return o != path && within(path, o);
        });
        if (!inside) out.push_back(path);
    }
    return out;
}

Settings floored(Settings settings, std::vector<std::string>* dropped) {
    settings.roots = rootFloor(settings.roots, settings.home, dropped);
    settings.temps = rootFloor(settings.temps, settings.home, dropped);
    // A host root is one of the roots (or inside one), under the same floor; any other is dropped.
    std::vector<std::string> hosts;
    for (const auto& h : settings.hostRoots) {
        const bool inRoots = std::any_of(settings.roots.begin(), settings.roots.end(),
            [&](const std::string& r) { return within(h, r); });
        if (!inRoots || rootFloor({h}, settings.home).empty()) {
            if (dropped) dropped->push_back(h);
        } else if (std::find(hosts.begin(), hosts.end(), h) == hosts.end()) {
            hosts.push_back(h);
        }
    }
    settings.hostRoots = hosts;
    if (!settings.jobsDir.empty()) {
        // The jobs directory is ~/.nexus-jobs: directly in the home directory, which the floor's rule on the home
        // itself allows (it is below it, not it).
        const auto jobs = rootFloor({settings.jobsDir}, settings.home, dropped);
        settings.jobsDir = jobs.empty() ? std::string() : jobs.front();
    }
    std::vector<std::string> prefixes;
    for (const auto& p : settings.tempPrefixes)
        if (!p.empty() && p.find('/') == std::string::npos) prefixes.push_back(p);
    settings.tempPrefixes = prefixes;
    return settings;
}

bool managed(const std::string& path, const Settings& settings) {
    if (!plain(path)) return false;
    for (const auto& k : settings.keep)
        if (within(path, k) || within(k, path)) return false;
    auto strictly = [&](const std::string& root) { return !root.empty() && path != root && within(path, root); };
    return std::any_of(settings.roots.begin(), settings.roots.end(), strictly) ||
        std::any_of(settings.temps.begin(), settings.temps.end(), strictly) || strictly(settings.jobsDir);
}

std::optional<Kind> classify(std::string_view name, std::string_view parentName, const Facts& facts,
    const Settings& settings, bool inTemp, bool inJobs) {
    if (!facts.exists || facts.keepMark) return std::nullopt;
    if (startsWith(name, kAsidePrefix)) return Kind::Leftover;
    if (inJobs) return isHex16(name) ? std::optional<Kind>(Kind::Job) : std::nullopt;
    if (inTemp) {
        for (const auto& p : settings.tempPrefixes)
            if (startsWith(name, p)) return Kind::Temp;
        return std::nullopt;
    }
    if (startsWith(name, kSpillPrefix)) return Kind::Spill;
    if (facts.git) return Kind::Clone;
    // A build tree whose source is elsewhere: an in-source build's CMakeCache.txt sits beside the source, never this.
    // (Both as the file system resolves them: the Fs resolves CMAKE_HOME_DIRECTORY too.)
    if (facts.cmakeCache && !facts.cmakeHome.empty() && !facts.resolved.empty() &&
        !within(facts.cmakeHome, facts.resolved))
        return Kind::Build;
    if (name == "node_modules" && facts.lockBeside) return Kind::NodeModules;
    if (facts.cachedirTag && name == "target") return Kind::Build;
    if (facts.goCache || facts.cachedirTag) return Kind::Cache;
    if (parentName == "states" && isTlcRun(name)) return Kind::Tlc;
    return std::nullopt;
}

Judgement judge(Kind kind, const Facts& facts, const Settings& s, std::int64_t now, bool isManaged) {
    Judgement j;
    if (!facts.exists) {
        j.why = "it is gone";
        return j;
    }
    if (!isManaged) {
        j.why = "it is outside the directories nexus manages";
        return j;
    }
    if (facts.keepMark) {
        j.why = std::string("it holds ") + std::string(kKeepMark);
        return j;
    }
    // A clone housekeeping runs no git in is never judged clean or pushed: kept, saying why.
    if (kind == Kind::Clone && !facts.gitRefused.empty()) {
        j.why = "housekeeping runs no git in it: " + facts.gitRefused;
        return j;
    }
    if (kind == Kind::Cache && facts.bytes <= s.cacheMaxBytes) {
        j.why = "the cache is " + sizeText(facts.bytes) + ", within its " + sizeText(s.cacheMaxBytes);
        return j;
    }
    if (kind == Kind::Job) {
        if (!facts.collected) {
            j.why = "its exit code has not come home";
            return j;
        }
        if (now - facts.collectedAt < s.jobKeepSeconds) {
            j.why = "its exit came home " + ageText(now - facts.collectedAt) + " ago, within its keep time";
            return j;
        }
    }
    const std::int64_t quiet = kind == Kind::Clone ? s.cloneQuietSeconds : s.quietSeconds;
    if (kind != Kind::Leftover && now - facts.newest < quiet) {
        j.why = "touched " + ageText(std::max<std::int64_t>(0, now - facts.newest)) + " ago, within the quiet time of " +
            ageText(quiet);
        return j;
    }
    if (facts.busy) {
        j.why = "a process works in it";
        return j;
    }
    if (kind == Kind::Clone) {
        if (!facts.clean) {
            j.why = "it has uncommitted or stashed work";
            return j;
        }
        if (!facts.pushed) {
            j.why = "it has commits on no remote branch";
            return j;
        }
    }
    j.eligible = true;
    j.remove = removes(s, kind);
    if (kind == Kind::Leftover) j.why = "an earlier run set it aside and did not finish";
    else if (kind == Kind::Job) j.why = "its exit came home " + ageText(now - facts.collectedAt) + " ago";
    else if (kind == Kind::Cache) j.why = "the cache is " + sizeText(facts.bytes) + ", past its " + sizeText(s.cacheMaxBytes);
    else j.why = "untouched " + ageText(now - facts.newest) + ", no process in it";
    if (kind == Kind::Clone) j.why += ", clean and pushed";
    if (!j.remove) j.why += std::string(kind == Kind::Clone ? "; clones are listed only (housekeeping.remove.clones)"
                                                            : "; this class is off (housekeeping.remove)");
    return j;
}

std::string lineText(const Line& line, std::int64_t now) {
    return timeText(now) + " " + outcomeName(line.outcome) + " " + line.path + " (" + kindName(line.kind) + ", " +
        sizeText(line.bytes) + "): " + line.why;
}

std::vector<std::string> hostRootsApart(const std::vector<std::string>& hosts, const std::vector<std::string>& others,
    const std::function<std::string(const std::string&)>& real, std::vector<std::string>* dropped) {
    auto fold = [](std::string p) {
        for (auto& c : p) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        while (p.size() > 1 && p.back() == '/') p.pop_back();
        return p;
    };
    // Each path's names: its words and as resolved, each case-folded.
    auto names = [&](const std::string& p) {
        std::vector<std::string> out{fold(p)};
        const std::string r = real ? real(p) : std::string();
        if (!r.empty()) out.push_back(fold(r));
        return out;
    };
    std::vector<std::string> kept;
    for (const auto& h : hosts) {
        bool clash = false;
        for (const auto& hn : names(h))
            for (const auto& o : others)
                for (const auto& on : names(o))
                    clash = clash || within(hn, on) || within(on, hn);
        if (clash) {
            if (dropped) dropped->push_back(h);
        } else {
            kept.push_back(h);
        }
    }
    return kept;
}

bool hostOnly(const std::string& path, const Settings& settings) {
    return std::any_of(settings.hostRoots.begin(), settings.hostRoots.end(),
        [&](const std::string& root) { return within(path, root); });
}

Run::Run(Fs& fs, Settings settings, std::int64_t now, bool dryRun, std::string reason)
    : fs_(fs), settings_(std::move(settings)), now_(now), dryRun_(dryRun), reason_(std::move(reason)) {}

const std::vector<std::string>& Run::pending() const { return pendingPaths_; }

bool Run::step() {
    last_.reset();
    switch (phase_) {
    case Phase::Scan:
        scan();
        phase_ = Phase::Claim;
        return true;
    case Phase::Claim:
        if (next_ >= candidates_.size()) {
            phase_ = Phase::Done;
            return false;
        }
        claim();
        return true;
    case Phase::Done:
        return false;
    }
    return false;
}

void Run::scan() {
    candidates_.clear();
    for (const auto& root : settings_.roots)
        for (const auto& name : fs_.dirs(root)) walk(root + "/" + name, name, 1, false, false);
    for (const auto& root : settings_.temps)
        for (const auto& name : fs_.dirs(root)) walk(root + "/" + name, name, 1, true, false);
    if (!settings_.jobsDir.empty())
        for (const auto& name : fs_.dirs(settings_.jobsDir)) walk(settings_.jobsDir + "/" + name, name, 1, false, true);
    // The scan lists what is eligible now; each is judged again when its turn comes (claim).
    std::vector<Candidate> listed;
    for (const auto& c : candidates_) {
        const Facts f = cloneFacts(c);
        const Judgement j = judge(c.kind, f, settings_, now_, managed(c.path, settings_));
        if (j.eligible) listed.push_back(c);
        // A clone it runs no git in is said, with why, though it is never a candidate.
        else if (c.kind == Kind::Clone && !f.gitRefused.empty()) lines_.push_back({c.path, c.kind, Outcome::Kept, f.bytes, j.why});
    }
    candidates_ = std::move(listed);
    pendingPaths_.clear();
    for (const auto& c : candidates_) pendingPaths_.push_back(c.path);
    next_ = 0;
}

void Run::walk(const std::string& dir, const std::string& name, int depth, bool inTemp, bool inJobs) {
    if (!managed(dir, settings_)) return;
    const Facts f = fs_.facts(dir, false, false);
    if (!f.exists || f.keepMark) return;
    const auto kind = classify(name, baseName(parentOf(dir)), f, settings_, inTemp, inJobs);
    if (kind) {
        candidates_.push_back({dir, *kind});
        // A clone's build trees are found inside it; anything else is taken whole.
        if (*kind != Kind::Clone) return;
    }
    if (inTemp || inJobs || depth >= settings_.maxDepth || name == ".git") return;
    for (const auto& child : fs_.dirs(dir)) {
        if (child == ".git") continue;
        walk(dir + "/" + child, child, depth + 1, false, false);
    }
}

// The facts of a candidate; git is asked of a clone only under a host root, and a clone elsewhere is refused.
Facts Run::cloneFacts(const Candidate& c) {
    const bool clone = c.kind == Kind::Clone;
    const bool git = clone && hostOnly(c.path, settings_);
    Facts f = fs_.facts(c.path, true, git);
    if (clone && !git) {
        f.clean = f.pushed = false;
        if (f.gitRefused.empty()) f.gitRefused = std::string(kNotHostRoot);
    }
    return f;
}

void Run::claim() {
    const Candidate c = candidates_[next_++];
    pendingPaths_.erase(pendingPaths_.begin());
    // Judged again now: what the scan saw may have changed since (a build started in it, a commit made in it).
    const Facts f = cloneFacts(c);
    const Judgement j = judge(c.kind, f, settings_, now_, managed(c.path, settings_));
    Line line{c.path, c.kind, Outcome::Kept, f.bytes, j.why};
    if (!j.eligible) {
        line.outcome = Outcome::Kept;
    } else if (!j.remove) {
        line.outcome = Outcome::Listed;
    } else if (dryRun_) {
        line.outcome = Outcome::Would;
    } else {
        std::string why;
        const std::string aside = c.kind == Kind::Leftover ? c.path :
            parentOf(c.path) + "/" + std::string(kAsidePrefix) + std::to_string(now_) + "-" + std::to_string(++asides_) +
            "-" + baseName(c.path);
        if (c.kind != Kind::Leftover && !fs_.setAside(c.path, aside, &why)) {
            line.outcome = Outcome::Failed;
            line.why = "could not set it aside: " + why;
        } else if (!fs_.erase(aside, &why)) {
            line.outcome = Outcome::Failed;
            line.why = "set aside as " + aside + " but not erased: " + why + "; the next run finishes it";
        } else {
            line.outcome = Outcome::Removed;
        }
    }
    lines_.push_back(line);
    last_ = line;
}

std::string Run::summary() const {
    std::map<Outcome, std::pair<int, std::int64_t>> totals;
    for (const auto& l : lines_) {
        auto& t = totals[l.outcome];
        ++t.first;
        t.second += l.bytes;
    }
    std::string out = std::string(dryRun_ ? "dry run" : "run") + " at " + timeText(now_) + " (" + reason_ + "): ";
    bool first = true;
    for (const Outcome o : {Outcome::Removed, Outcome::Would, Outcome::Listed, Outcome::Kept, Outcome::Failed}) {
        const auto it = totals.find(o);
        if (it == totals.end()) continue;
        out += std::string(first ? "" : ", ") + outcomeName(o) + " " + std::to_string(it->second.first) + " (" +
            sizeText(it->second.second) + ")";
        first = false;
    }
    if (first) out += "nothing to remove";
    if (phase_ != Phase::Done) out += " [still running]";
    return out;
}

bool low(const Space& space, const Settings& settings) {
    if (space.totalBytes <= 0) return false;
    const std::int64_t share = space.totalBytes / 100 * settings.lowFreePercent;
    return space.freeBytes < std::max(share, settings.lowFreeBytes);
}

bool scheduledFromEnvironment(const char* value) {
    return value == nullptr || std::string_view(value) != "off";
}

std::optional<std::string> Schedule::due(std::int64_t now, const std::vector<Space>& spaces,
    const Settings& settings) const {
    if (!settings.enabled || !settings.scheduled || running_) return std::nullopt;
    for (const auto& s : spaces) {
        if (!low(s, settings)) continue;
        if (lastPressure_ >= 0 && now - lastPressure_ < settings.pressureRepeatSeconds) break;
        return "pressure: " + s.path + " has " + sizeText(s.freeBytes) + " free of " + sizeText(s.totalBytes);
    }
    const std::int64_t at = lastRun_ < 0 ? started_ + settings.firstSeconds : lastRun_ + settings.everySeconds;
    if (now >= at) return std::string("timer");
    return std::nullopt;
}

bool Schedule::lookDue(std::int64_t now, const Settings& settings) const {
    return settings.enabled && settings.scheduled && !running_ &&
        (lookedAt_ < 0 || now - lookedAt_ >= settings.pressureCheckSeconds);
}

void Schedule::started(std::int64_t now, bool pressure) {
    running_ = true;
    lastRun_ = now;
    if (pressure) lastPressure_ = now;
}

void Schedule::adopt(const Running& run) {
    started(run.started, run.reason.rfind("pressure", 0) == 0);
}

std::int64_t Schedule::waitSeconds(std::int64_t now, const Settings& settings) const {
    if (running_) return settings.pressureCheckSeconds;
    const std::int64_t look = lookedAt_ < 0 ? now : lookedAt_ + settings.pressureCheckSeconds;
    // Off: only the next look, at which the settings are read again (they may turn it on).
    if (!settings.enabled || !settings.scheduled) return std::max<std::int64_t>(0, look - now);
    const std::int64_t at = lastRun_ < 0 ? started_ + settings.firstSeconds : lastRun_ + settings.everySeconds;
    return std::max<std::int64_t>(0, std::min(at, look) - now);
}

std::vector<std::string> runArgs(const Settings& s, bool dryRun, const std::string& reason,
    const std::vector<std::string>& busy) {
    std::vector<std::string> a;
    auto num = [&](const char* flag, std::int64_t v) {
        a.push_back(flag);
        a.push_back(std::to_string(v));
    };
    auto list = [&](const char* flag, const std::vector<std::string>& values) {
        for (const auto& v : values) {
            a.push_back(flag);
            a.push_back(v);
        }
    };
    a.push_back("--home");
    a.push_back(s.home);
    list("--root", s.roots);
    list("--host-root", s.hostRoots);
    list("--ai-root", s.aiRoots);
    list("--temp", s.temps);
    list("--temp-prefix", s.tempPrefixes);
    if (!s.jobsDir.empty()) {
        a.push_back("--jobs");
        a.push_back(s.jobsDir);
    }
    list("--keep", s.keep);
    list("--busy", busy);
    num("--quiet", s.quietSeconds);
    num("--clone-quiet", s.cloneQuietSeconds);
    num("--cache-max", s.cacheMaxBytes);
    num("--job-keep", s.jobKeepSeconds);
    num("--max-depth", s.maxDepth);
    std::string off;
    for (const Kind k : {Kind::Build, Kind::NodeModules, Kind::Cache, Kind::Temp, Kind::Tlc, Kind::Spill, Kind::Job})
        if (!removes(s, k)) off += std::string(off.empty() ? "" : ",") + kindKey(k);
    if (!off.empty()) {
        a.push_back("--off");
        a.push_back(off);
    }
    if (s.clones) a.push_back("--remove-clones");
    if (dryRun) a.push_back("--dry-run");
    a.push_back("--reason");
    a.push_back(reason);
    return a;
}

bool parseArgs(const std::vector<std::string>& args, Settings* s, bool* dryRun, std::string* reason,
    std::vector<std::string>* busy, std::string* why) {
    *s = Settings{};
    s->tempPrefixes.clear();
    *dryRun = false;
    reason->clear();
    busy->clear();
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--dry-run") {
            *dryRun = true;
            continue;
        }
        if (a == "--remove-clones") {
            s->clones = true;
            continue;
        }
        if (i + 1 >= args.size()) {
            *why = a + " needs a value";
            return false;
        }
        const std::string& v = args[++i];
        std::int64_t n = 0;
        auto number = [&](std::int64_t* out) {
            if (!parseInt(v, &n) || n < 0) {
                *why = a + " takes a whole number of 0 or more, not " + v;
                return false;
            }
            *out = n;
            return true;
        };
        if (a == "--home") s->home = v;
        else if (a == "--root") s->roots.push_back(v);
        else if (a == "--host-root") s->hostRoots.push_back(v);
        else if (a == "--ai-root") s->aiRoots.push_back(v);
        else if (a == "--temp") s->temps.push_back(v);
        else if (a == "--temp-prefix") s->tempPrefixes.push_back(v);
        else if (a == "--jobs") s->jobsDir = v;
        else if (a == "--keep") s->keep.push_back(v);
        else if (a == "--busy") busy->push_back(v);
        else if (a == "--reason") *reason = v;
        else if (a == "--quiet") { if (!number(&s->quietSeconds)) return false; }
        else if (a == "--clone-quiet") { if (!number(&s->cloneQuietSeconds)) return false; }
        else if (a == "--cache-max") { if (!number(&s->cacheMaxBytes)) return false; }
        else if (a == "--job-keep") { if (!number(&s->jobKeepSeconds)) return false; }
        else if (a == "--max-depth") {
            std::int64_t d = 0;
            if (!number(&d)) return false;
            s->maxDepth = static_cast<int>(std::min<std::int64_t>(d, 64));
        } else if (a == "--off") {
            std::size_t start = 0;
            while (start <= v.size()) {
                const auto end = std::min(v.find(',', start), v.size());
                const std::string key = v.substr(start, end - start);
                if (key == "build") s->build = false;
                else if (key == "node_modules") s->nodeModules = false;
                else if (key == "cache") s->cache = false;
                else if (key == "temp") s->temp = false;
                else if (key == "tlc") s->tlc = false;
                else if (key == "spill") s->spill = false;
                else if (key == "jobs") s->jobs = false;
                else {
                    *why = "--off names no class " + key + " (build, node_modules, cache, temp, tlc, spill, jobs)";
                    return false;
                }
                start = end + 1;
            }
        } else {
            *why = "unknown argument " + a;
            return false;
        }
    }
    if (s->home.empty()) {
        *why = "--home is needed";
        return false;
    }
    if (reason->empty()) *reason = "asked";
    return true;
}

std::string sizeText(std::int64_t bytes) {
    char buf[64];
    const double b = static_cast<double>(bytes);
    if (bytes >= kGiB) std::snprintf(buf, sizeof buf, "%.1f GiB", b / static_cast<double>(kGiB));
    else if (bytes >= (1 << 20)) std::snprintf(buf, sizeof buf, "%.1f MiB", b / static_cast<double>(1 << 20));
    else if (bytes >= 1024) std::snprintf(buf, sizeof buf, "%.1f KiB", b / 1024.0);
    else std::snprintf(buf, sizeof buf, "%lld bytes", static_cast<long long>(bytes));
    return buf;
}

std::string ageText(std::int64_t seconds) {
    auto unit = [](std::int64_t n, const char* one) {
        return std::to_string(n) + " " + one + (n == 1 ? "" : "s");
    };
    if (seconds >= 2 * 86400) return unit(seconds / 86400, "day");
    if (seconds >= 2 * 3600) return unit(seconds / 3600, "hour");
    if (seconds >= 2 * 60) return unit(seconds / 60, "minute");
    return unit(seconds, "second");
}

std::string runningText(const Running& run, bool dryRun) {
    return "housekeeping: running since " + timeText(run.started) + " (" + run.reason + (dryRun ? ", dry run" : "") +
        ")\nprocess " + std::to_string(run.pid) + " started " + std::to_string(run.started) + " reason " + run.reason +
        "\n";
}

std::optional<Running> runningFrom(const std::string& status) {
    if (status.rfind("housekeeping: running since ", 0) != 0) return std::nullopt;
    const auto line = status.find("\nprocess ");
    if (line == std::string::npos) return std::nullopt;   // a run from before this line: it names no process
    std::istringstream in(status.substr(line + 9));
    Running run;
    std::string started, reason;
    if (!(in >> run.pid >> started >> run.started >> reason) || started != "started" || reason != "reason" ||
            run.pid <= 0 || run.started <= 0)
        return std::nullopt;
    std::getline(in >> std::ws, run.reason);
    return run;
}

std::string timeText(std::int64_t seconds) {
    const std::time_t t = static_cast<std::time_t>(seconds);
    std::tm tm{};
    gmtime_r(&t, &tm);
    char buf[64];
    std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S UTC", &tm);
    return buf;
}

} // namespace nexus::housekeeping
