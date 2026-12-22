// Keeping each command-line harness up to date: the book and the steps (harness_update.h; models/HarnessUpdate.tla).

#include "server/harness_update.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <sstream>

namespace nexus::server::harness {

namespace {

constexpr std::string_view kFileHeader = "nexus-harness-updates 1";
// What a step that left the program answering no version calls the version it tried.
constexpr std::string_view kNoVersion = "(no version)";

// The program a step runs: {program} and {version} filled.
std::vector<std::string> filled(const std::vector<std::string>& argv, const std::string& program,
                                const std::string& version) {
    std::vector<std::string> out;
    for (const std::string& w : argv) {
        if (w == "{program}") out.push_back(program);
        else if (w == "{version}") out.push_back(version);
        else out.push_back(w);
    }
    return out;
}

CommandResult runArgv(Ports& ports, const std::vector<std::string>& argv, int seconds) {
    Command c;
    c.program = argv.front();
    c.arguments.assign(argv.begin() + 1, argv.end());
    for (const std::string& w : argv) c.shown += (c.shown.empty() ? "" : " ") + w;
    return ports.run(c, seconds);
}

// How a program that ran ended, in a few words, with the first line of what it said on its error output.
std::string ended(const std::vector<std::string>& argv, const CommandResult& r, int seconds) {
    std::string shown;
    for (const std::string& w : argv) shown += (shown.empty() ? "" : " ") + w;
    std::string what;
    switch (r.end) {
        case CommandResult::End::Exited: what = "exited with status " + std::to_string(r.code); break;
        case CommandResult::End::Signaled: what = "was ended by signal " + std::to_string(r.code); break;
        case CommandResult::End::NotFound: what = "was not found"; break;
        case CommandResult::End::NotStarted: what = "could not be started"; break;
        case CommandResult::End::TimedOut: what = "did not finish within " + std::to_string(seconds) + " s"; break;
    }
    std::string said = r.err.empty() ? r.out : r.err;
    said = said.substr(0, said.find('\n'));
    if (said.size() > 200) said.resize(200);
    return "`" + shown + "` " + what + (said.empty() ? "" : ": " + said);
}

bool ok(const CommandResult& r) { return r.end == CommandResult::End::Exited && r.code == 0; }

std::string oneLine(std::string s) {
    for (char& c : s) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    return s;
}

std::string msText(const std::optional<std::uint64_t>& ms) { return ms ? std::to_string(*ms) : std::string(); }

bool readMs(std::string_view s, std::uint64_t* out) {
    const auto r = std::from_chars(s.data(), s.data() + s.size(), *out);
    return r.ec == std::errc() && r.ptr == s.data() + s.size() && !s.empty();
}

std::string baseName(const std::string& p) {
    const auto at = p.find_last_of('/');
    return at == std::string::npos ? p : p.substr(at + 1);
}

std::string dirName(const std::string& p) {
    const auto at = p.find_last_of('/');
    return at == std::string::npos || at == 0 ? std::string("/") : p.substr(0, at);
}

// A link's target as a path: absolute as it is, else beside the link.
std::string resolved(const Link& l) {
    if (!l.target.empty() && l.target[0] == '/') return l.target;
    return dirName(l.path) + "/" + l.target;
}

} // namespace

bool Updater::named() const { return std::find(install.begin(), install.end(), "{version}") != install.end(); }

const std::vector<Updater>& updaters() {
    // Each read from the installed program's own help and strings and its vendor's instructions, without running
    // anything that contacts a vendor (docs/harness-updates.md, "How each harness updates"); none has been run here.
    static const std::vector<Updater> table = {
        // Claude Code's native install: ~/.local/bin/claude links to ~/.local/share/claude/versions/<version>, the
        // versions before kept beside it. `claude install <version>` installs a named one; the newest is the text of
        // the release server's `latest`, which `claude update` itself reads. Beside: a new versions/ file, the link
        // switched.
        {"claude", "claude",
         {"/usr/bin/curl", "-fsS", "--max-time", "30", "https://downloads.claude.ai/claude-code-releases/latest"}, "",
         {"{program}", "install", "{version}"}, "", "`claude update`", true},
        // Codex's standalone install: ~/.local/bin/codex through ~/.codex/packages/standalone/current, which links to
        // releases/<version>-<target>. `codex update` installs the newest (it runs the vendor's install script); the
        // newest is the tag of the latest GitHub release, which Codex's own update notice reads. Beside: a new releases/
        // directory, `current` switched (its install script). A Codex nexus holds in its own folder is updated as nexus
        // placed it instead (ownCopy).
        {"codex", "codex",
         {"/usr/bin/curl", "-fsS", "--max-time", "30", "https://api.github.com/repos/openai/codex/releases/latest"},
         "\"tag_name\"", {"{program}", "update"}, "", "`codex update`", true},
        // Grok: ~/.grok/bin/grok links to ~/.grok/downloads/grok-<version>-<target>; `grok update` installs the newest
        // (its README). Its own check is not used: it was not confirmed from its help. Beside: a new downloads/ file,
        // the link switched.
        {"grok", "grok", {}, "", {"{program}", "update"}, "", "`grok update`", true},
        // Antigravity: one file, replaced in place by `agy update` (its changelog); nexus keeps a copy to go back to.
        {"antigravity", "agy", {}, "", {"{program}", "update"}, "", "`agy update`"},
        // Muse: no update command is known (nothing in its program or this repository names one).
        {"muse", "muse", {}, "", {}, "",
         "no update command is known for Muse: update it the way it was installed; `nexus-server harnesses` then shows "
         "the new version"},
    };
    return table;
}

std::string versionIn(std::string_view text, std::string_view after) {
    std::size_t at = 0;
    if (!after.empty()) {
        at = text.find(after);
        if (at == std::string_view::npos) return {};
        at += after.size();
    }
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    for (; at < text.size(); ++at) {
        if (!digit(text[at]) || (at > 0 && (digit(text[at - 1]) || text[at - 1] == '.'))) continue;
        std::size_t i = at;
        int parts = 0;
        while (true) {
            const std::size_t start = i;
            while (i < text.size() && digit(text[i])) ++i;
            if (i == start) break;
            ++parts;
            if (parts == 3 || i >= text.size() || text[i] != '.') break;
            ++i;
        }
        if (parts == 3 && (i >= text.size() || !(digit(text[i]) || text[i] == '.'))) {
            return std::string(text.substr(at, i - at));
        }
    }
    return {};
}

int compareVersions(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return a.empty() == b.empty() ? 0 : (a.empty() ? -1 : 1);
    std::istringstream x(a), y(b);
    for (int i = 0; i < 3; ++i) {
        long p = 0, q = 0;
        char dot = 0;
        x >> p;
        y >> q;
        if (p != q) return p < q ? -1 : 1;
        x >> dot;
        y >> dot;
    }
    return 0;
}

std::string_view phaseName(Phase p) {
    switch (p) {
        case Phase::Idle: return "idle";
        case Phase::Checking: return "checking";
        case Phase::Waiting: return "waiting";
        case Phase::Updating: return "updating";
    }
    return "idle";
}

Engine::Engine(std::vector<Updater> table) : table_(std::move(table)) {}

const Updater* Engine::updater(const std::string& harness) const {
    for (const Updater& u : table_) {
        if (u.harness == harness) return &u;
    }
    return nullptr;
}

store::Status requestRefresh(store::Fs& fs, const std::string& dir, std::string& generation) {
    auto status = fs.make_dir(dir);
    if (!status.is_ok()) return status;
    const std::string path = dir + "/refresh-generation";
    store::Bytes previous;
    status = fs.read(path, 0, 32, previous);
    std::uint64_t serial = 0;
    if (status.is_ok()) {
        if (previous.empty() || previous.back() != '\n') return store::Status::failed("invalid refresh generation");
        previous.pop_back();
        if (!readMs(std::string(previous.begin(), previous.end()), &serial) ||
            serial == std::numeric_limits<std::uint64_t>::max())
            return store::Status::failed("invalid refresh generation");
    } else if (status.code() != store::Status::Code::NotFound) return status;
    const std::string next = std::to_string(serial + 1);
    const std::string tmp = path + ".new";
    status = fs.remove(tmp);  // unfinished write from a previous process
    if (!status.is_ok() && status.code() != store::Status::Code::NotFound) return status;
    const std::string text = next + "\n";
    status = fs.write_new(tmp, store::Bytes(text.begin(), text.end()));
    if (status.is_ok()) status = fs.rename(tmp, path);
    if (status.is_ok()) {
        generation = next;
        status = fs.sync_dir(dir);
    }
    return status;
}

Book* Engine::book(const std::string& harness) {
    const auto it = books_.find(harness);
    return it == books_.end() ? nullptr : &it->second;
}

void Engine::use(const std::string& harness, const std::string& program) {
    Book& b = books_[harness];
    if (b.phase == Phase::Idle && b.program != program) {
        // Another program is another install: what was read of the one before says nothing of it.
        if (!b.program.empty()) b.installed.clear();
        b.program = program;
        b.read = false;
    }
}

bool Engine::installable(const Book& b, const Updater& u, const std::string& v) const {
    return !v.empty() && compareVersions(v, b.installed) > 0 && !b.refused.contains(v) &&
           (u.ceiling.empty() || compareVersions(v, u.ceiling) <= 0);
}

// HarnessUpdate.tla Check, Look, Begin; one step of the book a call.
std::optional<Step> Engine::next(const std::string& harness, std::uint64_t now, const Policy& policy, bool quiet, bool requested) {
    Book* b = book(harness);
    const Updater* u = updater(harness);
    if (b == nullptr || u == nullptr || b->program.empty()) return std::nullopt;
    if (b->phase == Phase::Checking || b->phase == Phase::Updating) return std::nullopt;
    if (b->interrupted) {
        // Read back in the middle of an update (a stop or a crash): back to the version before, at a safe moment.
        if (!quiet) return std::nullopt;
        b->phase = Phase::Updating;
        return Step{StepKind::Recover, b->from};
    }
    if (b->phase == Phase::Idle && b->installed.empty() && !b->read) {
        // First its version, read from the program (no vendor is asked): every step after is judged against it.
        b->read = true;
        return Step{StepKind::Look, {}};
    }
    if (policy.pins.contains(harness)) return std::nullopt;   // PinHolds
    if (b->phase == Phase::Waiting) {
        if (!quiet) return std::nullopt;   // NeverCut
        b->phase = Phase::Updating;
        b->from = b->installed;
        return Step{StepKind::Update, b->target};
    }
    const bool timer = requested || (policy.everyMs > 0 && (!b->lastCheck || now >= *b->lastCheck + policy.everyMs));
    const bool old = b->tooOld && b->tooOldSeen != b->installed;
    const bool held = !b->held.empty() && b->held == b->installed;
    if (!u->automatic() || held || (!u->canCheck() && !u->ceiling.empty())) {
        // Updated by hand only (no updater, held after a refusal, or a ceiling it could not keep under): its version
        // is read on the timer, nothing more (Look).
        if (!timer) return std::nullopt;
        b->lastCheck = now;
        return Step{StepKind::Look, {}};
    }
    if (!timer && !old) return std::nullopt;   // NotEarly
    if (timer || !old) b->lastCheck = now;
    if (old) b->tooOldSeen = b->installed;
    b->tooOld = false;
    if (u->canCheck()) {
        b->phase = Phase::Checking;
        return Step{StepKind::Check, {}};
    }
    // Its updater is its check: it waits for a safe moment to run.
    b->phase = Phase::Waiting;
    b->target.clear();
    return std::nullopt;
}

void Engine::refusedStart(const std::string& harness) {
    if (Book* b = book(harness)) b->tooOld = true;
}

// HarnessUpdate.tla Checked (and a Look's answer).
std::string Engine::checked(const std::string& harness, std::uint64_t now, const CheckResult& r) {
    Book* b = book(harness);
    if (b == nullptr) return {};
    (void)now;
    if (!r.installed.empty()) {
        b->installed = r.installed;
        if (!b->held.empty() && b->held != b->installed) b->held.clear();   // another version: its own hands lifted it
    }
    const std::string at = b->installed.empty() ? std::string("its version could not be read") : b->installed;
    if (b->phase != Phase::Checking) {
        b->checkLine = r.ok ? "version " + at : "its version could not be read: " + r.why;
        return "harness " + harness + ": looked: " + b->checkLine;
    }
    const Updater* u = updater(harness);
    b->target.clear();
    b->phase = Phase::Idle;
    if (!r.ok) {
        b->checkLine = "the check failed: " + r.why;
    } else if (u != nullptr && installable(*b, *u, r.latest)) {
        b->phase = Phase::Waiting;
        b->target = r.latest;
        b->checkLine = r.latest + " is newer than " + at + (u->beside ? "; it is installed beside the version the AIs "
                       "on " + harness + " run, which their running turns keep" : "; it is installed when no AI on " +
                       harness + " works");
    } else if (b->refused.contains(r.latest)) {
        b->checkLine = "the newest, " + r.latest + ", was refused before; staying on " + at;
    } else if (u != nullptr && !u->ceiling.empty() && compareVersions(r.latest, u->ceiling) > 0) {
        b->checkLine = "the newest, " + r.latest + ", is past " + u->ceiling + ", the newest its driver works with; "
                       "staying on " + at;
    } else {
        b->checkLine = "up to date at " + at + (r.latest.empty() ? std::string() : " (the newest is " + r.latest + ")");
    }
    return "harness " + harness + ": checked: " + b->checkLine;
}

// HarnessUpdate.tla Install, Canary: the step's end.
std::string Engine::updated(const std::string& harness, std::uint64_t now, const Result& r) {
    Book* b = book(harness);
    if (b == nullptr) return {};
    const Updater* u = updater(harness);
    const bool recovering = b->interrupted;
    b->phase = Phase::Idle;
    b->target.clear();
    b->interrupted = false;
    b->from.clear();
    std::string line;
    switch (r.end) {
        case Result::End::Nothing:
            if (!r.from.empty()) b->installed = r.from;
            line = recovering ? "after a stop in the middle of an update, " + r.from + " was installed as before"
                              : "nothing newer was installed; staying on " + r.from;
            break;
        case Result::End::Kept:
            b->installed = r.to;
            line = "updated from " + r.from + " to " + r.to;
            break;
        case Result::End::RolledBack:
            b->installed = r.backFailed ? r.to : r.from;
            if (!recovering && r.to != kNoVersion) {
                b->refused.insert(r.to);                                        // BrokenOnce
                if (u != nullptr && !u->canCheck() && !r.backFailed) b->held = r.from;
            }
            line = recovering ? "after a stop in the middle of an update, went back from " + r.to + " to " + r.from
                              : "refused " + r.to + " and went back to " + r.from + ": " + r.why;
            if (r.backFailed) {
                line = "refused " + r.to + " but could not go back to " + r.from + ": " + r.why + "; update " +
                       harness + " by hand (" + (u != nullptr ? u->manual : std::string("its own updater")) + ")";
            }
            break;
        case Result::End::Failed:
            if (!r.from.empty()) b->installed = r.from;
            line = "the update failed, nothing changed: " + r.why;
            break;
    }
    b->updateLine = line;
    b->updatedAt = now;
    return "harness " + harness + ": " + line;
}

std::string Engine::text() const {
    std::string out = std::string(kFileHeader) + "\n";
    for (const auto& [name, b] : books_) {
        out += "harness " + oneLine(name) + "\n";
        out += "program " + oneLine(b.program) + "\n";
        if (!b.installed.empty()) out += "installed " + b.installed + "\n";
        if (!b.refreshGeneration.empty()) out += "refresh " + b.refreshGeneration + "\n";
        if (b.lastCheck) out += "checked " + std::to_string(*b.lastCheck) + "\n";
        for (const std::string& v : b.refused) out += "refused " + v + "\n";
        if (!b.held.empty()) out += "held " + b.held + "\n";
        if (!b.tooOldSeen.empty()) out += "too-old " + b.tooOldSeen + "\n";
        if (b.phase == Phase::Updating || b.interrupted) out += "updating " + b.from + "\n";
        if (!b.checkLine.empty()) out += "check-line " + oneLine(b.checkLine) + "\n";
        if (!b.updateLine.empty()) out += "update-line " + oneLine(b.updateLine) + "\n";
        if (b.updatedAt) out += "updated " + std::to_string(*b.updatedAt) + "\n";
    }
    return out + "end\n";
}

bool Engine::read(const std::string& text, std::string* why) {
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line) || line != kFileHeader) {
        *why = "its first line is not `" + std::string(kFileHeader) + "`";
        return false;
    }
    std::map<std::string, Book> books;
    Book* b = nullptr;
    bool ended = false;
    while (std::getline(in, line)) {
        if (line == "end") {
            ended = true;
            break;
        }
        const auto space = line.find(' ');
        const std::string key = line.substr(0, space);
        const std::string value = space == std::string::npos ? std::string() : line.substr(space + 1);
        if (key == "harness") {
            b = &books[value];
            continue;
        }
        if (b == nullptr) {
            *why = "a line before the first harness: " + line;
            return false;
        }
        std::uint64_t ms = 0;
        if (key == "program") b->program = value;
        else if (key == "refresh" && readMs(value, &ms)) b->refreshGeneration = value;
        else if (key == "installed") b->installed = value;
        else if (key == "checked" && readMs(value, &ms)) b->lastCheck = ms;
        else if (key == "refused") b->refused.insert(value);
        else if (key == "held") b->held = value;
        else if (key == "too-old") b->tooOldSeen = value;
        else if (key == "updating") { b->from = value; b->interrupted = true; }
        else if (key == "check-line") b->checkLine = value;
        else if (key == "update-line") b->updateLine = value;
        else if (key == "updated" && readMs(value, &ms)) b->updatedAt = ms;
        // A key a later version writes is skipped: what this one does not know it does not use.
    }
    if (!ended) {
        *why = "it ends before its `end` line";
        return false;
    }
    books_ = std::move(books);
    return true;
}

