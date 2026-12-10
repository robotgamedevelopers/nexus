// Trace walk: drives the real hub (src/sync/hub.h) over the durable store, with the AI's real driver supervisor
// (src/server/supervisor.h) behind it, with a seeded random walk, and writes the trace as LedgerTraceData.tla for TLC to
// check against models/Ledger.tla (models/LedgerTrace.tla): an AI's presence, the messages held for it, what it declared
// it owns, and the return summary after an interruption (docs/coming-back.md). No processes, no clock, no sockets: the
// walk plays the sending AI (ada), the person, the recipient AI's own calls (nexus_duty, nexus_own) and its driver,
// keeps the time itself, restarts the server over the same store, and does what Drivers does with the supervisor's
// output (Drivers::changes: the supervisor's state into the store; Drivers::run: Hub::busWritten for what was written;
// Drivers::start: Hub::serverStarted).
//
//   ledger_walk <seed> <steps> <out.tla> [--faulty-blind | --faulty-never-fold | --faulty-fold-all]
//
// The steps it records, each with what the code holds after it: bo's presence (Hub::presenceOf), the messages held
// (what each id says, Hub::busDelivery), waiting (the supervisor's state), written in a turn, the person's prompts,
// whether a turn is open, each declaration (the store's keys), the ledger (Hub::ledgerView), and whether a return
// summary was given in the step, what it named and how many declarations it counted in one line:
//   send       ada sends bo the next message (Hub::sendBus)
//   release    Nexus gives bo what it holds, as it can (Hub::deliverHeld): one record for each message given
//   person     the person sends bo a prompt, while bo is idle
//   open       a turn opens with what waits (the end of a turn, a message to an idle driver, a restart)
//   end        bo's turn ends, with its reply
//   clear      the person clears bo's conversation, while bo is idle: a fresh start, owed nothing
//   duty       bo sets its presence (nexus_duty), in a turn
//   declare / undeclare   bo declares work it owns and releases it (nexus_own), in a turn
//   until      a declaration's until time passes, while bo is idle
//   interrupt  more than two hours pass
//   restart    the server starts again over the same store, while bo is idle
//
// The fault, for the test that shows the check can fail:
//   --faulty-blind  the supervisor is never told bo's presence: a message goes into a turn bo is in while available
//   --faulty-never-fold  after each return summary the walk moves every mark of a declaration it named on, so no mark
//                   matches and the next summary names each again (NoReprint)
//   --faulty-fold-all    before each return summary the walk marks every declaration held as named, so the summary
//                   counts what no summary named (FoldOnlyTold)

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "driver/protocol.h"
#include "server/durable.h"
#include "server/supervisor.h"
#include "store/fs.h"
#include "sync/actions.h"
#include "sync/hub.h"
#include "sync/ledger.h"

namespace {

using namespace nexus;
using namespace nexus::server;
using namespace nexus::sync;

constexpr std::size_t kMsgs = 8;
constexpr std::size_t kDecls = 3;
constexpr std::size_t kPerson = 8;
constexpr std::size_t kRestarts = 2;

struct Rng {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    std::size_t below(std::size_t n) { return static_cast<std::size_t>(next() % n); }
};

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "ledger_walk: %s\n", why.c_str());
    std::exit(1);
}

const char* flag(bool b) { return b ? "TRUE" : "FALSE"; }

// The native ids ("nx-<session>-<32 hex>") in a text, in the order they stand.
std::vector<std::string> idsIn(const std::string& text) {
    std::vector<std::string> out;
    for (std::size_t at = text.find("(id nx-"); at != std::string::npos; at = text.find("(id nx-", at + 1)) {
        const std::size_t end = text.find(')', at);
        if (end == std::string::npos) fail("an id with no end: " + text);
        out.push_back(text.substr(at + 4, end - at - 4));
    }
    return out;
}

// What a ledger or a summary lists, in the model's terms: <<"own", k>> for own-k, <<"mail", n>> for message "m<n>".
using Item = std::pair<std::string, std::size_t>;

std::set<Item> itemsOf(const LedgerView& view) {
    std::set<Item> out;
    for (const auto& own : view.owned) out.insert({"own", std::stoul(own.id.substr(4))});
    for (const auto& m : view.waiting) {
        if (!m.subject.starts_with("m")) fail("a message the walk did not send: " + m.subject);
        out.insert({"mail", std::stoul(m.subject.substr(1))});
    }
    return out;
}

