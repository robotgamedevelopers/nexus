// Keeping each vendor's command-line program up to date: the book and the steps (vendor_update.h;
// models/VendorUpdate.tla). Ported from v1.0.80's src/server/harness_update.cpp, with its English moved to
// scripts/policy/vendor_updates.star (each line here is a Note), and a stop in the middle of a step kept pinned.

#include "vendor_update.h"

#include <algorithm>
#include <charconv>
#include <iterator>
#include <sstream>
#include <system_error>

namespace nexus::app::drivers::vendor_update {

namespace {

constexpr std::string_view kFileHeader = "nexus-harness-updates 1";
// What a step that left the program answering no version calls the version it tried (never a refused version).
constexpr std::string_view kNoVersion = "(no version)";

Note note(std::string kind, std::map<std::string, std::string> fields = {}) {
    Note n;
    n.kind = std::move(kind);
    n.fields = std::move(fields);
    return n;
}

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

std::string shown(const std::vector<std::string>& argv) {
    std::string s;
    for (const std::string& w : argv) s += (s.empty() ? "" : " ") + w;
    return s;
}

// How a program that ran ended, with the first line of what it said on its error output (else its output).
Note ended(const std::vector<std::string>& argv, const Run& r, int seconds) {
    Note n = note("command", {{"command", shown(argv)}});
    switch (r.end) {
        case Run::End::Exited: n.fields["end"] = "exited"; n.fields["code"] = std::to_string(r.code); break;
        case Run::End::Signaled: n.fields["end"] = "signaled"; n.fields["code"] = std::to_string(r.code); break;
        case Run::End::NotFound: n.fields["end"] = "not-found"; break;
        case Run::End::NotStarted: n.fields["end"] = "not-started"; break;
        case Run::End::TimedOut: n.fields["end"] = "timed-out"; n.fields["seconds"] = std::to_string(seconds); break;
    }
    std::string said = r.err.empty() ? r.out : r.err;
    said = said.substr(0, said.find('\n'));
    if (said.size() > 200) said.resize(200);   // v1.0.80's bound
    if (!said.empty()) n.fields["said"] = said;
    return n;
}

bool ok(const Run& r) { return r.end == Run::End::Exited && r.code == 0; }

std::string one_line(std::string s) {
    for (char& c : s) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    return s;
}

bool read_ms(std::string_view s, std::uint64_t* out) {
    if (s.empty()) return false;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), *out);
    return r.ec == std::errc() && r.ptr == s.data() + s.size();
}

std::string base_name(const std::string& p) {
    const auto at = p.find_last_of('/');
    return at == std::string::npos ? p : p.substr(at + 1);
}

std::string dir_name(const std::string& p) {
    const auto at = p.find_last_of('/');
    return at == std::string::npos || at == 0 ? std::string("/") : p.substr(0, at);
}

// A link's target as a path: absolute as it is, else beside the link.
std::string resolved(const Link& l) {
    if (!l.target.empty() && l.target[0] == '/') return l.target;
    return dir_name(l.path) + "/" + l.target;
}

bool starts_with(const std::string& s, std::string_view p) { return s.compare(0, p.size(), p) == 0; }

bool ends_with(const std::string& s, std::string_view p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

// A version and nothing else (a book's value is taken only as one).
bool is_version(const std::string& v) { return !v.empty() && version_in(v) == v; }

// An absolute path with no empty, `.` or `..` part.
bool clean_path(const std::string& p) {
    if (p.size() < 2 || p[0] != '/' || p.back() == '/') return false;
    std::size_t at = 1;
    while (at <= p.size()) {
        const std::size_t slash = p.find('/', at);
        const std::string part = p.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
        if (part.empty() || part == "." || part == "..") return false;
        if (slash == std::string::npos) break;
        at = slash + 1;
    }
    return true;
}

// An absolute path with its `.` and `..` parts taken out by their names (the way a link's target is read beside it);
// "" for a path that is not absolute.
std::string normal(const std::string& p) {
    if (p.empty() || p[0] != '/') return {};
    std::vector<std::string> parts;
    std::size_t at = 1;
    while (at <= p.size()) {
        const std::size_t slash = p.find('/', at);
        const std::string part = p.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
        if (part == "..") {
            if (!parts.empty()) parts.pop_back();
        } else if (!part.empty() && part != ".") {
            parts.push_back(part);
        }
        if (slash == std::string::npos) break;
        at = slash + 1;
    }
    std::string out;
    for (const std::string& part : parts) out += "/" + part;
    return out.empty() ? std::string("/") : out;
}

// A path a book's line can hold as it is: clean, with no tab or line break.
bool book_path(const std::string& p) {
    return clean_path(p) && p.find_first_of("\t\n\r") == std::string::npos;
}

// Each link met resolving `path` through `links` alone (each target absolute), as Ports::chain meets them, and the path
// it ends at: how a recorded chain is checked to be the chain of its program.
std::vector<Link> chain_through(const std::vector<Link>& links, const std::string& path, std::string* end) {
    std::vector<Link> out;
    std::string cur = path;
    for (std::size_t hop = 0; hop <= links.size(); ++hop) {
        bool met = false;
        for (std::size_t at = 1; at <= cur.size();) {
            const std::size_t slash = cur.find('/', at);
            const std::string prefix = cur.substr(0, slash);
            const auto l = std::find_if(links.begin(), links.end(), [&](const Link& x) { return x.path == prefix; });
            if (l != links.end()) {
                out.push_back(*l);
                cur = l->target + (slash == std::string::npos ? std::string() : cur.substr(slash));
                met = true;
                break;
            }
            if (slash == std::string::npos) break;
            at = slash + 1;
        }
        if (!met) break;
    }
    *end = cur;
    return out;
}

// A recorded chain and real file are the program's: every path a book can hold, and resolving the program through the
// chain's links alone meets exactly them and ends at the real file. Anything else is no record.
bool chain_is_programs(const std::string& program, const std::vector<Link>& chain, const std::string& real) {
    if (!book_path(program) || !book_path(real)) return false;
    for (const Link& l : chain) {
        if (!book_path(l.path) || !book_path(l.target)) return false;
    }
    std::string end;
    return chain_through(chain, program, &end) == chain && end == real;
}

// A chain read from the book is one its updater made: it passes through the updater's own directory under some home, its
// program and every link of it lie in that home, and all it names lies in that directory's own tree (its parent: Claude
// keeps versions/ and bundles/ side by side). The book's file is not trusted, and what it names is what starts run and
// what the way back links to, so a chain that only agrees with itself is not enough: it could name any file.
bool chain_is_updaters(const Updater& u, const std::string& program, const std::vector<Link>& chain,
                       const std::string& real) {
    if (!u.beside || u.beside_dir.size() < 2 || chain.empty()) return false;
    std::string home;
    bool found = false;
    for (const Link& l : chain) {
        for (const std::string* p : {&l.path, &l.target}) {
            const auto at = (*p + "/").find(u.beside_dir);
            if (found || at == std::string::npos) continue;
            home = p->substr(0, at);
            found = true;
        }
    }
    if (!found || !starts_with(program, home + "/")) return false;
    const std::string dir = home + u.beside_dir.substr(0, u.beside_dir.size() - 1);
    const std::string tree = dir.substr(0, dir.find_last_of('/') + 1);
    if (!starts_with(real, tree)) return false;
    return std::all_of(chain.begin(), chain.end(), [&](const Link& l) {
        return starts_with(l.path, home + "/") && starts_with(l.target, tree);
    });
}

// `path` is `dir`/<one name, never a temporary copy's>/... (a kept copy of version `from` under the keep directory).
bool kept_under(const std::string& path, const std::string& dir) {
    if (!clean_path(path) || !starts_with(path, dir + "/")) return false;
    const std::string rest = path.substr(dir.size() + 1);
    const std::string name = rest.substr(0, rest.find('/'));
    return !name.empty() && !ends_with(name, kKeepTemp);
}

// A note as one line of the book's text: its kind, then each field as key=value, tab-separated.
std::string note_text(const Note& n) {
    std::string out = one_line(n.kind);
    for (const auto& [k, v] : n.fields) out += "\t" + one_line(k) + "=" + one_line(v);
    return out;
}

Note note_of(const std::string& text) {
    Note n;
    std::size_t at = text.find('\t');
    n.kind = text.substr(0, at);
    while (at != std::string::npos) {
        const std::size_t start = at + 1;
        at = text.find('\t', start);
        const std::string item = text.substr(start, at == std::string::npos ? std::string::npos : at - start);
        const auto eq = item.find('=');
        if (eq != std::string::npos) n.fields[item.substr(0, eq)] = item.substr(eq + 1);
    }
    return n;
}

} // namespace