std::vector<std::string> Engine::rows(const Policy& policy) const {
    std::vector<std::string> out;
    for (const auto& [name, b] : books_) {
        const Updater* u = updater(name);
        std::string state;
        if (const auto pin = policy.pins.find(name); pin != policy.pins.end()) {
            state = "pinned to " + pin->second + " by the policy; never updated";
        } else if (u == nullptr || !u->automatic()) {
            state = "reports its version; update by hand";
        } else if (!b.held.empty() && b.held == b.installed) {
            state = "held on " + b.held + " after a refusal; update by hand";
        } else if (policy.everyMs == 0) {
            state = "automatic updates off in the policy";
        } else if (b.interrupted) {
            state = "going back to " + b.from + " after a stop in the middle of an update";
        } else {
            state = std::string(phaseName(b.phase));
            if (b.phase == Phase::Waiting && !b.target.empty()) state += " to install " + b.target;
        }
        const std::string row = oneLine(name) + "\t" + oneLine(b.program) + "\t" + oneLine(b.installed) + "\t" +
                                oneLine(state) + "\t" + msText(b.lastCheck) + "\t" + oneLine(b.checkLine) + "\t" +
                                oneLine(b.updateLine) + "\t" + msText(b.updatedAt) + "\t" +
                                oneLine(u != nullptr ? u->manual : std::string());
        out.push_back(row);
    }
    return out;
}

