// Trace walk: drives the real hub (src/sync/hub.h) over the durable store, with the recipient's real driver supervisor
// (src/server/supervisor.h) behind it, with a seeded random walk, and writes the trace as BusMailTraceData.tla for TLC
// to check against models/BusMail.tla (models/BusMailTrace.tla): messages between AIs held, given, written in a turn,
// none lost, none twice, in order, and what the sender is told of each (AIs living in Nexus, 2026-12-01: "messages
// between AIs are delivered in a way the receiver can trust and the sender can check"). No processes, no clock, no
// sockets: the walk plays the sending AI, the person, the account and the recipient's driver, keeps the time itself,
// and does what Drivers does with the supervisor's output (Drivers::sent and Drivers::run: Hub::busWritten for what
// was written, Hub::busWakeFailed for what waited when a start failed).
//
//   bus_mail_walk <seed> <steps> <out.tla> [--faulty-untracked | --faulty-keepcut | --faulty-forgetstamp]
//
// The steps it records, each with what the code holds after it: the messages held (the store's held receipts not yet
// given), waiting (the supervisor's state, by message id), written in a turn, what each send was answered and what
// each id says when its sender asks (Hub::busDelivery), the account, the person's queue and whether a turn is open:
//   send     ada sends bo the next message (Hub::sendBus)
//   release  Nexus gives bo what it holds, as it can (Hub::deliverHeld): one record for each message given
//   open     a turn opens with what waits (the driver's hello, the end of a turn, or a message to an idle driver)
//   signin / signout   bo's account
//   queue / drain      the person queues a prompt for bo, and it is taken
//   wakefail           bo's driver failed to start with messages waiting
//   end                bo's turn ends
//   restart            the server restarts with bo's turn open: the store is opened again under a new hub, and bo's
//                      supervisor is made again over its state as Drivers::startSession makes it, after
//                      Hub::cutTurnMail; the turn it opens first to tell bo to go on carries no message, and is run
//                      to its end within the next `hello` (the model has no such turn)
// The driver's own steps that change none of that (an idle driver exiting, the next start) are not records.
//
// Faults for the tests that show the check can fail:
//   --faulty-untracked  the hub is never told what was written (Stella's report: a receipt said accepted and nothing
//                       after): what an id says stays queued after its message was given in a turn
//   --faulty-keepcut    a restart puts nothing back (the code before 2026-12-05): the cut turn's messages stay
//                       delivered, never given again
//   --faulty-forgetstamp  reconstruct the instant before replay as though the cut messages had never been written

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

namespace {

using namespace nexus;
using namespace nexus::server;
using namespace nexus::sync;

constexpr std::size_t kMsgs = 12;
constexpr std::size_t kTurns = 40;
constexpr std::size_t kRestarts = 2;     // server restarts with a turn open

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
    std::fprintf(stderr, "bus_mail_walk: %s\n", why.c_str());
    std::exit(1);
}

const char* flag(bool b) { return b ? "TRUE" : "FALSE"; }

Config config() {
    Config c;
    c.name = "bo";
    c.command = {"drv"};
    c.cwd = "/w";
    c.configured = "the walk";
    c.limited = false;
    c.maxEntryBytes = 32 * 1024;
    c.maxFailedStarts = 1;      // a failed start holds the driver until the next prompt, and says so (a problem)
    return c;
}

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