std::string Note::get(const std::string& key) const {
    const auto it = fields.find(key);
    return it == fields.end() ? std::string() : it->second;
}

Note& Note::with_why(const Note& why) {
    if (why.empty()) return *this;
    fields["why"] = why.kind;
    for (const auto& [k, v] : why.fields) fields["why." + k] = v;
    return *this;
}

Note Note::sub(const std::string& prefix) const {
    Note n;
    const auto it = fields.find(prefix);
    if (it == fields.end()) return n;
    n.kind = it->second;
    const std::string p = prefix + ".";
    for (const auto& [k, v] : fields) {
        if (starts_with(k, p)) n.fields[k.substr(p.size())] = v;
    }
    return n;
}

bool Updater::named() const {
    return places || std::find(install.begin(), install.end(), "{version}") != install.end();
}

const std::vector<Updater>& updaters() {
    // v1.0.80's table (src/server/harness_update.cpp updaters(), docs/harness-updates.md "How each harness updates"),
    // each read from the installed program's own help and its vendor's instructions.
    static const std::vector<Updater> table = {
        // Claude Code's native install: ~/.local/bin/claude links to ~/.local/share/claude/versions/<version>.
        // `claude install <version>` installs a named one; the newest is the text of the release server's `latest`.
        {"claude", "claude",
         {"/usr/bin/curl", "-fsS", "--max-time", "30", "https://downloads.claude.ai/claude-code-releases/latest"}, "",
         {"{program}", "install", "{version}"}, "", true, "", "/.local/share/claude/versions/"},
        // Codex's standalone install: `codex update` installs the newest; the newest is the latest GitHub release's tag.
        // `codex update` refuses any other install ("Could not detect the Codex installation method"): installed_by.
        {"codex", "codex",
         {"/usr/bin/curl", "-fsS", "--max-time", "30", "https://api.github.com/repos/openai/codex/releases/latest"},
         "\"tag_name\"", {"{program}", "update"}, "", true, "/.codex/packages/standalone/",
         "/.codex/packages/standalone/"},
        // Grok: ~/.grok/bin/grok links to ~/.grok/downloads/grok-<version>-<target>; `grok update` installs the newest;
        // its own check is not used (not confirmed from its help). What `grok update` does when it is already current
        // is not established: v1.0.80's docs/harness-updates.md (its table, Grok's line) names `update --check` only as
        // seen in its strings, and says no updater was ever run by nexus's tests or by hand; v1.0.80's
        // harness_update.cpp (update(), `after == r.from`) and this update() take an unchanged version as nothing done,
        // whatever it did. Beside running turns that is safe for each case but one: it leaves the file (nothing), or
        // writes a new one beside and switches the link (a newer version), or removes the one a turn runs (put back
        // from the copy before the canary); only rewriting that same file in place would reach a running turn, which
        // Linux refuses for a program running (ETXTBSY) and which an updater that downloads and renames never does.
        {"grok", "grok", {}, "", {"{program}", "update"}, "", true, "", "/.grok/downloads/"},
        // Antigravity: one file, replaced in place by `agy update`; a copy is kept to go back to.
        {"antigravity", "agy", {}, "", {"{program}", "update"}, "", false, "", ""},
        // Muse: no update command is known; its version is read, nothing more.
        {"muse", "muse", {}, "", {}, "", false, "", ""},
    };
    return table;
}