std::string installedVersion(const std::string& program, Ports& ports, std::string* why) {
    const std::vector<std::string> argv = {program, "--version"};
    const CommandResult r = runArgv(ports, argv, kVersionSeconds);
    if (!ok(r)) {
        *why = ended(argv, r, kVersionSeconds);
        return {};
    }
    const std::string v = versionIn(r.out);
    if (v.empty()) *why = "`" + program + " --version` printed no version";
    return v;
}

CheckResult look(const std::string& program, Ports& ports) {
    CheckResult r;
    r.installed = installedVersion(program, ports, &r.why);
    r.ok = !r.installed.empty();
    return r;
}

CheckResult check(const Updater& u, const std::string& program, Ports& ports) {
    CheckResult r = look(program, ports);
    if (!r.ok) return r;
    const std::vector<std::string> argv = filled(u.check, program, {});
    const CommandResult c = runArgv(ports, argv, kCheckSeconds);
    if (!ok(c)) {
        r.ok = false;
        r.why = ended(argv, c, kCheckSeconds);
        return r;
    }
    r.latest = versionIn(c.out, u.checkAfter);
    if (r.latest.empty()) {
        r.ok = false;
        r.why = "the check printed no version";
    }
    return r;
}

namespace {

// What a step keeps to go back to: the file or directory the last link of the program's chain names, or, with no
// link, the program's own file.
std::string keptUnit(const std::string& program, const std::vector<Link>& chain) {
    return chain.empty() ? program : resolved(chain.back());
}

// The AIs that were ready before and are not after (an AI the second check does not list is not ready).
std::vector<Ready> lost(const std::vector<Ready>& before, const std::vector<Ready>& after) {
    std::vector<Ready> out;
    for (const Ready& b : before) {
        if (!b.ready) continue;
        const auto a = std::find_if(after.begin(), after.end(), [&](const Ready& x) { return x.ai == b.ai; });
        if (a == after.end()) out.push_back(Ready{b.ai, false, "its check did not report it"});
        else if (!a->ready) out.push_back(*a);
    }
    return out;
}

// Back to the version before: the kept copy put back where it was if it is gone, then each link of the chain that
// names something else flipped back, innermost first; with no link, the kept copy put back over the program. False
// with why.
bool goBack(const std::string& program, const std::vector<Link>& chain, const std::string& unit,
            const std::string& kept, Ports& ports, std::string* why) {
    if (chain.empty()) return ports.restore(kept, program, why);
    if (!ports.exists(unit) && !ports.restore(kept, unit, why)) return false;
    const std::vector<Link> now = ports.chain(program);
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        const bool same = std::any_of(now.begin(), now.end(), [&](const Link& l) { return l == *it; });
        if (!same && !ports.relink(it->path, it->target, why)) return false;
    }
    return true;
}

} // namespace