// What the model holds of the code, after a step.
struct View {
    std::vector<std::size_t> held, waiting, delivered;
    std::vector<std::string> receipt, status, stamp;
    std::set<std::size_t> wakeFailed;
    bool signedIn = false, busy = false, turn = false;
    bool steers = false;    // the last turn opened takes messages in (its driver said hello with steer)
    std::size_t sent = 0;
    bool operator==(const View&) const = default;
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
    Walk(std::uint64_t seed, bool untracked, bool keepCut, bool forgetStamp)
        : rng_{seed * 2654435761u + 1}, untracked_(untracked), keepCut_(keepCut),
          forgetStamp_(forgetStamp), driver_(*this) {
        registry_.accounts.push_back({"w", "driver"});
        registry_.ais.push_back({"ada", {}, {}, {}});
        registry_.ais.push_back({"bo", {"w"}, "w", {}});
        std::string why;
        if (!ds_.open(fs_, "store", &why, {})) fail("open: " + why);
        hub_.emplace(ds_, Limits{}, &driver_);
        hub_->useAccounts(registry_, nullptr);
        hub_->goalsWith([this] { return clock_; });
        if (!hub_->apply(ensure(++num_, "ada"), &why, "w")) fail("ada: " + why);
        ada_ = ds_.nextId() - 1;
        if (rng_.below(2) == 0) {
            signedIn_ = true;
            hub_->reportSignedIn("w", true);
        } else {
            // Signed out at the start: its vendor refused it (an account never refused counts as signed in).
            hub_->reportSignedIn("w", false);
        }
        startSignedIn_ = signedIn_;
        Output first;
        sup_.emplace(config(), DriverState{}, now_, &first);
        view_.receipt.assign(kMsgs, "none");
        view_.status.assign(kMsgs, "none");
        view_.stamp.assign(kMsgs, "none");
        view_.signedIn = signedIn_;
    }

    void run(std::size_t steps) {
        for (std::size_t i = 0; i < steps; ++i) {
            const auto ops = enabled();
            if (ops.empty()) break;
            step(ops[rng_.below(ops.size())]);
        }
    }

    // The walk did what its check is about: a held message given later, a turn opened with two or more that waited,
    // a message written into a running turn, and a failed start met by a message that waited.
    bool fired() const { return released_ && batched_ && steered_ && wakeFailed_ && restarted_; }

    void write(const std::string& path, std::uint64_t seed) const {
        std::ofstream out(path);
        out << "---- MODULE BusMailTraceData ----\n"
            << "\\* Written by tests/server/bus_mail_walk.cpp, seed " << seed << (untracked_ ? ", --faulty-untracked" : "")
            << (keepCut_ ? ", --faulty-keepcut" : "") << (forgetStamp_ ? ", --faulty-forgetstamp" : "")
            << ".\nEXTENDS Naturals, Sequences\nTraceMsgs == " << kMsgs << "\nTraceTurns == " << kTurns
            << "\nTraceCrashes == " << kRestarts
            << "\nTraceSignedIn == " << flag(startSignedIn_)
            << "\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        if (!out) fail("cannot write " + path);
    }

    // Drivers::prepareBus: the message to the recipient's supervisor (Supervisor::bus), as one step of the session.
    std::vector<SessionChange> prepareBus(SessionId id, const std::string& prompt) {
        if (bo_ == 0) bo_ = id;     // its first message makes bo's session
        if (id != bo_) fail("a message to a session that is not bo's");
        openBefore_ = sup_->state().openTurn;
        pendingBus_ = true;
        pending_ = sup_->bus(prompt, ++now_);
        const auto ids = idsIn(prompt);
        if (ids.size() != 1) fail("a message with no id: " + prompt);
        giving_ = ids[0];
        return {};
    }

    // Drivers::sent then Drivers::run: what was written is delivered, and the step is recorded once its receipt is.
    void sent(bool accepted) {
        if (!std::exchange(pendingBus_, false)) return;     // the person's queue, not a message
        if (!accepted) fail("the store refused a message");
        const Output o = std::exchange(pending_, Output{});
        took(o);
        const std::size_t m = number(giving_);
        if (sending_) {
            // The receipt the sender is given: Hub::busDelivery after the id (Drivers::run, bus-send).
            receipts_[m] = hub_->busDelivery(ada_, giving_);
        }
        given_ = true;
        recordSplit(sending_ ? "send" : "release");
    }

private:
    static Action ensure(std::uint64_t num, std::string aiName) {
        Action a;
        a.num = num;
        a.kind = ActionKind::Ensure;
        a.aiName = std::move(aiName);
        return a;
    }