std::string version_in(std::string_view text, std::string_view after) {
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

int compare_versions(const std::string& a, const std::string& b) {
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

bool says_too_old(std::string_view reason) { return reason.find(", older than ") != std::string_view::npos; }

std::string_view phase_name(Phase p) {
    switch (p) {
        case Phase::Idle: return "idle";
        case Phase::Checking: return "checking";
        case Phase::Waiting: return "waiting";
        case Phase::Updating: return "updating";
    }
    return "idle";
}

std::string_view outcome_name(Outcome o) {
    switch (o) {
        case Outcome::None: return "none";
        case Outcome::Applied: return "applied";
        case Outcome::Back: return "back";
        case Outcome::Failed: return "failed";
        case Outcome::Same: return "same";
    }
    return "none";
}

std::string_view cycle_name(Cycle c) {
    switch (c) {
        case Cycle::Unknown: return "unknown";
        case Cycle::Checking: return "checking";
        case Cycle::Current: return "current";
        case Cycle::Available: return "available";
        case Cycle::Applying: return "applying";
        case Cycle::Applied: return "applied";
        case Cycle::Failed: return "failed";
    }
    return "unknown";
}

Engine::Engine(std::vector<Updater> table) : table_(std::move(table)) {}

const Updater* Engine::updater(const std::string& harness) const {
    for (const Updater& u : table_) {
        if (u.harness == harness) return &u;
    }
    return nullptr;
}

Book* Engine::book(const std::string& harness) {
    const auto it = books_.find(harness);
    return it == books_.end() ? nullptr : &it->second;
}

const Book* Engine::book(const std::string& harness) const {
    const auto it = books_.find(harness);
    return it == books_.end() ? nullptr : &it->second;
}

Note Engine::use(const std::string& harness, const std::string& program, bool linked, bool own) {
    Book& b = books_[harness];
    b.linked = linked;
    b.own = own;
    if (own) b.foreign.clear();   // nexus's own copy: nexus updates it
    if (b.interrupted) {
        // Read back in the middle of a step: only the program it was on goes back, and only to its own copy.
        const bool other = !b.program.empty() && b.program != program;
        const bool was = b.stranded;
        b.stranded = other;
        if (other && !was) {
            return note("stranded", {{"harness", harness}, {"from", b.from}, {"book_program", b.program},
                                     {"program", program}});
        }
        return {};
    }
    if (b.phase == Phase::Idle && b.program != program) {
        // Another program is another install: what was read of the one before says nothing of it.
        if (!b.program.empty()) b.installed.clear();
        b.program = program;
        b.read = false;
        b.foreign.clear();   // found of the program before: this one is judged afresh
    }
    return {};
}

void Engine::begin_step(const std::string& harness, const Kept& kept) {
    Book* b = book(harness);
    if (b == nullptr || b->phase != Phase::Updating || b->interrupted) return;
    b->kept_unit = kept.unit;
    b->kept_program = kept.program;
    b->kept_was = kept.was;
    // Only a chain that is the book's program's (kept_paths() records nothing else; read() takes nothing else).
    const bool ok = !kept.real.empty() && chain_is_programs(b->program, kept.chain, kept.real);
    b->before_chain = ok ? kept.chain : std::vector<Link>{};
    b->before_real = ok ? kept.real : std::string();
    const Updater* u = updater(harness);
    b->before_beside = ok && u != nullptr && through_own_dir(*u, b->before_chain);
}

bool Engine::installable(const Book& b, const Updater& u, const std::string& v) const {
    return !v.empty() && compare_versions(v, b.installed) > 0 && b.refused.count(v) == 0 &&
           (u.ceiling.empty() || compare_versions(v, u.ceiling) <= 0);
}

// VendorUpdate.tla FirstLook, Check, Look, Begin, ResumeBegin; one step of the book a call.
std::optional<Step> Engine::next(const std::string& harness, std::uint64_t now, const Policy& policy, bool quiet,
                                 bool requested) {
    Book* b = book(harness);
    const Updater* u = updater(harness);
    if (b == nullptr || u == nullptr || b->program.empty()) return std::nullopt;
    if (b->phase == Phase::Checking || b->phase == Phase::Updating) return std::nullopt;
    if (b->interrupted) {
        // Read back in the middle of a step (a stop or a crash): back to the version before, at a safe moment; never
        // for a program the book was not on (stranded: said by use()). One whose recorded chain passes through its
        // updater's own directory goes back while turns run too (ResumeBegin: Quiet \/ Beside): the way back only
        // switches links back, and puts back a version before that is gone, never a file a turn runs.
        if ((!quiet && !b->before_beside) || b->stranded) return std::nullopt;
        b->phase = Phase::Updating;
        return Step{StepKind::Recover, b->from};
    }
    if (b->phase == Phase::Idle && b->installed.empty() && !b->read) {
        // First its version, read from the program (no vendor is asked): every step after is judged against it.
        b->read = true;
        return Step{StepKind::Look, {}};
    }
    if (policy.pins.count(harness) != 0) return std::nullopt;   // PinHolds
    if (!b->foreign.empty() && b->foreign == b->installed) {
        // Its updater cannot update this install: its version is read on the timer, nothing more.
        const bool due = requested || (policy.every_ms > 0 && (!b->last_check || now >= *b->last_check + policy.every_ms));
        if (b->phase != Phase::Idle || !due) return std::nullopt;
        b->last_check = now;
        return Step{StepKind::Look, {}};
    }
    if (b->phase == Phase::Waiting) {
        // NeverCut: no running turn's file changes. One updated beside its old version, through the link its updater
        // switches, may begin while turns run; a program that is its own file waits; nexus's own copy, which its fetch
        // places in a new file before the program's name is switched to it, never waits (v1's besideInstall).
        if (!quiet && !(b->own || (u->beside && b->linked))) return std::nullopt;
        b->phase = Phase::Updating;
        b->from = b->installed;
        return Step{StepKind::Update, b->target};
    }
    const bool timer = requested || (policy.every_ms > 0 && (!b->last_check || now >= *b->last_check + policy.every_ms));
    const bool old = b->too_old && b->too_old_seen != b->installed;
    const bool held = !b->held.empty() && b->held == b->installed;
    if (!u->automatic() || held || (!u->can_check() && !u->ceiling.empty())) {
        // Updated by hand only (no updater, held after a refusal, or a ceiling it could not keep under): its version
        // is read on the timer, nothing more (Look).
        if (!timer) return std::nullopt;
        b->last_check = now;
        return Step{StepKind::Look, {}};
    }
    if (!timer && !old) return std::nullopt;   // NotEarly
    if (timer || !old) b->last_check = now;
    if (old) b->too_old_seen = b->installed;
    b->too_old = false;
    if (u->can_check()) {
        b->phase = Phase::Checking;
        return Step{StepKind::Check, {}};
    }
    // Its updater is its check: it waits for a safe moment to run.
    b->phase = Phase::Waiting;
    b->target.clear();
    return std::nullopt;
}

void Engine::refused_start(const std::string& harness) {
    if (Book* b = book(harness)) b->too_old = true;
}

// VendorUpdate.tla Checked (and a look's answer).
Note Engine::checked(const std::string& harness, std::uint64_t now, const CheckResult& r) {
    Book* b = book(harness);
    if (b == nullptr) return {};
    (void)now;
    if (!r.installed.empty()) {
        b->installed = r.installed;
        if (!b->held.empty() && b->held != b->installed) b->held.clear();   // another version: other hands lifted it
        if (!b->foreign.empty() && b->foreign != b->installed) b->foreign.clear();
    }
    if (b->phase != Phase::Checking) {
        b->check_note = r.ok ? note("looked", {{"version", b->installed}}) : note("look-failed").with_why(r.why);
        return b->check_note;
    }
    const Updater* u = updater(harness);
    b->target.clear();
    b->phase = Phase::Idle;
    b->outcome = Outcome::None;
    const std::map<std::string, std::string> at = {{"installed", b->installed}, {"latest", r.latest}};
    if (!r.ok) {
        b->check_note = note("check-failed").with_why(r.why);
    } else if (u != nullptr && installable(*b, *u, r.latest)) {
        b->phase = Phase::Waiting;
        b->target = r.latest;
        b->check_note = note("newer", at);
        b->check_note.fields["harness"] = harness;
        // Installed beside the version running turns use (Engine::next begins while they run), or when none works.
        b->check_note.fields["beside"] = u->beside && (b->linked || b->own) ? "yes" : "no";
    } else if (b->refused.count(r.latest) != 0) {
        b->check_note = note("stays-refused", at);
    } else if (u != nullptr && !u->ceiling.empty() && compare_versions(r.latest, u->ceiling) > 0) {
        b->check_note = note("stays-under-ceiling", at);
        b->check_note.fields["ceiling"] = u->ceiling;
    } else {
        b->check_note = note("up-to-date", at);
    }
    return b->check_note;
}

// VendorUpdate.tla Install, Canary, Recover: the step's end.
Note Engine::updated(const std::string& harness, std::uint64_t now, const Result& r) {
    Book* b = book(harness);
    if (b == nullptr) return {};
    const Updater* u = updater(harness);
    const bool recovering = b->interrupted;
    b->phase = Phase::Idle;
    b->target.clear();
    b->interrupted = false;
    b->stranded = false;
    b->from.clear();
    b->kept_unit.clear();
    b->kept_program.clear();
    b->before_chain.clear();
    b->before_real.clear();
    b->before_beside = false;
    b->kept_was.clear();
    Note line;
    const std::map<std::string, std::string> fromTo = {{"from", r.from}, {"to", r.to}};
    switch (r.end) {
        case Result::End::Nothing:
            if (!r.from.empty()) b->installed = r.from;
            b->outcome = Outcome::Same;
            line = note(recovering ? "recovered-same" : "same", {{"from", r.from}});
            break;
        case Result::End::Kept:
            b->installed = r.to;
            b->outcome = Outcome::Applied;
            line = note("updated", fromTo);
            break;
        case Result::End::RolledBack:
            b->installed = r.back_failed ? r.to : r.from;
            if (!recovering && r.to != kNoVersion) {
                b->refused.insert(r.to);                                        // BrokenOnce
                if (u != nullptr && !u->can_check() && !r.back_failed) b->held = r.from;
            }
            b->outcome = r.back_failed ? Outcome::Failed : Outcome::Back;
            line = note(recovering ? "recovered-back" : "refused", fromTo).with_why(r.why);
            if (r.back_failed) {
                line = note("back-failed", fromTo).with_why(r.why);
                line.fields["harness"] = harness;
                const Note back = r.back_why;
                if (!back.empty()) {
                    line.fields["back"] = back.kind;
                    for (const auto& [k, v] : back.fields) line.fields["back." + k] = v;
                }
            }
            break;
        case Result::End::Failed:
            if (!r.from.empty()) b->installed = r.from;
            if (r.why.kind == "foreign-install" && !r.from.empty()) b->foreign = r.from;
            b->outcome = Outcome::Failed;
            line = note("failed").with_why(r.why);
            break;
    }
    b->update_note = line;
    b->updated_at = now;
    return line;
}

Cycle Engine::cycle(const std::string& harness) const {
    const Book* b = book(harness);
    if (b == nullptr || b->installed.empty()) return Cycle::Unknown;
    if (b->phase == Phase::Checking) return Cycle::Checking;
    if (b->phase == Phase::Waiting) return Cycle::Available;
    if (b->stranded) return Cycle::Failed;
    if (b->phase == Phase::Updating || b->interrupted) return Cycle::Applying;
    if (b->outcome == Outcome::Applied) return Cycle::Applied;
    if (b->outcome == Outcome::Back || b->outcome == Outcome::Failed) return Cycle::Failed;
    return Cycle::Current;
}

std::string Engine::text() const {
    std::string out = std::string(kFileHeader) + "\n";
    for (const auto& [name, b] : books_) {
        out += "harness " + one_line(name) + "\n";
        out += "program " + one_line(b.program) + "\n";
        if (!b.installed.empty()) out += "installed " + one_line(b.installed) + "\n";
        if (b.last_check) out += "checked " + std::to_string(*b.last_check) + "\n";
        for (const std::string& v : b.refused) out += "refused " + one_line(v) + "\n";
        if (!b.held.empty()) out += "held " + one_line(b.held) + "\n";
        if (!b.too_old_seen.empty()) out += "too-old " + one_line(b.too_old_seen) + "\n";
        if (b.phase == Phase::Updating || b.interrupted) out += "updating " + one_line(b.from) + "\n";
        if (b.updated_at) out += "updated " + std::to_string(*b.updated_at) + "\n";
        // v2's keys (v1.0.80 skips them).
        if (!b.foreign.empty()) out += "foreign " + one_line(b.foreign) + "\n";
        if (!b.kept_unit.empty()) out += "kept-unit " + one_line(b.kept_unit) + "\n";
        if (!b.kept_program.empty()) out += "kept-program " + one_line(b.kept_program) + "\n";
        if (!b.before_real.empty()) {
            for (const Link& l : b.before_chain) out += "before-link " + l.path + "\t" + l.target + "\n";
            out += "before-real " + b.before_real + "\n";
        }
        if (!b.kept_was.empty()) out += "kept-was " + one_line(b.kept_was) + "\n";
        if (b.outcome != Outcome::None) out += "outcome " + std::string(outcome_name(b.outcome)) + "\n";
        if (!b.check_note.empty()) out += "check-note " + note_text(b.check_note) + "\n";
        if (!b.update_note.empty()) out += "update-note " + note_text(b.update_note) + "\n";
    }
    return out + "end\n";
}

bool Engine::read(const std::string& text, Note* why) {
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line) || line != kFileHeader) {
        *why = note("book-header", {{"header", std::string(kFileHeader)}});
        return false;
    }
    std::map<std::string, Book> books;
    std::map<std::string, bool> chain_bad;   // a book with a before-link line that does not read
    Book* b = nullptr;
    bool* bad = nullptr;
    bool ended_ok = false;
    while (std::getline(in, line)) {
        if (line == "end") {
            ended_ok = true;
            break;
        }
        const auto space = line.find(' ');
        const std::string key = line.substr(0, space);
        const std::string value = space == std::string::npos ? std::string() : line.substr(space + 1);
        if (key == "harness") {
            b = &books[value];
            bad = &chain_bad[value];
            continue;
        }
        if (b == nullptr) {
            *why = note("book-orphan-line", {{"line", line}});
            return false;
        }
        std::uint64_t ms = 0;
        // A version only when it is one; a path only when it is clean (the file is not trusted).
        const bool version = is_version(value);
        if (key == "program" && clean_path(value)) b->program = value;
        else if (key == "installed" && version) b->installed = value;
        else if (key == "checked" && read_ms(value, &ms)) b->last_check = ms;
        else if (key == "refused" && version) b->refused.insert(value);
        else if (key == "held" && version) b->held = value;
        else if (key == "too-old" && version) b->too_old_seen = value;
        else if (key == "updating" && version) { b->from = value; b->interrupted = true; }
        else if (key == "foreign" && version) b->foreign = value;
        else if (key == "kept-unit" && clean_path(value)) b->kept_unit = value;
        else if (key == "kept-program" && clean_path(value)) b->kept_program = value;
        else if (key == "before-link") {
            const auto tab = value.find('\t');
            const Link l{value.substr(0, tab), tab == std::string::npos ? std::string() : value.substr(tab + 1)};
            if (book_path(l.path) && book_path(l.target)) b->before_chain.push_back(l);
            else *bad = true;
        }
        else if (key == "before-real") {
            if (book_path(value)) b->before_real = value;
            else *bad = true;
        }
        else if (key == "kept-was" && clean_path(value)) b->kept_was = value;
        else if (key == "updated" && read_ms(value, &ms)) b->updated_at = ms;
        else if (key == "outcome") {
            for (Outcome o : {Outcome::Applied, Outcome::Back, Outcome::Failed, Outcome::Same}) {
                if (value == outcome_name(o)) b->outcome = o;
            }
        }
        else if (key == "check-note") b->check_note = note_of(value);
        else if (key == "update-note") b->update_note = note_of(value);
        // A key another version writes (v1.0.80's English check-line and update-line, v1's refresh) is skipped.
    }
    if (!ended_ok) {
        *why = note("book-unended");
        return false;
    }
    // A recorded chain is taken whole or not at all: every line of it read, it is the program's chain, and its updater
    // made it. Any other goes back as a v1.0.80 book does: the kept copy, to where the program's last link names now.
    for (auto& [name, book] : books) {
        const Updater* u = updater(name);
        if (u == nullptr || !chain_is_updaters(*u, book.program, book.before_chain, book.before_real) ||
            chain_bad[name] || !book.interrupted || book.before_real.empty() ||
            !chain_is_programs(book.program, book.before_chain, book.before_real)) {
            book.before_chain.clear();
            book.before_real.clear();
        }
        book.before_beside = !book.before_real.empty() && u != nullptr && through_own_dir(*u, book.before_chain);
    }
    // A harness the table does not know is left out.
    for (auto it = books.begin(); it != books.end();) it = updater(it->first) == nullptr ? books.erase(it) : std::next(it);
    books_ = std::move(books);
    return true;
}