Result update(const Updater& u, const std::string& program, const std::string& target, const std::string& keepDir,
              const std::set<std::string>& refused, Ports& ports) {
    Result r;
    std::string why;
    r.from = installedVersion(program, ports, &why);
    if (r.from.empty()) {
        r.end = Result::End::Failed;
        r.why = why;
        return r;
    }
    const std::vector<Link> chain = ports.chain(program);
    const std::string unit = keptUnit(program, chain);
    // nexus's own fetcher switches the link that names the program's file (or makes the program one): a chain that
    // ends elsewhere (a directory's link) is not one it placed.
    if (u.places && !chain.empty() && resolved(chain.back()) != ports.real(program)) {
        r.end = Result::End::Failed;
        r.why = "the last link of " + program + " does not name its file, so the version fetched could not be switched "
                "to; nothing was installed";
        return r;
    }
    std::vector<Ready> before;
    if (!ports.canary(u.harness, &before, &why)) {
        r.end = Result::End::Failed;
        r.why = "the AIs on " + u.harness + " could not be checked before the update: " + why;
        return r;
    }
    std::string kept;
    if (!ports.keep(unit, keepDir + "/" + r.from, baseName(unit), &kept, &why)) {
        r.end = Result::End::Failed;
        r.why = "no copy of " + r.from + " could be kept to go back to, so nothing was installed: " + why;
        return r;
    }
    const std::vector<std::string> argv = filled(u.install, program, target);
    const CommandResult installed = runArgv(ports, argv, kInstallSeconds);
    if (u.places && ok(installed)) {
        // The fetcher's last line: the new version's file, placed beside the one before; the program's link switched to
        // it in one rename (a program that was a file becomes a link; the file is kept above, and its hold runs on).
        std::string placed = installed.out;
        while (!placed.empty() && (placed.back() == '\n' || placed.back() == '\r' || placed.back() == ' '))
            placed.pop_back();
        placed = placed.substr(placed.find_last_of('\n') == std::string::npos ? 0 : placed.find_last_of('\n') + 1);
        if (placed.empty() || placed[0] != '/') {
            r.end = Result::End::Failed;
            r.why = "`" + argv.front() + "` named no file it placed; nothing was switched";
            ports.prune(keepDir, r.from);
            return r;
        }
        if (!ports.relink(chain.empty() ? program : chain.back().path, placed, &why)) {
            r.end = Result::End::Failed;
            r.why = "the version fetched to " + placed + " could not be switched to: " + why;
            ports.prune(keepDir, r.from);
            return r;
        }
    }
    std::string after = installedVersion(program, ports, &why);
    if (after.empty() || after == r.from) {
        r.end = ok(installed) ? Result::End::Nothing : Result::End::Failed;
        r.why = ok(installed) ? std::string() : ended(argv, installed, kInstallSeconds);
        if (after.empty()) {
            // The program does not answer: whatever the updater left, the version before goes back.
            r.to = kNoVersion;
            r.end = Result::End::RolledBack;
            r.why = "after `" + argv.front() + "`, " + program + " answers no version: " + why;
        } else {
            ports.prune(keepDir, r.from);
            return r;
        }
    } else {
        r.to = after;
        std::vector<Ready> now;
        if (refused.contains(after)) {
            r.end = Result::End::RolledBack;
            r.why = after + " was refused before";
        } else if (!u.ceiling.empty() && compareVersions(after, u.ceiling) > 0) {
            r.end = Result::End::RolledBack;
            r.why = after + " is past " + u.ceiling + ", the newest " + u.harness + "'s driver works with";
        } else if (!ports.canary(u.harness, &now, &why)) {
            r.end = Result::End::RolledBack;
            r.why = "the AIs on " + u.harness + " could not be checked on " + after + ": " + why;
        } else if (const std::vector<Ready> gone = lost(before, now); !gone.empty()) {
            r.end = Result::End::RolledBack;
            r.why = gone.front().ai + " was ready on " + r.from + " and is not on " + after + ": " + gone.front().reason;
        } else {
            r.end = Result::End::Kept;
            ports.prune(keepDir, r.from);
            return r;
        }
    }
    // Back to the version before (NoBreakerKept).
    std::string backWhy;
    if (!goBack(program, chain, unit, kept, ports, &backWhy)) {
        r.backFailed = true;
        r.why += "; going back failed: " + backWhy;
        return r;
    }
    const std::string back = installedVersion(program, ports, &backWhy);
    if (back != r.from) {
        r.backFailed = true;
        r.why += "; after going back " + program + " is " + (back.empty() ? "unreadable: " + backWhy : back);
    }
    return r;
}