// The same read from the text the AI is given (renderLedger): each "- own-k: " line, each "\"m<n>\"" message.
std::set<Item> itemsOf(const std::string& text) {
    std::set<Item> out;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        // A declaration named ("- own-k: what ..."), never the line that asks about one past its until time
        // ("- own-k (what) is past its until time ..."), which a summary that folds it still carries.
        const std::size_t digits = line.find_first_not_of("0123456789", 6);
        if (line.starts_with("- own-") && digits != std::string::npos && digits > 6 && line[digits] == ':') {
            out.insert({"own", std::stoul(line.substr(6, digits - 6))});
        } else if (line.starts_with("- from ")) {
            const auto at = line.find(", \"m");
            if (at == std::string::npos) fail("a waiting line with no subject: " + line);
            out.insert({"mail", std::stoul(line.substr(at + 4, line.find('"', at + 4) - at - 4))});
        }
    }
    return out;
}

// How many declarations a return summary counted in one line rather than naming them (renderLedger's "- and <n> more
// you declared, ..."): 0 when it names every one.
std::size_t foldedOf(const std::string& text) {
    const std::string mark = "\n- and ";
    for (std::size_t at = text.find(mark); at != std::string::npos; at = text.find(mark, at + 1)) {
        const std::size_t digits = at + mark.size();
        const std::size_t end = text.find(' ', digits);
        if (end != std::string::npos && text.compare(end, 18, " more you declared") == 0)
            return std::stoul(text.substr(digits, end - digits));
    }
    return 0;
}

struct View {
    std::string duty = "on";
    std::size_t sent = 0, person = 0, restarts = 0;
    std::vector<std::size_t> held, waiting, given;
    bool turn = false;
    std::vector<std::string> decls;
    std::set<Item> ledger;
    bool gave = false;
    std::set<Item> summary;
    std::size_t folded = 0;
    std::set<std::size_t> passed;   // declarations whose until time the step passed
};

class Walk;

// bo's driver as the hub sees it: Drivers::prepareBus and Drivers::sent over the walk's supervisor.
class Driver final : public Responder {
public:
    explicit Driver(Walk& walk) : walk_(walk) {}
    SessionInfo defaults(const std::string& name) const override { return {name, "driver", name == "bo" ? "w" : "", {}, {}}; }
    std::vector<SessionChange> prepareBus(SessionId id, const std::string& prompt, std::string& why) override;
    void sent(SessionId id, bool accepted) override;
    std::vector<SessionChange> send(SessionId, const std::string&) override { return {}; }
    std::vector<SessionChange> queue(SessionId, const std::string& text) override { return {SessionChange{nullptr, text}}; }
    std::vector<SessionChange> stop(SessionId) override { return {}; }
    void configured(SessionId, const SessionInfo&) override {}

private:
    Walk& walk_;
};

class Walk {
public:
    Walk(std::uint64_t seed, bool blind, std::string fault)
        : rng_{seed * 2654435761u + 1}, blind_(blind), fault_(std::move(fault)), driver_(*this) {
        registry_.accounts.push_back({"w", "driver"});
        registry_.ais.push_back({"ada", {}, {}, {}});
        registry_.ais.push_back({"bo", {"w"}, "w", {}});
        startServer();
        std::string why;
        if (!hub_->apply(ensure(++num_, "ada"), &why, "w")) fail("ada: " + why);
        ada_ = ds_->nextId() - 1;
        if (!hub_->apply(ensure(++num_, "bo"), &why, "w")) fail("bo: " + why);
        bo_ = ds_->nextId() - 1;
        Output first;
        sup_.emplace(config(), DriverState{}, now_, &first);
        handle(first);
        view_.decls.assign(kDecls, "none");
    }

    void run(std::size_t steps) {
        for (std::size_t i = 0; i < steps; ++i) {
            const auto ops = enabled();
            if (ops.empty()) break;
            step(ops[rng_.below(ops.size())]);
        }
    }