    std::vector<const char*> enabled() const {
        std::vector<const char*> ops;
        const bool working = sup_->phase() == Phase::Working;
        const bool idleTurn = sup_->state().openTurn == 0;
        // Everything sent has been given in a turn that ended: the walk is done.
        if (sentCount_ == kMsgs && written_.size() == kMsgs && idleTurn) return ops;
        // Weighted toward the steps that move messages; the account and the queue churn less.
        if (sentCount_ < kMsgs) ops.insert(ops.end(), {"send", "send", "send", "send"});
        if (signedIn_ && !busy_ && heldCount() > 0) ops.insert(ops.end(), {"release", "release", "release"});
        if (!signedIn_) ops.insert(ops.end(), {"signin", "signin"});
        if (signedIn_ && idleTurn) ops.push_back("signout");
        if (!busy_) ops.push_back("queue");
        if (busy_) ops.insert(ops.end(), {"drain", "drain"});
        if (sup_->phase() == Phase::Starting && signedIn_ && turns_ < kTurns) ops.insert(ops.end(), {"hello", "hello", "hello"});
        if (sup_->phase() == Phase::Starting) ops.push_back("crash");
        if (!idleTurn && restarts_ < kRestarts) ops.push_back("restart");
        if (working) ops.insert(ops.end(), {"done", "done", "done"});
        if (sup_->phase() == Phase::Idle && idleTurn) ops.push_back("exit");
        return ops;
    }

    std::size_t heldCount() const { return view_.held.size(); }

    std::size_t number(const std::string& id) const {
        const auto it = numbers_.find(id);
        if (it == numbers_.end()) fail("an id the walk did not send: " + id);
        return it->second;
    }

    // Drivers::run's part for the hub: each text written is delivered (Hub::busWritten), and a start that failed with
    // messages waiting met them (Hub::busWakeFailed).
    void took(const Output& o) {
        // What Drivers::changes keeps of the step in the store, with the turn's messages (Hub::turnMailAfter).
        DriverState next = sup_->state();
        next.turnMail = Hub::turnMailAfter(committed_, next, o.busIds);
        committed_ = std::move(next);
        for (const auto& text : o.busWritten) {
            const auto ids = idsIn(text);
            if (ids.size() > 1) batched_ = true;
            for (const auto& id : ids) {
                // Each message given says when it was sent: its block holds the Sent line after its header.
                const std::size_t at = text.find("(id " + id + ")");
                const std::size_t line = text.find('\n', at);
                stamps_[number(id)] = text.compare(line + 1, 6, "Sent: ") == 0 &&
                                      text.compare(line + 7, 2, "20") == 0 ? "sent" : "arrival";
                written_.push_back(number(id));
            }
        }
        if (!untracked_ && !hub_->busWritten(bo_, o.busIds)) fail("the store refused a delivered mark");
        const bool failed = std::any_of(o.effects.begin(), o.effects.end(),
                                        [](const Effect& e) { return !e.problemCode.empty(); });
        if (failed && sup_->state().openTurn == 0 && !sup_->state().waiting.empty()) {
            hub_->busWakeFailed(bo_, sup_->state().waiting);
            wakeFailed_ = true;
        }
    }

    // A supervisor step that opened a turn: the record of the step itself (what was given waiting, no turn), then
    // the turn's opening with all that waited.
    void recordSplit(const std::string& op) {
        View after = observe();
        const bool opened = sup_->state().openTurn != 0 && sup_->state().openTurn != openBefore_;
        if (opened) {
            View mid = after;
            const std::size_t taken = written_.size() - writtenBefore_;
            if (taken == 0 || mid.delivered.size() < taken) fail("a turn opened with nothing written");
            std::vector<std::size_t> batch(mid.delivered.end() - static_cast<std::ptrdiff_t>(taken), mid.delivered.end());
            mid.delivered.resize(mid.delivered.size() - taken);
            mid.waiting.insert(mid.waiting.begin(), batch.begin(), batch.end());
            mid.turn = false;
            mid.steers = view_.steers;
            for (const auto m : batch) {
                mid.status[m - 1] = "queued";
                // Crash puts the message back in the queue but preserves the stamp observed on its first
                // write. Erasing that stamp here invents an extra open with no turn before the real one.
                mid.stamp[m - 1] = forgetStamp_ ? "none" : view_.stamp[m - 1];
            }
            ++turns_;
            if (!(mid == view_)) push(op, mid);
            push("open", after);
        } else {
            if (written_.size() > writtenBefore_) steered_ = true;
            if (!(after == view_)) push(op, after);
        }
        writtenBefore_ = written_.size();
        openBefore_ = sup_->state().openTurn;
    }