std::vector<Row> Engine::rows(const Policy& policy) const {
    std::vector<Row> out;
    for (const auto& [name, b] : books_) {
        const Updater* u = updater(name);
        Row row;
        row.harness = name;
        row.program = b.program;
        row.installed = b.installed;
        row.cycle = cycle(name);
        if (const auto pin = policy.pins.find(name); pin != policy.pins.end()) {
            row.state = note("pinned", {{"version", pin->second}});
        } else if (u == nullptr || !u->automatic()) {
            row.state = note("by-hand");
        } else if (!b.held.empty() && b.held == b.installed) {
            row.state = note("held", {{"version", b.held}});
        } else if (!b.foreign.empty() && b.foreign == b.installed) {
            row.state = note("foreign", {{"harness", name}, {"version", b.foreign}, {"program", b.program}});
        } else if (policy.every_ms == 0) {
            row.state = note("off");
        } else if (b.stranded) {
            row.state = note("stranded", {{"harness", name}, {"from", b.from}, {"book_program", b.program}});
        } else if (b.interrupted) {
            row.state = note("going-back", {{"from", b.from}});
        } else {
            row.state = note("phase", {{"phase", std::string(phase_name(b.phase))}});
            if (b.phase == Phase::Waiting && !b.target.empty()) row.state.fields["target"] = b.target;
        }
        row.last_check = b.last_check;
        row.check_note = b.check_note;
        row.update_note = b.update_note;
        row.updated_at = b.updated_at;
        out.push_back(std::move(row));
    }
    return out;
}