    // The walk did what its check is about: a message that came while bo was available and in a turn, with nothing
    // waiting ahead of it (the one the fault steers); one held while bo was off duty and given later; bo back on duty
    // from off; a declaration held across a restart; an until time asked about; and a turn in a conversation the
    // person cleared after something owed a summary (which a fresh start keeps back); and a summary that counted what
    // an earlier one named rather than naming it again.
    bool fired() const {
        return availChance_ && offReleased_ && backFromOff_ && declRestarted_ && untilAsked_ && freshKept_ &&
               (fault_.empty() ? foldSeen_ : foldChance_);
    }

    void write(const std::string& path, std::uint64_t seed) const {
        std::ofstream out(path);
        out << "---- MODULE LedgerTraceData ----\n"
            << "\\* Written by tests/server/ledger_walk.cpp, seed " << seed << (blind_ ? ", --faulty-blind" : "")
            << (fault_.empty() ? std::string() : ", --faulty-" + fault_)
            << ".\nEXTENDS Naturals, Sequences\nTraceMsgs == " << kMsgs << "\nTraceDecls == " << kDecls
            << "\nTracePerson == " << kPerson << "\nTraceRestarts == " << kRestarts << "\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        if (!out) fail("cannot write " + path);
    }

    // Drivers::prepareBus: the message to bo's supervisor (Supervisor::bus), as one step of the session.
    std::vector<SessionChange> prepareBus(SessionId id, const std::string& prompt) {
        if (id != bo_) fail("a message to a session that is not bo's");
        const auto ids = idsIn(prompt);
        if (ids.size() != 1) fail("a message with no id: " + prompt);
        giving_ = ids[0];
        // The chance the fault takes: bo available, in a turn, nothing waiting ahead.
        if (view_.duty == "available" && sup_->phase() == Phase::Working && sup_->state().waiting.empty())
            availChance_ = true;
        if (heldWhileOff_.contains(numbers_.at(giving_))) offReleased_ = true;
        pendingBus_ = true;
        pending_ = sup_->bus(prompt, ++now_);
        return {};
    }

    // Drivers::sent then Drivers::run: what was written is delivered, and the step is recorded.
    void sent(bool accepted) {
        if (!std::exchange(pendingBus_, false)) return;
        if (!accepted) fail("the store refused a message");
        handle(std::exchange(pending_, Output{}));
        given_ = true;
        record(sending_ ? "send" : "release");
    }

private:
    static Action ensure(std::uint64_t num, std::string aiName) {
        Action a;
        a.num = num;
        a.kind = ActionKind::Ensure;
        a.aiName = std::move(aiName);
        return a;
    }

    static Hub::LedgerAsk ask(std::string action, std::string id = {}, std::string what = {}, std::string until = {},
                              std::string state = {}) {
        Hub::LedgerAsk a;
        a.action = std::move(action);
        a.id = std::move(id);
        a.what = std::move(what);
        a.until = std::move(until);
        a.state = std::move(state);
        return a;
    }

    Config config() {
        Config c;
        c.name = "bo";
        c.command = {"drv"};
        c.cwd = "/w";
        c.configured = "the walk";
        c.limited = false;
        c.maxEntryBytes = 32 * 1024;
        if (!blind_) c.presence = [this] { return hub_->presenceOf("bo").duty; };
        // Drivers::config: the summary owed, as the turn's prompt is written; the walk keeps what it said.
        c.returnSummary = [this](const std::vector<std::string>& waiting) {
            // The faults: the store's marks of bo's conversation moved on (none matches) or planted (every one does).
            const auto owned = hub_->ledgerView(bo_).owned;
            markedChance_ = false;
            for (const auto& own : owned) {
                const auto key = toldKey("bo", bo_, own);
                if (ds_->applied(key) != 0) markedChance_ = true;
                if (fault_ == "fold-all" && ds_->applied(key) == 0) {
                    plant(key, 1);
                    markedChance_ = true;
                }
            }
            auto said = hub_->returnSummary(bo_, &waiting);
            if (!said.empty() && fault_ == "never-fold")
                for (const auto& own : owned) {
                    const auto key = toldKey("bo", bo_, own);
                    if (const auto n = ds_->applied(key); n != 0) plant(key, n + 1);
                }
            if (!said.empty()) {
                gave_ = true;
                summary_ = itemsOf(said);
                folded_ = foldedOf(said);
                if (folded_ != 0) foldSeen_ = true;
                if (markedChance_) foldChance_ = true;
            }
            return said;
        };
        return c;
    }