    void push(const std::string& op, const View& v) {
        view_ = v;
        std::ostringstream r;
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
        std::string failed = "{";
        for (const auto m : v.wakeFailed) failed += (failed.size() > 1 ? ", " : "") + std::to_string(m);
        failed += "}";
        r << "[op |-> \"" << op << "\", sent |-> " << v.sent << ", held |-> " << seq(v.held) << ", waiting |-> "
          << seq(v.waiting) << ", delivered |-> " << seq(v.delivered) << ", receipt |-> " << strs(v.receipt)
          << ", status |-> " << strs(v.status) << ", wakeFailed |-> " << failed << ", stamp |-> " << strs(v.stamp)
          << ", signedIn |-> " << flag(v.signedIn) << ", busy |-> " << flag(v.busy) << ", turn |-> " << flag(v.turn)
          << ", steers |-> " << flag(v.steers) << "]";
        trace_.push_back(r.str());
    }

    // What the code holds now, in the model's terms.
    View observe() {
        View v;
        v.sent = sentCount_;
        v.receipt.assign(kMsgs, "none");
        v.status.assign(kMsgs, "none");
        v.stamp.assign(kMsgs, "none");
        for (std::size_t m = 1; m <= sentCount_; ++m) {
            const std::string& id = ids_[m - 1];
            const std::string line = hub_->busDelivery(ada_, id);
            if (line.starts_with("DELIVERED ")) {
                v.status[m - 1] = "delivered";
            } else if (line.starts_with("QUEUED since ")) {
                v.status[m - 1] = "queued";
                v.held.push_back(m);
            } else if (line.starts_with("QUEUED ")) {
                v.status[m - 1] = "queued";
            } else {
                fail("what " + id + " says: " + line);
            }
            if (line.find(" WAKE FAILED ") != std::string::npos) failedSeen_.insert(m);
            const auto r = receipts_.find(m);
            if (r != receipts_.end())
                v.receipt[m - 1] = r->second.starts_with("DELIVERED ") ? "delivered"
                                  : r->second.starts_with("QUEUED ") ? "queued" : "error";
            const auto s = stamps_.find(m);
            if (s != stamps_.end()) v.stamp[m - 1] = s->second;
        }
        v.wakeFailed = failedSeen_;
        for (const auto& text : sup_->state().waiting)
            for (const auto& id : idsIn(text)) v.waiting.push_back(number(id));
        v.delivered = written_;
        v.signedIn = signedIn_;
        v.busy = bo_ != 0 && ds_.find(bo_) && !ds_.find(bo_)->queue.empty();
        v.turn = sup_->state().openTurn != 0;
        v.steers = view_.steers || v.turn;  // every driver of the walk's says hello with steer
        return v;
    }

    // A supervisor step of the walk's (not a message from the hub): what it wrote, then its record.
    void supStep(const std::string& op, const Output& o) {
        took(o);
        recordSplit(op);
    }