// ---- the steps (they run programs: never on the engine's loop) ----

std::string installed_version(const std::string& program, Ports& ports, Note* why) {
    const std::vector<std::string> argv = {program, "--version"};
    const Run r = ports.run(argv, kVersionSeconds);
    if (!ok(r)) {
        *why = ended(argv, r, kVersionSeconds);
        return {};
    }
    const std::string v = version_in(r.out);
    if (v.empty()) *why = note("printed-no-version", {{"program", program}});
    return v;
}

CheckResult look(const std::string& program, Ports& ports) {
    CheckResult r;
    r.installed = installed_version(program, ports, &r.why);
    r.ok = !r.installed.empty();
    return r;
}

CheckResult check(const Updater& u, const std::string& program, Ports& ports) {
    CheckResult r = look(program, ports);
    if (!r.ok) return r;
    const std::vector<std::string> argv = filled(u.check, program, {});
    const Run c = ports.run(argv, kCheckSeconds);
    if (!ok(c)) {
        r.ok = false;
        r.why = ended(argv, c, kCheckSeconds);
        return r;
    }
    r.latest = version_in(c.out, u.check_after);
    if (r.latest.empty()) {
        r.ok = false;
        r.why = note("check-printed-no-version");
    }
    return r;
}

namespace {

// What a step keeps to go back to: the file or directory the last link of the program's chain names, or, with no
// link, the program's own file.
std::string kept_unit(const std::string& program, const std::vector<Link>& chain) {
    return chain.empty() ? program : resolved(chain.back());
}

// The AIs that were ready before and are not after (an AI the second check does not list is not ready).
std::vector<Note> lost(const std::vector<Ready>& before, const std::vector<Ready>& after) {
    std::vector<Note> out;
    for (const Ready& b : before) {
        if (!b.ready) continue;
        const auto a = std::find_if(after.begin(), after.end(), [&](const Ready& x) { return x.ai == b.ai; });
        if (a == after.end()) out.push_back(note("not-ready-after", {{"ai", b.ai}, {"missing", "yes"}}));
        else if (!a->ready) out.push_back(note("not-ready-after", {{"ai", a->ai}, {"reason", a->reason}}));
    }
    return out;
}

// Back to the version before: the kept copy put back where it was if it is gone, then each link of the chain that
// names something else flipped back, innermost first; with no link, the kept copy put back over the program.
bool go_back(const std::string& program, const std::vector<Link>& chain, const std::string& unit,
             const std::string& kept, Ports& ports, std::string* detail) {
    if (chain.empty()) return ports.restore(kept, program, detail);
    if (!ports.exists(unit) && !ports.restore(kept, unit, detail)) return false;
    const std::vector<Link> now = ports.chain(program);
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        const bool same = std::any_of(now.begin(), now.end(), [&](const Link& l) {
            return l.path == it->path && normal(resolved(l)) == normal(resolved(*it));
        });
        if (!same && !ports.relink(it->path, it->target, detail)) return false;
    }
    return true;
}

} // namespace