    void plant(const std::string& key, std::uint64_t n) {
        std::string why;
        if (!ds_->commit(0, {}, key, n, &why)) fail("plant " + key + ": " + why);
    }

    void startServer() {
        std::string why;
        hub_.reset();
        ds_.reset();
        ds_.emplace();
        if (!ds_->open(fs_, "store", &why, {})) fail("open: " + why);
        hub_.emplace(*ds_, Limits{}, &driver_);
        hub_->useAccounts(registry_, nullptr);
        hub_->goalsWith([this] { return clock_; });
        hub_->reportSignedIn("w", true);
    }

    // Drivers' part with one output: what was written is delivered (Hub::busWritten), the state kept in the store
    // (Drivers::changes), and a driver that starts says hello (the walk's driver always does, with steer).
    void handle(Output o) {
        for (int round = 0; round < 8; ++round) {
            for (const auto& text : o.busWritten)
                for (const auto& id : idsIn(text)) written_.push_back(numbers_.at(id));
            hub_->busWritten(bo_, o.busIds);
            if (o.durable) {
                std::string why;
                if (!ds_->commit(bo_, {SessionChange{nullptr, {}, sup_->state()}}, "", 0, &why)) fail("commit: " + why);
            }
            if (sup_->phase() != Phase::Starting) return;
            o = sup_->message(driver::Hello{1, "h", {"steer", "settled"}}, ++now_);
        }
        fail("the driver never left starting");
    }

    std::vector<const char*> enabled() {
        std::vector<const char*> ops;
        const bool turn = sup_->state().openTurn != 0;
        const bool idle = !turn && sup_->phase() != Phase::Working;
        if (sent_ < kMsgs) ops.insert(ops.end(), {"send", "send", "send"});
        if (view_.duty != "off" && !view_.held.empty()) ops.insert(ops.end(), {"release", "release"});
        if (idle && person_ < kPerson) ops.insert(ops.end(), {"person", "person"});
        if (turn) ops.insert(ops.end(), {"end", "end"});
        if (idle && clears_ < 2) ops.push_back("clear");
        if (turn) ops.insert(ops.end(), {"duty", "duty", "duty"});
        if (turn && declared_ < kDecls) ops.insert(ops.end(), {"declare", "declare"});
        if (turn && std::count(view_.decls.begin(), view_.decls.end(), "held") > 0) ops.push_back("undeclare");
        if (idle && pendingUntil()) ops.insert(ops.end(), {"until", "until"});
        if (turnSinceStart_ && gaps_ < 4) ops.push_back("interrupt");
        if (idle && restarts_ < kRestarts && hadTurn_) ops.insert(ops.end(), {"restart", "restart"});
        return ops;
    }

    // The soonest until time of a declaration held, still ahead.
    std::optional<std::uint64_t> pendingUntil() {
        std::optional<std::uint64_t> soonest;
        for (const auto& own : hub_->ledgerView(bo_).owned)
            if (own.until > clock_ && (!soonest || own.until < *soonest)) soonest = own.until;
        return soonest;
    }

    // The declarations held whose until time is in (from, to]: what a step that moved the clock so changed.
    std::set<std::size_t> passedIn(std::uint64_t from, std::uint64_t to) {
        std::set<std::size_t> out;
        for (const auto& own : hub_->ledgerView(bo_).owned)
            if (own.until > from && own.until <= to) out.insert(std::stoul(own.id.substr(4)));
        return out;
    }