Result recover(const Updater& u, const std::string& program, const std::string& from, const std::string& keepDir,
               Ports& ports) {
    (void)u;
    Result r;
    r.from = from;
    std::string why;
    const std::string now = installedVersion(program, ports, &why);
    if (now == from && !from.empty()) {
        r.end = Result::End::Nothing;
        return r;
    }
    r.to = now.empty() ? std::string(kNoVersion) : now;
    r.end = Result::End::RolledBack;
    const std::vector<std::string> keptHere = from.empty() ? std::vector<std::string>{} : ports.entries(keepDir + "/" + from);
    const std::string kept = keptHere.empty() ? std::string() : keepDir + "/" + from + "/" + keptHere.front();
    if (kept.empty()) {
        r.backFailed = true;
        r.why = "no copy of " + (from.empty() ? std::string("the version before") : from) + " was kept";
        return r;
    }
    // The chain as it is now names the new version; the kept copy goes back where the last link names, or over the
    // program. A step stopped before its install changed nothing, and was caught above.
    const std::vector<Link> chain = ports.chain(program);
    std::string backWhy;
    bool back = false;
    if (chain.empty()) {
        back = ports.restore(kept, program, &backWhy);
    } else {
        const std::string unit = dirName(resolved(chain.back())) + "/" + baseName(kept);
        back = (ports.exists(unit) || ports.restore(kept, unit, &backWhy)) &&
               ports.relink(chain.back().path, unit, &backWhy);
    }
    if (!back || installedVersion(program, ports, &why) != from) {
        r.backFailed = true;
        r.why = backWhy.empty() ? "after going back the version is not " + from : backWhy;
    }
    return r;
}