Result update(const Updater& u, const std::string& program, const std::string& target, const std::string& keep_dir,
              const std::set<std::string>& refused, Ports& ports, bool turns_running) {
    Result r;
    Note why;
    r.from = installed_version(program, ports, &why);
    if (r.from.empty()) {
        r.end = Result::End::Failed;
        r.why = why;
        return r;
    }
    const std::vector<Link> chain = ports.chain(program);
    if (u.places && !chain.empty() && resolved(chain.back()) != ports.real(program)) {
        // nexus's own fetch switches the link that names the program's file (or makes the program one): a chain that
        // ends elsewhere (a directory's link) is not one it placed.
        r.end = Result::End::Failed;
        r.why = note("places-not-file", {{"program", program}});
        return r;
    }
    if (!u.places && !u.installed_by.empty() &&
        std::none_of(chain.begin(), chain.end(), [&](const Link& l) {
            return l.path.find(u.installed_by) != std::string::npos ||
                   resolved(l).find(u.installed_by) != std::string::npos;
        })) {
        // Its updater cannot update this install (it refuses, and would every day): nothing runs.
        r.end = Result::End::Failed;
        r.why = note("foreign-install", {{"harness", u.harness}, {"program", program}});
        return r;
    }
    if (turns_running && !u.places && !through_own_dir(u, chain)) {
        // NeverCut, checked here as the authority (the book's `linked` is only its view): with turns running, only an
        // install beside the old version, through the link its updater switches, leaves their files as they are.
        r.end = Result::End::Failed;
        r.why = note("busy-not-beside", {{"harness", u.harness}, {"program", program}, {"dir", u.beside_dir}});
        return r;
    }
    const std::string unit = kept_unit(program, chain);
    std::vector<Ready> before;
    Note canary_why;
    if (!ports.canary(u.harness, &before, &canary_why)) {
        r.end = Result::End::Failed;
        r.why = note("canary-before", {{"harness", u.harness}}).with_why(canary_why);
        return r;
    }
    // An AI that was not ready before is no reason to go back after (lost()); so with none ready, the check after
    // could catch nothing, and nothing is installed. Unless each is refused only for a version too old, which the
    // update is for (Claude 2.1.353 was kept on 2026-12-21 through this gap).
    if (std::none_of(before.begin(), before.end(), [](const Ready& a) { return a.ready; })) {
        const bool tooOld = !before.empty() && std::all_of(before.begin(), before.end(), [](const Ready& a) {
            return says_too_old(a.reason);
        });
        if (!tooOld) {
            r.end = Result::End::Failed;
            r.why = note("none-ready", {{"harness", u.harness}});
            if (!before.empty()) {
                r.why.fields["ai"] = before.front().ai;
                r.why.fields["reason"] = before.front().reason;
            }
            return r;
        }
    }
    std::string kept, detail;
    if (!ports.keep(unit, keep_dir + "/" + r.from, base_name(unit), &kept, &detail)) {
        r.end = Result::End::Failed;
        r.why = note("no-keep", {{"version", r.from}, {"detail", detail}});
        return r;
    }
    std::vector<std::string> argv;
    Run installed;
    if (u.places) {
        // nexus's own fetch: the version placed in a file of its own beside the one before, then the program's last
        // link switched to it in one rename (a program that was a file becomes a link; that file is kept above, and a
        // turn running it keeps it). Nothing switched, nothing changed: the copy kept is let go.
        std::string placed;
        Note fetch_why;
        if (!ports.fetch) {
            r.end = Result::End::Failed;
            r.why = note("no-fetch", {{"harness", u.harness}});
            ports.prune(keep_dir, r.from);
            return r;
        }
        if (!ports.fetch(u.harness, target, &placed, &fetch_why)) {
            r.end = Result::End::Failed;
            r.why = note("fetch-failed", {{"harness", u.harness}, {"version", target}}).with_why(fetch_why);
            ports.prune(keep_dir, r.from);
            return r;
        }
        if (!clean_path(placed)) {
            r.end = Result::End::Failed;
            r.why = note("fetch-placed-nothing", {{"harness", u.harness}});
            ports.prune(keep_dir, r.from);
            return r;
        }
        std::string switch_detail;
        if (!ports.relink(chain.empty() ? program : chain.back().path, placed, &switch_detail)) {
            r.end = Result::End::Failed;
            r.why = note("switch-failed", {{"placed", placed}, {"detail", switch_detail}});
            ports.prune(keep_dir, r.from);
            return r;
        }
    } else {
        argv = filled(u.install, program, target);
        installed = ports.run(argv, kInstallSeconds);
    }
    // Running turns keep their files whatever the installer did (TurnsKeepTheirFile): a version before that it removed
    // goes back from the copy before anything else runs (whether `codex update` keeps earlier releases is not
    // established, and a running Codex uses its release's helpers). In place, the unit is the program's own file: no.
    std::string old_detail;
    const bool old_gone = !chain.empty() && !ports.exists(unit) && !ports.restore(kept, unit, &old_detail);
    const std::string after = installed_version(program, ports, &why);
    if (old_gone) {
        r.to = after.empty() ? std::string(kNoVersion) : after;
        r.end = Result::End::RolledBack;
        r.why = note("old-gone", {{"version", r.from}, {"detail", old_detail}});
    } else if (after.empty() || after == r.from) {
        r.end = ok(installed) ? Result::End::Nothing : Result::End::Failed;
        if (!ok(installed)) r.why = ended(argv, installed, kInstallSeconds);
        if (after.empty()) {
            // The program does not answer: whatever the updater left, the version before goes back (AlwaysAVersion).
            r.to = std::string(kNoVersion);
            r.end = Result::End::RolledBack;
            r.why = u.places ? note("no-answer-after-fetch", {{"program", program}}).with_why(why)
                             : note("no-answer-after", {{"command", argv.front()}, {"program", program}}).with_why(why);
        } else {
            ports.prune(keep_dir, r.from);
            return r;
        }
    } else {
        r.to = after;
        std::vector<Ready> now;
        Note after_why;
        if (refused.count(after) != 0) {
            r.end = Result::End::RolledBack;
            r.why = note("refused-before", {{"version", after}});
        } else if (!u.ceiling.empty() && compare_versions(after, u.ceiling) > 0) {
            r.end = Result::End::RolledBack;
            r.why = note("past-ceiling", {{"version", after}, {"ceiling", u.ceiling}, {"harness", u.harness}});
        } else if (!ports.canary(u.harness, &now, &after_why)) {
            r.end = Result::End::RolledBack;
            r.why = note("canary-after", {{"harness", u.harness}, {"version", after}}).with_why(after_why);
        } else if (const std::vector<Note> gone = lost(before, now); !gone.empty()) {
            r.end = Result::End::RolledBack;
            r.why = gone.front();
            r.why.fields["from"] = r.from;
            r.why.fields["to"] = after;
        } else {
            r.end = Result::End::Kept;
            ports.prune(keep_dir, r.from);
            return r;
        }
    }
    // Back to the version before (NoBreakerKept, AlwaysAVersion).
    std::string back_detail;
    if (!go_back(program, chain, unit, kept, ports, &back_detail)) {
        r.back_failed = true;
        r.back_why = note("back-detail", {{"detail", back_detail}});
        return r;
    }
    Note back_why;
    std::string back = installed_version(program, ports, &back_why);
    if (back != r.from && !chain.empty() && ports.restore(kept, unit, &back_detail)) {
        // The links are back and the version is not: the updater rewrote what they name (a program reached by a link
        // of another installer's, npm's or brew's): the copy goes back over it.
        back = installed_version(program, ports, &back_why);
    }
    if (back != r.from) {
        r.back_failed = true;
        r.back_why = back.empty() ? note("back-unreadable", {{"program", program}}).with_why(back_why)
                                  : note("back-is", {{"program", program}, {"version", back}});
    }
    return r;
}