    void step(const std::string& op) {
        ++now_;
        clock_ += 1000;
        Supervisor& s = *sup_;
        std::string why;
        if (op == "send") {
            ++sentCount_;
            std::string nonce(32, '0');
            const std::string n = std::to_string(sentCount_);
            nonce.replace(32 - n.size(), n.size(), n);
            const std::string id = "nx-" + std::to_string(ada_) + "-" + nonce;
            ids_.push_back(id);
            numbers_[id] = sentCount_;
            sending_ = true;
            given_ = false;
            const auto got = hub_->sendBus(ada_, nonce, "bo", "m" + n, "message " + n, {}, why);
            sending_ = false;
            if (got != id || !why.empty()) fail("send " + n + ": " + got + " " + why);
            if (bo_ == 0) bo_ = ds_.nextId() - 1;
            if (!given_) {
                // Held: the receipt the sender is given says so.
                receipts_[sentCount_] = hub_->busDelivery(ada_, id);
                if (!receipts_[sentCount_].starts_with("QUEUED since ")) fail("held, and told " + receipts_[sentCount_]);
                push("send", observe());
            }
        } else if (op == "release") {
            const std::size_t before = view_.held.size();
            hub_->deliverHeld();
            if (view_.held.size() < before) released_ = true;
        } else if (op == "signin" || op == "signout") {
            signedIn_ = op == "signin";
            hub_->reportSignedIn("w", signedIn_);
            push(op, observe());
        } else if (op == "queue") {
            Action a;
            a.num = ++num_;
            a.kind = ActionKind::Queue;
            a.session = bo_ != 0 ? bo_ : 0;
            a.text = "later";
            if (bo_ == 0) {
                // bo has no session yet: the person's queue starts with its first message
                --num_;
                return;
            }
            if (!hub_->apply(a, &why, "w")) fail("queue: " + why);
            busy_ = true;
            push(op, observe());
        } else if (op == "drain") {
            if (!ds_.commit(bo_, {takeQueued()}, "", 0, &why)) fail("drain: " + why);
            busy_ = false;
            push(op, observe());
        } else if (op == "hello") {
            Output o = s.message(driver::Hello{1, "h", {"steer", "settled"}}, now_);
            if (s.state().openTurn != openBefore_ && o.busWritten.empty()) {
                // After a restart the first turn is the server's own, telling bo to go on (kInterruptedPrompt): it
                // carries no message, and runs to its end here; the turn after it opens with what waits.
                took(o);
                const std::uint64_t turn = s.state().openTurn;
                o = endTurn(turn);
            }
            supStep("open", o);
            if (s.phase() != Phase::Working && s.phase() != Phase::Idle) fail("hello left the driver starting");
        } else if (op == "crash") {
            supStep("wakefail", s.exited("exited with status 1", now_));
        } else if (op == "exit") {
            supStep("exit", s.exited("exited", now_));
        } else if (op == "done") {
            const std::uint64_t turn = s.state().openTurn;
            // The turn's end, then (when more waits) the next turn's opening in the same step.
            supStep("end", endTurn(turn));
        } else if (op == "restart") {
            restart();
        }
    }

    // Turn `turn` ends well: what was written into it taken, settled, done. The done's own output is returned.
    Output endTurn(std::uint64_t turn) {
        Supervisor& s = *sup_;
        std::vector<std::uint64_t> into;
        for (const auto& w : s.written()) into.push_back(w.id);
        if (!into.empty()) {
            took(s.message(driver::Queue{turn, into, {}}, now_));
            took(s.message(driver::Queue{turn, {}, {}}, now_));
        }
        took(s.message(driver::Settled{turn, false}, now_));
        openBefore_ = turn;
        return s.message(driver::Done{turn, driver::Outcome::Ok, std::nullopt, std::nullopt}, now_);
    }

