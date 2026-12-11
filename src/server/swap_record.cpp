#include "server/swap_record.h"

#include <algorithm>
#include <charconv>
#include <set>
#include <utility>

namespace nexus::server {

namespace {

constexpr const char* kHeader = "nexus-swap";

std::string escape(std::string_view s) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        const auto b = static_cast<unsigned char>(c);
        if (c == '\\') {
            out += "\\\\";
        } else if (c == '\n') {
            out += "\\n";
        } else if (b < 0x20 || b == 0x7f) {
            out += "\\x";
            out += hex[b >> 4];
            out += hex[b & 0xf];
        } else {
            out += c;
        }
    }
    return out;
}

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

// The one escaping escape() writes: a value escaped any other way (a raw control byte, an unknown escape, upper-case
// hex, a byte that needed none written as \xHH) does not read, so each value has exactly one spelling.
bool unescape(std::string_view s, std::string* out) {
    out->clear();
    for (std::size_t i = 0; i < s.size(); ++i) {
        const auto b = static_cast<unsigned char>(s[i]);
        if (b < 0x20 || b == 0x7f) return false;
        if (s[i] != '\\') {
            *out += s[i];
            continue;
        }
        if (++i == s.size()) return false;
        if (s[i] == '\\') {
            *out += '\\';
        } else if (s[i] == 'n') {
            *out += '\n';
        } else if (s[i] == 'x' && i + 2 < s.size()) {
            const int hi = hexDigit(s[i + 1]);
            const int lo = hexDigit(s[i + 2]);
            if (hi < 0 || lo < 0) return false;
            const auto v = static_cast<unsigned char>(hi * 16 + lo);
            if (v == '\n' || (v >= 0x20 && v != 0x7f)) return false;
            *out += static_cast<char>(v);
            i += 2;
        } else {
            return false;
        }
    }
    return true;
}

class Writer {
public:
    void put(std::string_view key, std::string_view value) {
        text_.append(key);
        text_ += ' ';
        text_ += escape(value);
        text_ += '\n';
    }
    void num(std::string_view key, std::uint64_t v) { put(key, std::to_string(v)); }
    void flag(std::string_view key, bool v) { put(key, v ? "1" : "0"); }
    void fd(std::string_view key, int v) { put(key, v < 0 ? "-" : std::to_string(v)); }
    void opt(std::string_view key, const std::optional<std::uint64_t>& v) { put(key, v ? std::to_string(*v) : "-"); }
    void list(std::string_view key, const std::vector<std::string>& items) {
        num(std::string(key) + "s", items.size());
        for (const std::string& s : items) put(key, s);
    }
    std::string take() { return std::move(text_); }

private:
    std::string text_;
};

class Reader {
public:
    explicit Reader(std::string_view text) : text_(text) {}