    // What the code holds now, in the model's terms.
    View observe() {
        View v;
        v.duty = std::string(dutyName(hub_->presenceOf("bo").duty));
        v.duty = v.duty == "on duty" ? "on" : v.duty == "off duty" ? "off" : "available";
        v.sent = sent_;
        v.person = person_;
        v.restarts = restarts_;
        for (std::size_t m = 1; m <= sent_; ++m) {
            const std::string line = hub_->busDelivery(ada_, ids_[m - 1]);
            if (line.starts_with("QUEUED since ")) v.held.push_back(m);
            else if (!line.starts_with("QUEUED ") && !line.starts_with("DELIVERED ")) fail("what m" + std::to_string(m) +
                                                                                           " says: " + line);
        }
        for (const auto& text : sup_->state().waiting)
            for (const auto& id : idsIn(text)) v.waiting.push_back(numbers_.at(id));
        v.given = written_;
        v.turn = sup_->state().openTurn != 0;
        v.decls.assign(kDecls, "none");
        for (const auto& [key, count] : ds_->appliedFrom(ownPrefix("bo"))) {
            const auto own = ownFromKey("bo", key);
            if (!own) fail("a declaration key that does not read: " + key);
            v.decls.at(std::stoul(own->id.substr(4)) - 1) = count == 1 ? "held" : "released";
        }
        v.ledger = itemsOf(hub_->ledgerView(bo_));
        return v;
    }

    // The record of a step. A step that opened a turn (a message to an idle driver, the end of a turn, a restart) is
    // two records, as the model has them: the step itself, with what the turn took still waiting, then the opening.
    void record(const std::string& op) {
        View after = observe();
        after.gave = std::exchange(gave_, false);
        after.summary = after.gave ? summary_ : std::set<Item>{};
        after.folded = after.gave ? folded_ : 0;
        after.passed = std::exchange(passed_, {});
        const std::uint64_t open = sup_->state().openTurn;
        if (op != "person" && open != 0 && open != openBefore_) {
            View mid = after;
            const std::size_t taken = written_.size() - writtenBefore_;
            const std::vector<std::size_t> batch(written_.end() - static_cast<std::ptrdiff_t>(taken), written_.end());
            mid.given.resize(mid.given.size() - taken);
            mid.waiting.insert(mid.waiting.begin(), batch.begin(), batch.end());
            for (const auto m : batch) mid.ledger.insert({"mail", m});
            mid.turn = false;
            mid.gave = false;
            mid.summary.clear();
            mid.folded = 0;
            mid.passed.clear();
            push(op, mid);
            push("open", after);
        } else {
            push(op, after);
        }
        writtenBefore_ = written_.size();
        openBefore_ = open;
        if (after.turn) {
            hadTurn_ = true;
            turnSinceStart_ = true;
        }
    }

    void push(const std::string& op, const View& v) {
        view_ = v;
        const auto seq = [](const std::vector<std::size_t>& s) {
            std::string out = "<<";
            for (std::size_t i = 0; i < s.size(); ++i) out += (i ? ", " : "") + std::to_string(s[i]);
            return out + ">>";
        };
        const auto strs = [](const std::vector<std::string>& s) {
            std::string out = "<<";
            for (std::size_t i = 0; i < s.size(); ++i) out += std::string(i ? ", " : "") + "\"" + s[i] + "\"";
            return out + ">>";
        };
        const auto nums = [](const std::set<std::size_t>& s) {
            std::string out = "{";
            for (const auto n : s) out += (out.size() > 1 ? ", " : "") + std::to_string(n);
            return out + "}";
        };
        const auto items = [](const std::set<Item>& s) {
            std::string out = "{";
            bool first = true;
            for (const auto& [kind, n] : s) {
                out += std::string(first ? "" : ", ") + "<<\"" + kind + "\", " + std::to_string(n) + ">>";
                first = false;
            }
            return out + "}";
        };
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", duty |-> \"" << v.duty << "\", sent |-> " << v.sent << ", held |-> "
          << seq(v.held) << ", waiting |-> " << seq(v.waiting) << ", given |-> " << seq(v.given) << ", person |-> "
          << v.person << ", turn |-> " << flag(v.turn) << ", decls |-> " << strs(v.decls) << ", ledger |-> "
          << items(v.ledger) << ", restarts |-> " << v.restarts << ", gave |-> " << flag(v.gave) << ", summary |-> "
          << items(v.summary) << ", folded |-> " << v.folded << ", passed |-> " << nums(v.passed) << "]";
        trace_.push_back(r.str());
    }