    // The server restarts with bo's turn open: what the store holds is opened again under a new hub, and bo's
    // supervisor is made again over its state as committed (committed_), as Drivers::startSession makes it:
    // Hub::cutTurnMail and Hub::putBack first, then the supervisor, which cuts the turn.
    void restart() {
        ++restarts_;
        DriverState state = committed_;
        std::string why;
        hub_.reset();
        if (!ds_.open(fs_, "store", &why, {})) fail("open again: " + why);
        hub_.emplace(ds_, Limits{}, &driver_);
        hub_->useAccounts(registry_, nullptr);
        hub_->goalsWith([this] { return clock_; });
        hub_->reportSignedIn("w", signedIn_);
        if (!keepCut_) {
            const auto cut = hub_->cutTurnMail(bo_, state);
            if (!cut) fail("the store refused a step of the cut turn");
            std::vector<std::string> replay;
            for (const auto& c : *cut) replay.push_back(Hub::replayPrompt(c.prompt));
            Hub::putBack(state, replay, isServerPrompt);
        }
        Output o;
        sup_.emplace(config(), state, now_, &o);
        took(o);
        // What the code put back waits again: no longer written in a turn, until a turn writes it again.
        std::set<std::size_t> back;
        for (const auto& text : sup_->state().waiting)
            for (const auto& id : idsIn(text)) back.insert(number(id));
        std::erase_if(written_, [&](std::size_t m) { return back.contains(m); });
        writtenBefore_ = written_.size();
        openBefore_ = sup_->state().openTurn;
        restarted_ = true;
        push("restart", observe());
    }

    friend class Driver;

    Rng rng_;
    bool untracked_;
    bool keepCut_;
    bool forgetStamp_;
    Driver driver_;
    store::MemFs fs_;
    DurableStore ds_;
    accounts::Registry registry_;
    std::optional<Hub> hub_;
    std::optional<Supervisor> sup_;
    std::uint64_t clock_ = 1764590587123;
    Millis now_ = 1000;
    std::uint64_t num_ = 0;
    SessionId ada_ = 0, bo_ = 0;
    bool signedIn_ = false, busy_ = false, startSignedIn_ = false;
    bool sending_ = false, given_ = false;
    std::size_t sentCount_ = 0, turns_ = 0;
    std::vector<std::string> ids_;
    std::map<std::string, std::size_t> numbers_;
    std::map<std::size_t, std::string> receipts_, stamps_;
    std::set<std::size_t> failedSeen_;
    std::vector<std::size_t> written_;
    std::size_t writtenBefore_ = 0;
    std::uint64_t openBefore_ = 0;
    Output pending_;
    DriverState committed_;     // the supervisor's state as the store would hold it, with the open turn's messages
    std::string giving_;
    bool pendingBus_ = false;
    View view_;
    std::vector<std::string> trace_;
    bool released_ = false, batched_ = false, steered_ = false, wakeFailed_ = false, restarted_ = false;
    std::size_t restarts_ = 0;
};

std::vector<SessionChange> Driver::prepareBus(SessionId id, const std::string& prompt, std::string& why) {
    why.clear();
    return walk_.prepareBus(id, prompt);
}

void Driver::sent(SessionId, bool accepted) { walk_.sent(accepted); }

} // namespace

int main(int argc, char** argv) {
    const bool untracked = argc == 5 && std::strcmp(argv[4], "--faulty-untracked") == 0;
    const bool keepCut = argc == 5 && std::strcmp(argv[4], "--faulty-keepcut") == 0;
    const bool forgetStamp = argc == 5 && std::strcmp(argv[4], "--faulty-forgetstamp") == 0;
    if (argc < 4 || argc > 5 || (argc == 5 && !untracked && !keepCut && !forgetStamp)) {
        std::fprintf(stderr, "usage: bus_mail_walk <seed> <steps> <out.tla> "
                             "[--faulty-untracked | --faulty-keepcut | --faulty-forgetstamp]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    // A walk that never held, batched, steered and failed a start would pass for the wrong reason: try the seed's
    // next attempts until one does all four.
    for (std::uint64_t attempt = 0; attempt < 1000; ++attempt) {
        Walk walk(seed * 1000 + attempt, untracked, keepCut, forgetStamp);
        walk.run(steps);
        if (walk.fired()) {
            walk.write(argv[3], seed);
            return 0;
        }
    }
    std::fprintf(stderr, "bus_mail_walk: no walk from seed %llu held, batched, steered, failed a start and restarted "
                 "with a turn open in 1000 attempts\n", static_cast<unsigned long long>(seed));
    return 1;
}