    // The next line, which must be `key` and a value; false (with why_ set) otherwise.
    bool get(std::string_view key, std::string* value) {
        if (!why_.empty()) return false;
        if (pos_ >= text_.size()) return fail("the record ends where `" + std::string(key) + "` was due");
        const std::size_t nl = text_.find('\n', pos_);
        if (nl == std::string_view::npos) return fail("line " + std::to_string(line_ + 1) + " has no newline");
        const std::string_view l = text_.substr(pos_, nl - pos_);
        pos_ = nl + 1;
        ++line_;
        const std::size_t sp = l.find(' ');
        const std::string_view k = l.substr(0, sp);
        if (k != key) return fail("line " + std::to_string(line_) + " is `" + escape(k) + "` where `" +
            std::string(key) + "` was due");
        if (sp == std::string_view::npos) return fail("line " + std::to_string(line_) + " (`" + std::string(key) +
            "`) has no value");
        if (!unescape(l.substr(sp + 1), value)) return fail("line " + std::to_string(line_) + " (`" +
            std::string(key) + "`) is not escaped as a swap record escapes");
        return true;
    }
    bool str(std::string_view key, std::string* out) { return get(key, out); }
    bool num(std::string_view key, std::uint64_t* out) {
        std::string v;
        if (!get(key, &v)) return false;
        if (!number(v, out)) return bad(key, v, "a number");
        return true;
    }
    template <class T>
    bool small(std::string_view key, T* out, std::uint64_t max) {
        std::uint64_t v = 0;
        if (!num(key, &v)) return false;
        if (v > max) return bad(key, std::to_string(v), "within " + std::to_string(max));
        *out = static_cast<T>(v);
        return true;
    }
    bool flag(std::string_view key, bool* out) {
        std::string v;
        if (!get(key, &v)) return false;
        if (v != "0" && v != "1") return bad(key, v, "0 or 1");
        *out = v == "1";
        return true;
    }
    // A flag line written only when set (an older build writes none, and one that reads none takes it as 0): read when
    // the next line is `key`, else false and nothing read.
    bool flagIfThere(std::string_view key, bool* out) {
        *out = false;
        if (!why_.empty() || pos_ >= text_.size()) return why_.empty();
        const std::string_view rest = text_.substr(pos_);
        if (!rest.starts_with(std::string(key) + " ")) return true;
        return flag(key, out);
    }
    // Whether the next line is `key` (an optional line: nothing read).
    bool next(std::string_view key) const {
        return why_.empty() && pos_ < text_.size() && text_.substr(pos_).starts_with(std::string(key) + " ");
    }
    // A list written only when it has items (an older build writes none): read when the next line is its count.
    bool listIfThere(std::string_view key, std::vector<std::string>* out) {
        out->clear();
        if (!why_.empty() || pos_ >= text_.size()) return why_.empty();
        if (!text_.substr(pos_).starts_with(std::string(key) + "s ")) return true;
        return list(key, out);
    }
    bool fd(std::string_view key, int* out) {
        std::string v;
        if (!get(key, &v)) return false;
        if (v == "-") {
            *out = -1;
            return true;
        }
        std::uint64_t n = 0;
        if (!number(v, &n) || n > 0x7fffffff) return bad(key, v, "a descriptor or -");
        *out = static_cast<int>(n);
        return true;
    }
    bool pid(std::string_view key, pid_t* out) {
        std::uint64_t n = 0;
        if (!num(key, &n)) return false;
        if (n < 2 || n > 0x7fffffff) return bad(key, std::to_string(n), "a process id");
        *out = static_cast<pid_t>(n);
        return true;
    }
    bool opt(std::string_view key, std::optional<std::uint64_t>* out) {
        std::string v;
        if (!get(key, &v)) return false;
        if (v == "-") {
            out->reset();
            return true;
        }
        std::uint64_t n = 0;
        if (!number(v, &n)) return bad(key, v, "a number or -");
        *out = n;
        return true;
    }
    bool count(std::string_view key, std::size_t* out) {
        // A count is bounded by what follows it: each item is a line of at least two bytes.
        std::uint64_t n = 0;
        if (!num(key, &n)) return false;
        if (n > (text_.size() - pos_) / 2) return bad(key, std::to_string(n), "a count the record holds");
        *out = static_cast<std::size_t>(n);
        return true;
    }
    bool list(std::string_view key, std::vector<std::string>* out) {
        std::size_t n = 0;
        if (!count(std::string(key) + "s", &n)) return false;
        out->clear();
        for (std::size_t i = 0; i < n; ++i) {
            std::string s;
            if (!get(key, &s)) return false;
            out->push_back(std::move(s));
        }
        return true;
    }
    bool end() {
        std::string v;
        if (!why_.empty()) return false;
        if (pos_ >= text_.size()) return fail("the record ends where `end` was due");
        if (text_.substr(pos_) == "end") return fail("the record's `end` has no newline");
        if (text_.substr(pos_) != "end\n") {
            const std::size_t nl = text_.find('\n', pos_);
            const std::string_view l = text_.substr(pos_, nl == std::string_view::npos ? std::string_view::npos : nl - pos_);
            if (l == "end") return fail("the record goes on after its `end` (line " + std::to_string(line_ + 1) + ")");
            return fail("line " + std::to_string(line_ + 1) + " is `" + escape(l.substr(0, 64)) + "` where `end` was due");
        }
        return true;
    }
    bool fail(std::string why) {
        if (why_.empty()) why_ = std::move(why);
        return false;
    }
    bool bad(std::string_view key, std::string_view v, const std::string& want) {
        return fail("line " + std::to_string(line_) + " (`" + std::string(key) + "`) is `" + escape(v.substr(0, 64)) +
            "`, not " + want);
    }
    const std::string& why() const { return why_; }
    std::size_t line() const { return line_; }

private:
    static bool number(std::string_view v, std::uint64_t* out) {
        if (v.empty() || (v.size() > 1 && v[0] == '0')) return false;
        const auto r = std::from_chars(v.data(), v.data() + v.size(), *out);
        return r.ec == std::errc{} && r.ptr == v.data() + v.size();
    }