bool besideInstall(const Updater& u, const std::vector<Link>& chain) {
    return u.automatic() && (u.places || (u.beside && !chain.empty()));
}

Updater ownCopy(const Updater& u, const std::string& real, const std::string& serverDir) {
    const std::string binaries = serverDir + "/harness-binaries";
    if (u.harness != "codex" || serverDir.empty() || serverDir[0] != '/' || !real.starts_with(binaries + "/")) return u;
    Updater own = u;
    own.install = {serverDir + "/venv/bin/python", "-I", "-m", "nexus_rpc.harness_fetch", "codex", binaries,
                   "{version}"};
    own.places = true;
    own.beside = true;
    own.manual = "nexus fetches Codex for this machine into " + binaries + " and switches its link; by hand: `" +
                 serverDir + "/venv/bin/python -I -m nexus_rpc.harness_fetch codex " + binaries + "`, then point " +
                 "the drivers' codex at the path it prints";
    return own;
}

std::string programOf(const std::string& harness, const std::map<std::string, std::vector<std::string>>& drivers,
                      const std::map<std::string, std::vector<std::string>>& primaryDrivers,
                      const std::string& configClaude, const std::function<std::string(const std::string&)>& which) {
    for (const auto* table : {&drivers, &primaryDrivers}) {
        const auto line = table->find(harness);
        if (line == table->end()) continue;
        const std::vector<std::string>& w = line->second;
        for (std::size_t i = 0; i + 1 < w.size(); ++i) {
            if ((w[i] == "--claude" || w[i] == "--binary") && !w[i + 1].empty() && w[i + 1][0] == '/') return w[i + 1];
        }
    }
    if (harness == "claude" && !configClaude.empty()) return configClaude;
    for (const Updater& u : updaters()) {
        if (u.harness == harness) return which(u.program);
    }
    return {};
}

bool pinHolds(const std::string& harness, const std::string& program,
              const std::map<std::string, std::vector<std::string>>& drivers,
              const std::map<std::string, std::vector<std::string>>& primaryDrivers) {
    bool any = false;
    for (const auto* table : {&drivers, &primaryDrivers}) {
        const auto line = table->find(harness);
        if (line == table->end()) continue;
        any = true;
        const std::vector<std::string>& w = line->second;
        if (std::find(w.begin(), w.end(), program) != w.end()) continue;
        // A Claude line that names no --claude at all (a drivers file from before setup wrote it) finds its own claude;
        // Drivers::resolve names the pinned file for it at each start, so it is held as a line that names it. A line
        // that names another --claude is not.
        if (harness == "claude" && std::find(w.begin(), w.end(), "--claude") == w.end()) continue;
        return false;
    }
    return any && !program.empty();
}

bool saysTooOld(std::string_view reason) { return reason.find(", older than ") != std::string_view::npos; }

} // namespace nexus::server::harness