    void step(const std::string& op) {
        ++now_;
        ++clock_;
        Supervisor& s = *sup_;
        std::string why;
        openBefore_ = s.state().openTurn;
        writtenBefore_ = written_.size();
        if (op == "send") {
            ++sent_;
            std::string nonce(32, '0');
            const std::string n = std::to_string(sent_);
            nonce.replace(32 - n.size(), n.size(), n);
            const std::string id = "nx-" + std::to_string(ada_) + "-" + nonce;
            ids_.push_back(id);
            numbers_[id] = sent_;
            sending_ = true;
            given_ = false;
            const auto got = hub_->sendBus(ada_, nonce, "bo", "m" + n, "message " + n, {}, why);
            sending_ = false;
            if (got != id || !why.empty()) fail("send " + n + ": " + got + " " + why);
            if (!given_) {
                if (view_.duty == "off") heldWhileOff_.insert(sent_);
                record("send");
            }
        } else if (op == "release") {
            hub_->deliverHeld();
        } else if (op == "person") {
            ++person_;
            handle(s.prompt("the person's prompt " + std::to_string(person_), ++now_, true));
            if (s.state().openTurn == 0) fail("the person's prompt opened no turn");
            record("person");
        } else if (op == "end") {
            const std::uint64_t turn = s.state().openTurn;
            std::vector<std::uint64_t> into;
            for (const auto& w : s.written()) into.push_back(w.id);
            if (!into.empty()) {
                handle(s.message(driver::Queue{turn, into, {}}, ++now_));
                handle(s.message(driver::Queue{turn, {}, {}}, ++now_));
            }
            handle(s.message(driver::Settled{turn, false}, ++now_));
            // The reply of the turn, in the transcript (the walk's driver says nothing itself): bo has spoken here.
            const auto reply = std::make_shared<const SessionEntry>(SessionEntry{EntryKind::AI, "done", true});
            if (!ds_->commit(bo_, {SessionChange{reply, {}}}, "", 0, &why)) fail("reply: " + why);
            handle(s.message(driver::Done{turn, driver::Outcome::Ok, std::nullopt, std::nullopt}, ++now_));
            record("end");
        } else if (op == "clear") {
            ++clears_;
            SessionChange cleared;
            cleared.clearTranscript = true;
            if (!ds_->commit(bo_, {cleared}, "", 0, &why)) fail("clear: " + why);
            freshCleared_ = true;
            record("clear");
        } else if (op == "duty") {
            static const char* const states[] = {"on", "available", "off"};
            std::string next;
            do next = states[rng_.below(3)]; while (next == view_.duty);
            const bool back = view_.duty == "off";
            const auto answer = hub_->ledgerAsk(bo_, ask("duty", {}, {}, rng_.below(2) ? "+3h" : "", next), why);
            if (answer.empty() || !why.empty()) fail("duty " + next + ": " + why);
            if (back) {
                if (!answer.starts_with(kReturnHead)) fail("back on duty with no summary: " + answer);
                gave_ = true;
                summary_ = itemsOf(answer);
                folded_ = foldedOf(answer);
                backFromOff_ = true;
            }
            handle(s.presenceSeen(++now_));     // Drivers::run, each pass
            record("duty");
        } else if (op == "declare") {
            ++declared_;
            const auto answer = hub_->ledgerAsk(bo_, ask("declare", {}, "job " + std::to_string(declared_),
                                                         rng_.below(2) ? "+1m" : ""), why);
            if (!answer.starts_with("Declared own-" + std::to_string(declared_) + ":")) fail("declare: " + answer + why);
            record("declare");
        } else if (op == "undeclare") {
            std::vector<std::size_t> held;
            for (std::size_t k = 0; k < kDecls; ++k)
                if (view_.decls[k] == "held") held.push_back(k + 1);
            const auto k = held[rng_.below(held.size())];
            const auto answer = hub_->ledgerAsk(bo_, ask("release", "own-" + std::to_string(k)), why);
            if (!answer.starts_with("Released own-")) fail("release: " + answer + why);
            record("undeclare");
        } else if (op == "until") {
            const auto from = clock_;
            clock_ = *pendingUntil();
            passed_ = passedIn(from, clock_);
            untilOwed_ = true;
            record("until");
        } else if (op == "interrupt") {
            const auto from = clock_;
            clock_ += 3 * 60 * 60 * 1000;
            passed_ = passedIn(from, clock_);
            ++gaps_;
            record("interrupt");
        } else if (op == "restart") {
            ++restarts_;
            if (std::count(view_.decls.begin(), view_.decls.end(), "held") > 0) declRestarted_ = true;
            sup_.reset();
            startServer();
            hub_->serverStarted();      // Drivers::start
            turnSinceStart_ = false;
            const auto* stored = ds_->find(bo_);
            if (!stored) fail("bo's session is gone after a restart");
            Output first;
            sup_.emplace(config(), stored->driver, now_, &first, stored->queue);
            handle(first);
            record("restart");
        }
        if (freshCleared_ && op != "clear" && view_.turn) {
            // The first turn after a clear: it counts when a summary was owed then, which the clear kept back.
            if (owedHint_) freshKept_ = true;
            freshCleared_ = false;
        }
        if (op == "restart" || op == "interrupt" || op == "until") owedHint_ = true;
        if (view_.gave) owedHint_ = false;
        if (op != "until" && untilOwed_ && view_.gave) {
            untilAsked_ = true;
            untilOwed_ = false;
        }
    }