bool through_own_dir(const Updater& u, const std::vector<Link>& chain) {
    if (!u.beside || u.beside_dir.empty()) return false;
    return std::any_of(chain.begin(), chain.end(), [&](const Link& l) {
        return l.path.find(u.beside_dir) != std::string::npos || resolved(l).find(u.beside_dir) != std::string::npos;
    });
}

Kept kept_paths(const std::string& program, const std::string& from, const std::string& keep_dir, Ports& ports) {
    Kept k;
    if (from.empty()) return k;
    const std::vector<Link> chain = ports.chain(program);
    const std::string unit = kept_unit(program, chain);
    const std::string real = ports.real(program);
    k.unit = keep_dir + "/" + from + "/" + base_name(unit);
    k.was = unit;
    if (real == unit) k.program = k.unit;
    else if (!real.empty() && starts_with(real, unit + "/")) k.program = k.unit + real.substr(unit.size());
    else k = Kept{};   // the program is not inside what would be kept: nothing to pin to
    // The chain as it is before the step, each target as an absolute path, and the real file: recorded only whole.
    std::vector<Link> before;
    for (const Link& l : chain) before.push_back(Link{l.path, normal(resolved(l))});
    if (chain_is_programs(program, before, real)) {
        k.chain = std::move(before);
        k.real = real;
    }
    return k;
}