    std::string_view text_;
    std::size_t pos_ = 0;
    std::size_t line_ = 0;
    std::string why_;
};

const char* phaseName(Phase p) {
    switch (p) {
    case Phase::None: return "none";
    case Phase::Starting: return "starting";
    case Phase::Idle: return "idle";
    case Phase::Working: return "working";
    case Phase::Stopping: return "stopping";
    case Phase::Ending: return "ending";
    }
    return "none";
}

const char* stageName(Stage s) {
    switch (s) {
    case Stage::None: return "none";
    case Stage::Closed: return "closed";
    case Stage::Termed: return "termed";
    case Stage::Killed: return "killed";
    }
    return "none";
}

void putIds(Writer& w, std::string_view key, const std::vector<std::uint64_t>& ids) {
    w.num(std::string(key) + "s", ids.size());
    for (const std::uint64_t id : ids) w.num(key, id);
}

bool getIds(Reader& r, std::string_view key, std::vector<std::uint64_t>* ids) {
    std::size_t n = 0;
    if (!r.count(std::string(key) + "s", &n)) return false;
    ids->clear();
    for (std::size_t i = 0; i < n; ++i) {
        std::uint64_t id = 0;
        if (!r.num(key, &id)) return false;
        ids->push_back(id);
    }
    return true;
}

void putState(Writer& w, const sync::DriverState& d, std::uint32_t version) {
    w.num("next-turn", d.nextTurn);
    w.num("open-turn", d.openTurn);
    w.put("harness-session", d.session);
    w.list("waiting", d.waiting);
    w.flag("summary", d.summary);
    w.put("session-dir", d.sessionDir);
    w.flag("has-session-account", d.sessionAccount.has_value());
    w.put("session-account", d.sessionAccount.value_or(""));
    w.put("continuation-prompt", d.continuationPrompt);
    w.list("exhausted-account", d.exhaustedAccounts);
    w.flag("model-limit-pending", d.modelLimitPending);
    w.flag("working", d.working);
    if (version >= 2) {
        putIds(w, "waiting-goal", d.waitingGoals);
        w.flag("goal-turn", d.goalTurn);
        putIds(w, "queued-goal", d.queuedGoals);
    }
}

bool getState(Reader& r, sync::DriverState* d, std::uint32_t version) {
    bool hasAccount = false;
    std::string account;
    if (!(r.num("next-turn", &d->nextTurn) && r.num("open-turn", &d->openTurn) &&
          r.str("harness-session", &d->session) && r.list("waiting", &d->waiting) && r.flag("summary", &d->summary) &&
          r.str("session-dir", &d->sessionDir) && r.flag("has-session-account", &hasAccount) &&
          r.str("session-account", &account)))
        return false;
    if (!hasAccount && !account.empty()) return r.fail("line " + std::to_string(r.line()) + ": a session account "
        "with has-session-account 0");
    d->sessionAccount = hasAccount ? std::optional<std::string>(std::move(account)) : std::nullopt;
    if (!(r.str("continuation-prompt", &d->continuationPrompt) && r.list("exhausted-account", &d->exhaustedAccounts) &&
          r.flag("model-limit-pending", &d->modelLimitPending) && r.flag("working", &d->working))) return false;
    if (version == 1) return true;
    if (!getIds(r, "waiting-goal", &d->waitingGoals) || !r.flag("goal-turn", &d->goalTurn) ||
        !getIds(r, "queued-goal", &d->queuedGoals)) return false;
    for (std::size_t i = 0; i < d->waitingGoals.size(); ++i) {
        const auto index = d->waitingGoals[i];
        if (index >= d->waiting.size() || (i && d->waitingGoals[i - 1] >= index))
            return r.fail("invalid waiting goal position");
    }
    return true;
}