    friend class Driver;

    Rng rng_;
    bool blind_;
    std::string fault_;
    Driver driver_;
    store::MemFs fs_;
    std::optional<DurableStore> ds_;
    accounts::Registry registry_;
    std::optional<Hub> hub_;
    std::optional<Supervisor> sup_;
    std::uint64_t clock_ = 1764590587123;
    Millis now_ = 1000;
    std::uint64_t num_ = 0;
    SessionId ada_ = 0, bo_ = 0;
    std::size_t sent_ = 0, person_ = 0, restarts_ = 0, declared_ = 0, gaps_ = 0, clears_ = 0;
    std::vector<std::string> ids_;
    std::map<std::string, std::size_t> numbers_;
    std::vector<std::size_t> written_;
    std::size_t writtenBefore_ = 0;
    std::uint64_t openBefore_ = 0;
    Output pending_;
    std::string giving_;
    bool pendingBus_ = false, sending_ = false, given_ = false;
    bool gave_ = false;
    std::set<Item> summary_;
    std::size_t folded_ = 0;
    bool foldSeen_ = false;
    bool markedChance_ = false, foldChance_ = false;    // a summary given while a declaration held had a mark
    std::set<std::size_t> passed_;
    View view_;
    std::vector<std::string> trace_;
    bool hadTurn_ = false, turnSinceStart_ = false, untilOwed_ = false;
    std::set<std::size_t> heldWhileOff_;
    bool availChance_ = false, offReleased_ = false, backFromOff_ = false, declRestarted_ = false, untilAsked_ = false;
    bool freshCleared_ = false, owedHint_ = false, freshKept_ = false;
};

std::vector<SessionChange> Driver::prepareBus(SessionId id, const std::string& prompt, std::string& why) {
    why.clear();
    return walk_.prepareBus(id, prompt);
}

void Driver::sent(SessionId, bool accepted) { walk_.sent(accepted); }

} // namespace

int main(int argc, char** argv) {
    const bool blind = argc == 5 && std::strcmp(argv[4], "--faulty-blind") == 0;
    std::string fault;
    if (argc == 5 && std::strcmp(argv[4], "--faulty-never-fold") == 0) fault = "never-fold";
    if (argc == 5 && std::strcmp(argv[4], "--faulty-fold-all") == 0) fault = "fold-all";
    if (argc < 4 || argc > 5 || (argc == 5 && !blind && fault.empty())) {
        std::fprintf(stderr, "usage: ledger_walk <seed> <steps> <out.tla> [--faulty-blind | --faulty-never-fold | "
                     "--faulty-fold-all]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    // A walk that never met what its check is about would pass for the wrong reason: try the seed's next attempts
    // until one does all of it.
    for (std::uint64_t attempt = 0; attempt < 2000; ++attempt) {
        Walk walk(seed * 2000 + attempt, blind, fault);
        walk.run(steps);
        if (walk.fired()) {
            walk.write(argv[3], seed);
            return 0;
        }
    }
    std::fprintf(stderr, "ledger_walk: no walk from seed %llu met an available turn, held mail while off duty, a "
                 "return to duty, a declaration across a restart, an until time, a fresh start and a folded summary in "
                 "2000 attempts\n",
                 static_cast<unsigned long long>(seed));
    return 1;
}