std::string pin_for(const Book& b, const std::string& keep_dir, Ports& ports) {
    if (b.stranded || b.from.empty()) return {};
    // The file it ran before the step, in its place (a bundle's program in its bundle), while the updater leaves it:
    // one that installs beside, through its own directory, switches a link and leaves it. Any other program (its own
    // file, or behind another installer's link) may be rewritten in place: never that.
    if (b.before_beside && b.before_real != b.program && ports.exists(b.before_real))
        return b.before_real;
    if (b.kept_program.empty()) return {};
    const std::string dir = keep_dir + "/" + b.from;
    if (!kept_under(b.kept_program, dir) || !kept_under(b.kept_unit, dir)) return {};
    if (!starts_with(b.kept_program, b.kept_unit) ||
        (b.kept_program.size() > b.kept_unit.size() && b.kept_program[b.kept_unit.size()] != '/'))
        return {};
    return ports.exists(b.kept_program) ? b.kept_program : std::string();
}

Result recover(const std::string& program, const std::string& from, const std::string& kept_unit_path,
               const std::string& keep_dir, Ports& ports, const std::vector<Link>& before_chain,
               const std::string& before_real, const std::string& kept_was) {
    Result r;
    r.from = from;
    Note why;
    const std::string now = installed_version(program, ports, &why);
    if (now == from && !from.empty()) {
        r.end = Result::End::Nothing;
        return r;
    }
    r.to = now.empty() ? std::string(kNoVersion) : now;
    r.end = Result::End::RolledBack;
    // The copy the book names, when it is under keep_dir/from and whole; a v1.0.80 book names none: the one whole copy
    // there (a temporary name is never one).
    const std::string dir = keep_dir + "/" + from;
    std::string kept;
    if (!from.empty() && kept_under(kept_unit_path, dir) && ports.exists(kept_unit_path)) {
        kept = kept_unit_path;
    } else if (!from.empty() && kept_unit_path.empty()) {
        for (const std::string& name : ports.entries(dir)) {
            if (!name.empty() && name.find('/') == std::string::npos && !ends_with(name, kKeepTemp)) {
                kept = dir + "/" + name;
                break;
            }
        }
    }
    std::string detail;
    bool back = false;
    if (!before_real.empty()) {
        // The chain recorded at the step's start goes back as update() puts it back: the version before from the
        // copy where it is gone, then each link the updater switched flipped back (Claude on macOS switches the first
        // of two).
        const std::string unit = kept_unit(program, before_chain);
        if ((before_chain.empty() || !ports.exists(unit)) && kept.empty()) {
            r.back_failed = true;
            r.back_why = note("no-copy", {{"version", from}});
            return r;
        }
        back = go_back(program, before_chain, unit, kept, ports, &detail);
        if (back && !before_chain.empty() && !kept.empty() && installed_version(program, ports, &why) != from) {
            back = ports.restore(kept, unit, &detail);   // rewritten in place behind the links: the copy over it
        }
        if (!back || installed_version(program, ports, &why) != from) {
            r.back_failed = true;
            r.back_why = detail.empty() ? note("back-not", {{"version", from}}) : note("detail", {{"text", detail}});
        }
        return r;
    }
    if (kept.empty()) {
        r.back_failed = true;
        r.back_why = note("no-copy", {{"version", from}});
        return r;
    }
    // A v1.0.80 book, which records no chain: the chain as it is now names the new version; the kept copy goes back
    // where the last link names, or over the program. A step stopped before its install changed nothing, and was
    // caught above.
    const std::vector<Link> chain = ports.chain(program);
    if (chain.empty() || kept_was == program) {
        // The program was its own file (a placing update made it a link): the copy goes back over it.
        back = ports.restore(kept, program, &detail);
    } else {
        // Where the copy came from, as the book names it (bound to the machine: beside, or in a directory beside, what
        // the last link names now, with the kept copy's name); else beside what the last link names now.
        const std::string tried = resolved(chain.back());
        const bool near = clean_path(kept_was) && base_name(kept_was) == base_name(kept) &&
                          (dir_name(kept_was) == dir_name(tried) ||
                           dir_name(dir_name(kept_was)) == dir_name(dir_name(tried)));
        const std::string unit = near ? kept_was : dir_name(tried) + "/" + base_name(kept);
        if (unit == tried) {
            // The version tried bears the copy's name in the same place: putting the copy there would write over the
            // file the program (and any turn on it) runs. Never: said loudly.
            r.back_failed = true;
            r.back_why = note("back-onto-tried", {{"version", from}, {"path", unit}});
            return r;
        }
        back = (ports.exists(unit) || ports.restore(kept, unit, &detail)) &&
               ports.relink(chain.back().path, unit, &detail);
        // Rewritten in place behind the link: the copy goes over it, where the link names now. Never over a file named
        // for the version tried (Claude's bundles): that is its own, and the version before is not to be found there.
        if (back && (now.empty() || unit.find(now) == std::string::npos) && installed_version(program, ports, &why) != from) back = ports.restore(kept, unit, &detail);
    }
    if (!back || installed_version(program, ports, &why) != from) {
        r.back_failed = true;
        r.back_why = detail.empty() ? note("back-not", {{"version", from}}) : note("detail", {{"text", detail}});
    }
    return r;
}

std::string harness_binaries(const std::string& server_dir) { return server_dir + "/harness-binaries"; }

Updater own_copy(const Updater& u, const std::string& real, const std::string& server_dir) {
    const std::string binaries = harness_binaries(server_dir);
    if (u.harness != "codex" || !clean_path(server_dir) || !clean_path(real) || !starts_with(real, binaries + "/"))
        return u;
    Updater own = u;
    own.install.clear();          // no program runs: nexus's own fetch (Ports::fetch) installs
    own.places = true;
    own.beside = true;
    own.installed_by.clear();     // nexus placed it: no other install method is looked for
    return own;
}

} // namespace nexus::app::drivers::vendor_update