void putSup(Writer& w, const Supervisor::Snapshot& s, std::uint32_t version) {
    putState(w, s.state, version);
    w.list("queued", s.queue);
    w.put("phase", phaseName(s.phase));
    w.put("stage", stageName(s.stage));
    w.opt("deadline", s.deadline);
    w.put("open-prompt", s.openPrompt);
    w.put("gathered", s.gathered);
    w.num("child-agents", s.childAgents);
    w.flag("harness-busy", s.harnessBusy);
    w.flag("wake-next", s.wakeNext);
    w.flag("joining", s.joinNext.has_value());
    w.put("join", s.joinNext.value_or(""));
    w.flag("finished", s.finished);
    w.num("failed", static_cast<std::uint64_t>(s.failed < 0 ? 0 : s.failed));
    w.flag("held", s.held);
    w.flag("no-credential", s.noCredential);
    w.flag("turn-errored", s.turnErrored);
    w.flag("crashed", s.crashed);
    w.flag("down", s.down);
    w.put("last-failure", s.lastFailure);
    w.put("last-cause", s.lastCause);
    w.put("last-fix", s.lastFix);
    w.put("limit-refusal", s.limitRefusal);
    w.put("driver-email", s.driverEmail);
    w.put("driver-account", s.driverAccount);
    w.put("driver-cwd", s.driverCwd);
    w.flag("driver-limited", s.driverLimited);
    w.list("driver-keep-out", s.driverKeepsOut);
    w.put("driver-model", s.driverModel);
    w.put("driver-effort", s.driverEffort);
    w.flag("driver-admin", s.driverAdmin);
    w.flag("retiring", s.retiring);
    w.flag("driver-steers", s.driverSteers);
    w.flag("driver-follows-up", s.driverFollowsUp);
    w.flag("driver-settles", s.driverSettles);
    w.num("next-written", s.nextWritten);
    w.num("writtens", s.written.size());
    for (const Supervisor::Written& x : s.written) {
        w.num("written", x.id);
        w.flag("written-follow-up", x.followUp);
        w.put("written-text", x.text);
        if (version >= 2) w.flag("written-goal", x.goalCommand);
    }
    // Which of them are positively the person's (Supervisor::Written::person; stay stopped): an optional line, written
    // only when one is, so a record without it reads in a build before it, and one with it is refused there and the
    // swap goes back, as ended-work's (docs/formats.md).
    std::vector<std::uint64_t> persons;
    for (const Supervisor::Written& x : s.written)
        if (x.person) persons.push_back(x.id);
    if (!persons.empty()) putIds(w, "written-person", persons);   // "written-persons" <n>, then each
    w.num("reported-turn", s.reported.turn);
    putIds(w, "reported-steer", s.reported.steer);
    putIds(w, "reported-follow-up", s.reported.followUp);
    putIds(w, "ever-reported", std::vector<std::uint64_t>(s.everReported.begin(), s.everReported.end()));
    w.flag("settled", s.settled);
    w.flag("credits-out", s.creditsShown.out);
    w.num("credits-reset-at", s.creditsShown.resetAt);
    w.num("credits-reported", s.creditsReported);
    w.flag("turn-error-recovers", s.turnErrorRecovers);
    w.num("recoveries", static_cast<std::uint64_t>(s.recoveries < 0 ? 0 : s.recoveries));
    w.num("forget-at", s.forgetAt);
    w.flag("owed", s.owed);
    w.flag("owed-work", s.owedWork);
    w.num("recover-at", s.recoverAt);
    // Written only when set, so that a record with none reads in a build from before it (version 1 all the same): one
    // that has it is refused there, and the swap goes back (docs/builds.md, "A swap refused").
    if (s.continuing) w.flag("continuing", true);
    // The same: starting held for a sign-in (Supervisor::signInHeld), and the account it is held on.
    if (s.signInHeld) {
        w.flag("sign-in-held", true);
        w.put("sign-in-account", s.signInAccount);
    }
    // The same: what ended with the session's last driver, still owed to its AI (Supervisor::noteEndedWork). Whether a
    // driver is alive is not written: the adopting image takes it from the phase (Supervisor::adopt).
    if (!s.state.endedWork.empty()) w.list("ended-work", s.state.endedWork);
    if (!s.state.endedWorkLater.empty()) w.list("ended-work-later", s.state.endedWorkLater);
    if (s.state.endedWorkId != 0) {
        w.num("ended-work-id", s.state.endedWorkId);
        w.num("ended-work-turn", s.state.endedWorkTurn);
        w.num("ended-work-repeat", s.state.endedWorkRepeat);
    }
    if (!s.driverReads.empty()) w.list("driver-read", s.driverReads);
    if (s.creditsHold) w.flag("credits-hold", true);
    if (s.limitWake) w.flag("limit-wake", true);
    if (s.limitInterrupted) w.flag("limit-interrupted", true);
    if (s.turnAnswered) w.flag("turn-answered", true);
    if (s.lastWokeResetAt != 0) w.num("last-woke-reset-at", s.lastWokeResetAt);
    if (s.lastNow != 0) w.num("last-now", s.lastNow);
    // The settings the transcript last said (DriverState::shownKnown, store tag 0xAF) and the open turn's, not yet
    // said (Supervisor::settingsInEffect): written only when known or pending, so a record without them reads in a
    // build before them; one with them is refused there and the swap goes back, as `ended-work`'s.
    if (s.state.shownKnown) {
        w.put("shown-model", s.state.shownModel);
        w.put("shown-effort", s.state.shownEffort);
    }
    if (s.turnSettingsPending) {
        w.put("turn-model", s.turnModel);
        w.put("turn-effort", s.turnEffort);
    }
}

bool getPhase(Reader& r, Phase* p) {
    std::string v;
    if (!r.str("phase", &v)) return false;
    for (const Phase x : {Phase::None, Phase::Starting, Phase::Idle, Phase::Working, Phase::Stopping, Phase::Ending}) {
        if (v == phaseName(x)) {
            *p = x;
            return true;
        }
    }
    return r.bad("phase", v, "a phase");
}

bool getStage(Reader& r, Stage* s) {
    std::string v;
    if (!r.str("stage", &v)) return false;
    for (const Stage x : {Stage::None, Stage::Closed, Stage::Termed, Stage::Killed}) {
        if (v == stageName(x)) {
            *s = x;
            return true;
        }
    }
    return r.bad("stage", v, "a stage");
}

bool getSup(Reader& r, Supervisor::Snapshot* s, std::uint32_t version) {
    bool retired = false;
    bool joining = false;
    std::string join;
    if (!(getState(r, &s->state, version) && r.list("queued", &s->queue) && getPhase(r, &s->phase) && getStage(r, &s->stage) &&
          r.opt("deadline", &s->deadline) && r.str("open-prompt", &s->openPrompt) && r.str("gathered", &s->gathered) &&
          r.small("child-agents", &s->childAgents, 0xffffffffu) && r.flag("harness-busy", &s->harnessBusy) &&
          r.flag("wake-next", &s->wakeNext) && r.flag("joining", &joining) && r.str("join", &join)))
        return false;
    const auto& goals = s->state.queuedGoals;
    for (std::size_t i = 0; i < goals.size(); ++i) {
        if (goals[i] >= s->queue.size() || (i && goals[i - 1] >= goals[i]))
            return r.fail("invalid queued goal position");
    }
    if (!joining && !join.empty()) return r.fail("line " + std::to_string(r.line()) + ": a join with joining 0");
    s->joinNext = joining ? std::optional<std::string>(std::move(join)) : std::nullopt;
    if (!(r.flag("finished", &s->finished) && r.small("failed", &s->failed, 0x7fffffff) && r.flag("held", &s->held) &&
          r.flag("no-credential", &s->noCredential) && r.flag("turn-errored", &s->turnErrored) &&
          r.flag("crashed", &s->crashed) && r.flag("down", &s->down) && r.str("last-failure", &s->lastFailure) &&
          r.str("last-cause", &s->lastCause) && r.str("last-fix", &s->lastFix) &&
          r.str("limit-refusal", &s->limitRefusal) && r.str("driver-email", &s->driverEmail) &&
          r.str("driver-account", &s->driverAccount) && r.str("driver-cwd", &s->driverCwd) &&
          r.flag("driver-limited", &s->driverLimited) && r.list("driver-keep-out", &s->driverKeepsOut) &&
          r.str("driver-model", &s->driverModel) && r.str("driver-effort", &s->driverEffort) &&
          r.flag("driver-admin", &s->driverAdmin) && r.flag("retiring", &s->retiring) &&
          r.flag("driver-steers", &s->driverSteers) && r.flag("driver-follows-up", &s->driverFollowsUp) &&
          r.flag("driver-settles", &s->driverSettles) && r.num("next-written", &s->nextWritten)))
        return false;
    std::size_t n = 0;
    if (!r.count("writtens", &n)) return false;
    s->written.clear();
    for (std::size_t i = 0; i < n; ++i) {
        Supervisor::Written x;
        if (!(r.num("written", &x.id) && r.flag("written-follow-up", &x.followUp) && r.str("written-text", &x.text)))
            return false;
        if (version >= 2 && !r.flag("written-goal", &x.goalCommand)) return false;
        s->written.push_back(std::move(x));
    }
    if (r.next("written-persons")) {
        std::vector<std::uint64_t> persons;
        if (!getIds(r, "written-person", &persons)) return false;
        for (Supervisor::Written& x : s->written)
            x.person = std::find(persons.begin(), persons.end(), x.id) != persons.end();
    }
    std::vector<std::uint64_t> ever;
    if (!(r.num("reported-turn", &s->reported.turn) && getIds(r, "reported-steer", &s->reported.steer) &&
          getIds(r, "reported-follow-up", &s->reported.followUp) && getIds(r, "ever-reported", &ever)))
        return false;
    s->everReported = std::set<std::uint64_t>(ever.begin(), ever.end());
    if (s->everReported.size() != ever.size()) return r.fail("line " + std::to_string(r.line()) + ": an id reported "
        "twice in ever-reported");
    return r.flag("settled", &s->settled) && r.flag("credits-out", &s->creditsShown.out) &&
           r.num("credits-reset-at", &s->creditsShown.resetAt) && r.num("credits-reported", &s->creditsReported) &&
           r.flag("turn-error-recovers", &s->turnErrorRecovers) && r.small("recoveries", &s->recoveries, 0x7fffffff) &&
           r.num("forget-at", &s->forgetAt) && r.flag("owed", &s->owed) && r.flag("owed-work", &s->owedWork) &&
           r.num("recover-at", &s->recoverAt) && r.flagIfThere("continuing", &s->continuing) &&
           r.flagIfThere("sign-in-held", &s->signInHeld) &&
           (!s->signInHeld || r.str("sign-in-account", &s->signInAccount)) &&
           r.listIfThere("ended-work", &s->state.endedWork) &&
           r.listIfThere("ended-work-later", &s->state.endedWorkLater) &&
           (!r.next("ended-work-id") ||
            (r.num("ended-work-id", &s->state.endedWorkId) && r.num("ended-work-turn", &s->state.endedWorkTurn) &&
             r.small("ended-work-repeat", &s->state.endedWorkRepeat, 2))) &&
           r.listIfThere("driver-read", &s->driverReads) &&
           r.flagIfThere("credits-hold", &s->creditsHold) &&
           r.flagIfThere("limit-wake", &s->limitWake) &&
           r.flagIfThere("limit-interrupted", &s->limitInterrupted) &&
           r.flagIfThere("turn-answered", &s->turnAnswered) &&
           (!r.next("last-woke-reset-at") || r.num("last-woke-reset-at", &s->lastWokeResetAt)) &&
           (!r.next("last-now") || r.num("last-now", &s->lastNow)) &&
           (!r.next("shown-model") || (r.str("shown-model", &s->state.shownModel) &&
                                       r.str("shown-effort", &s->state.shownEffort) && (s->state.shownKnown = true))) &&
           (!r.next("turn-model") || (r.str("turn-model", &s->turnModel) && r.str("turn-effort", &s->turnEffort) &&
                                      (s->turnSettingsPending = true))) &&
           // An older server's record may still carry the flags of the removed delivery notice: read and set aside
           // (docs/formats.md, "The removed delivery notice").
           r.flagIfThere("delivery-status-shown", &retired) && r.flagIfThere("person-waits", &retired);
}

void putProcess(Writer& w, const SwapProcess& p) {
    w.num("pid", static_cast<std::uint64_t>(p.pid));
    w.fd("in", p.in);
    w.fd("out", p.out);
    w.flag("native-bus", p.nativeBus);
    w.put("pending", p.pending);
    w.flag("close-input", p.closeInput);
    w.put("reader-partial", p.reader.partial);
    w.flag("reader-dropping", p.reader.dropping);
    w.num("reader-line", p.reader.lineNumber);
    w.opt("broken-since", p.brokenSince);
    w.put("broken", p.broken);
    w.flag("broken-told", p.brokenTold);
}

bool getProcess(Reader& r, SwapProcess* p) {
    if (!(r.pid("pid", &p->pid) && r.fd("in", &p->in) && r.fd("out", &p->out) && r.flag("native-bus", &p->nativeBus) &&
          r.str("pending", &p->pending) && r.flag("close-input", &p->closeInput) &&
          r.str("reader-partial", &p->reader.partial) && r.flag("reader-dropping", &p->reader.dropping) &&
          r.num("reader-line", &p->reader.lineNumber) && r.opt("broken-since", &p->brokenSince) &&
          r.str("broken", &p->broken) && r.flag("broken-told", &p->brokenTold)))
        return false;
    driver::LineReader check;
    if (!check.restore(p->reader)) return r.fail("line " + std::to_string(r.line()) + ": a reader state no reader is "
        "in (line 0, a partial line past the limit, while dropping, or holding a newline)");
    if (!p->pending.empty() && p->in < 0) return r.fail("line " + std::to_string(r.line()) + ": bytes pending for a "
        "driver whose input is closed");
    return true;
}

void putService(Writer& w, const SwapService& s) {
    w.put("service", s.name);
    w.flag("desired", s.desired.has_value());
    if (s.desired) {
        w.list("argv", s.desired->argv);
        w.num("envs", s.desired->env.size());
        for (const auto& [k, v] : s.desired->env) {
            w.put("env-name", k);
            w.put("env-value", v);
        }
        w.put("cwd", s.desired->cwd);
        w.put("log", s.desired->log);
        w.num("every-seconds", s.desired->everySeconds);
    }
    w.num("helper", static_cast<std::uint64_t>(s.helper < 0 ? 0 : s.helper));
    w.fd("control", s.control);
    w.num("next", s.next);
    w.num("started", s.started);
    w.num("due-wall", s.dueWall);
    w.num("claim", s.claim);
    w.num("failures", s.failures);
    w.flag("running", s.running);
    w.flag("stopping", s.stopping);
}

bool getService(Reader& r, SwapService* s) {
    bool desired = false;
    if (!(r.str("service", &s->name) && r.flag("desired", &desired))) return false;
    if (s->name.empty()) return r.fail("line " + std::to_string(r.line()) + ": a service with no name");
    s->desired.reset();
    if (desired) {
        ManagedService m;
        m.name = s->name;
        std::size_t envs = 0;
        if (!(r.list("argv", &m.argv) && r.count("envs", &envs))) return false;
        for (std::size_t i = 0; i < envs; ++i) {
            std::string k, v;
            if (!(r.str("env-name", &k) && r.str("env-value", &v))) return false;
            if (!m.env.emplace(std::move(k), std::move(v)).second) return r.fail("line " + std::to_string(r.line()) +
                ": an environment variable named twice");
        }
        if (!(r.str("cwd", &m.cwd) && r.str("log", &m.log) && r.small("every-seconds", &m.everySeconds, 0xffffffffu)))
            return false;
        s->desired = std::move(m);
    }
    std::uint64_t helper = 0;
    if (!r.num("helper", &helper)) return false;
    if (helper == 1 || helper > 0x7fffffff) return r.bad("helper", std::to_string(helper), "a process id or 0");
    s->helper = helper == 0 ? -1 : static_cast<pid_t>(helper);
    return r.fd("control", &s->control) && r.num("next", &s->next) && r.num("started", &s->started) &&
        r.num("due-wall", &s->dueWall) && r.num("claim", &s->claim) && r.small("failures", &s->failures, 0xffffffffu) &&
        r.flag("running", &s->running) && r.flag("stopping", &s->stopping);
}

} // namespace

std::vector<int> SwapRecord::descriptors() const {
    std::vector<int> fds;
    if (storeLock >= 0) fds.push_back(storeLock);
    if (dir >= 0) fds.push_back(dir);
    for (const SwapSession& s : sessions) {
        if (!s.process) continue;
        if (s.process->in >= 0) fds.push_back(s.process->in);
        if (s.process->out >= 0) fds.push_back(s.process->out);
    }
    for (const SwapService& s : services) {
        if (s.control >= 0) fds.push_back(s.control);
    }
    return fds;
}

std::uint32_t swapRecordVersion(const std::vector<SwapSession>& sessions) {
    const bool carriesGoals = std::any_of(sessions.begin(), sessions.end(), [](const SwapSession& s) {
        return s.sup.state.goalTurn || !s.sup.state.waitingGoals.empty() || !s.sup.state.queuedGoals.empty() ||
            std::any_of(s.sup.written.begin(), s.sup.written.end(), [](const Supervisor::Written& m) { return m.goalCommand; });
    });
    return carriesGoals ? 2u : 1u;
}

std::string encodeSwapRecord(const SwapRecord& record) {
    Writer w;
    const auto version = swapRecordVersion(record.sessions);
    w.num(kHeader, version);
    w.put("from", record.from);
    w.put("binary", record.binary);
    w.fd("store-lock", record.storeLock);
    w.fd("dir", record.dir);
    w.num("sessions", record.sessions.size());
    for (const SwapSession& s : record.sessions) {
        w.num("session", s.id);
        putSup(w, s.sup, version);
        w.flag("process", s.process.has_value());
        if (s.process) putProcess(w, *s.process);
    }
    w.num("services", record.services.size());
    for (const SwapService& s : record.services) putService(w, s);
    if (!record.clients.empty()) {
        w.num("clients", record.clients.size());
        for (const SwapClient& c : record.clients) {
            w.put("client-id", c.id);
            w.put("client-version", c.version);
        }
    }
    return w.take() + "end\n";
}

std::string swapRecordBinary(std::string_view text, std::string* fromOut) {
    const std::size_t nl = text.find('\n');
    if (nl == std::string_view::npos || text.substr(0, nl).rfind(std::string(kHeader) + " ", 0) != 0) return std::string();
    Reader r(text.substr(nl + 1));
    std::string from, binary;
    if (!r.str("from", &from) || !r.str("binary", &binary) || binary.empty() || binary[0] != '/') return std::string();
    if (fromOut != nullptr) *fromOut = from;
    return binary;
}

bool decodeSwapRecord(std::string_view text, SwapRecord* out, std::string* why) {
    Reader r(text);
    SwapRecord rec;
    std::string v;
    if (!r.get(kHeader, &v)) {
        *why = "not a swap record: " + r.why();
        return false;
    }
    std::uint32_t version = 0;
    const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), version);
    if (ec != std::errc() || end != v.data() + v.size() || v.empty() || v[0] == '0' || !readsSwapRecord(version)) {
        *why = "a swap record of version " + escape(v.substr(0, 32)) + ", where this build reads versions " +
            std::to_string(kSwapRecordOldest) + " to " + std::to_string(kSwapRecordVersion);
        return false;
    }
    bool ok = r.str("from", &rec.from) && r.str("binary", &rec.binary) && r.fd("store-lock", &rec.storeLock) &&
        r.fd("dir", &rec.dir);
    if (ok && rec.storeLock < 0) ok = r.fail("the record names no store lock");
    std::size_t n = 0;
    ok = ok && r.count("sessions", &n);
    std::set<sync::SessionId> ids;
    for (std::size_t i = 0; ok && i < n; ++i) {
        SwapSession s;
        bool process = false;
        ok = r.num("session", &s.id) && getSup(r, &s.sup, version) && r.flag("process", &process);
        if (ok && process) {
            s.process.emplace();
            ok = getProcess(r, &*s.process);
        }
        if (ok && !ids.insert(s.id).second) ok = r.fail("session " + std::to_string(s.id) + " is named twice");
        if (ok && !s.process && s.sup.phase != Phase::None) ok = r.fail("session " + std::to_string(s.id) +
            " has a driver phase but no process");
        if (ok) rec.sessions.push_back(std::move(s));
    }
    ok = ok && r.count("services", &n);
    std::set<std::string> names;
    for (std::size_t i = 0; ok && i < n; ++i) {
        SwapService s;
        ok = getService(r, &s);
        if (ok && !names.insert(s.name).second) ok = r.fail("service " + escape(s.name) + " is named twice");
        if (ok) rec.services.push_back(std::move(s));
    }
    if (ok && r.next("clients")) {
        std::size_t clientCount = 0;
        ok = r.count("clients", &clientCount);
        for (std::size_t i = 0; ok && i < clientCount; ++i) {
            SwapClient c;
            ok = r.str("client-id", &c.id) && r.str("client-version", &c.version);
            if (ok) rec.clients.push_back(std::move(c));
        }
    }
    ok = ok && r.end();
    if (ok) {
        std::set<int> seen;
        for (const int fd : rec.descriptors()) {
            if (!seen.insert(fd).second) {
                ok = r.fail("descriptor " + std::to_string(fd) + " is named twice");
                break;
            }
        }
    }
    if (!ok) {
        *why = r.why();
        return false;
    }
    *out = std::move(rec);
    return true;
}

} // namespace nexus::server
