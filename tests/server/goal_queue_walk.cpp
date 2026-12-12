// Feed the real supervisor, recording its Send/Steer lines and sparse provenance at every step.
// All user inputs have identical bytes; only the explicit goal bit distinguishes them.
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "driver/protocol.h"
#include "fake_mosh.h"
#include "server/durable.h"
#include "server/swap_record.h"

namespace {
using namespace nexus;
using namespace nexus::server;
using namespace nexus::driver;

constexpr unsigned cap = 4;
const std::string text = "/goal clear";
const std::string join = "\n\n";
const char* tf(bool b) { return b ? "TRUE" : "FALSE"; }

[[noreturn]] void fail(const std::string& why) {
    std::cerr << "goal_queue_walk: " << why << '\n';
    std::exit(1);
}

std::string seq(const std::vector<std::string>& xs) {
    std::ostringstream out;
    out << "<<";
    for (std::size_t i = 0; i < xs.size(); ++i) out << (i ? "," : "") << xs[i];
    return out.str() + ">>";
}

std::string item(std::string_view bytes, bool marked) {
    unsigned parts = 1;
    const bool interrupt = bytes == kInterruptedPrompt;
    if (!interrupt) {
        std::size_t at = 0;
        while (true) {
            if (bytes.compare(at, text.size(), text) != 0) fail("unexpected driver prompt");
            at += text.size();
            if (at == bytes.size()) break;
            if (bytes.compare(at, join.size(), join) != 0) fail("unexpected join delimiter");
            at += join.size();
            ++parts;
        }
    }
    return "[parts |-> " + std::to_string(parts) + ",goal |-> " + tf(marked) + ",interrupt |-> " + tf(interrupt) + "]";
}

std::string markedQueue(const std::vector<std::string>& prompts, const std::vector<std::uint64_t>& marks) {
    std::vector<std::string> groups;
    std::size_t mark = 0;
    for (std::size_t i = 0; i < prompts.size(); ++i) {
        const bool marked = mark < marks.size() && marks[mark] == i;
        if (marked) ++mark;
        groups.push_back(item(prompts[i], marked));
    }
    if (mark != marks.size()) fail("goal indices are duplicated, unsorted or out of bounds");
    return seq(groups);
}

Config config() {
    Config c;
    c.name = "stella";
    c.command = {"drv"};
    c.cwd = "/w";
    c.limited = false;
    c.maxEntryBytes = 32 * 1024;
    return c;
}

struct Action { std::string op; unsigned arg = 0; };

class Walk {
public:
    Walk(std::uint64_t seed, bool faulty, std::ostream& out) : rng_{seed}, faulty_(faulty), out_(out) {
        Output o;
        s_.emplace(config(), sync::DriverState{}, now_, &o);
        s_->prompt(text, ++now_);
        s_->message(hello(), ++now_);
        if (s_->phase() != Phase::Working) fail("initial turn did not start");
    }

    void run(unsigned steps) {
        // Guarantee each seed hits the join boundary, subset give-back, both restoration paths
        // and an indistinguishable queued command and literal. The random suffix explores their interleavings.
        const std::vector<Action> prefix = {
            {"queue",0},{"queue",0},{"queue",1},{"queue",0},{"swap"},{"take"},{"done"},
            {"done"},{"done"},{"done"},{"reset"},
            {"steer",1},{"steer",0},{"steer",1},{"wait",0},{"swap"},{"done",2},
            {"done"},{"cold"},{"done"},{"done"},{"reset"},
            {"wait",1},{"queue",1},{"queue",0},{"take"},{"cold"},{"done"},{"done"},{"done"},{"done"}
        };
        if (steps < prefix.size()) fail("step budget too short for coverage prefix");
        for (const auto& a : prefix) step(a);
        for (std::size_t i = prefix.size(); i < steps; ++i) {
            std::vector<Action> options = {{"swap"}};
            if (!s_->state().openTurn) options.push_back({"reset"});
            else {
                const auto mask = static_cast<unsigned>(rng_.below(1U << s_->written().size()));
                options.insert(options.end(), {{"done",mask},{"done",mask},{"cold"}});
                if (s_->phase() == Phase::Working && !s_->queue().empty()) options.push_back({"take"});
                if (issued_ < cap) {
                    for (const auto* op : {"queue", "wait", "steer"})
                        for (unsigned flag : {0U, 1U}) options.push_back({op, flag});
                }
            }
            step(options[rng_.below(options.size())]);
        }
    }

private:
    Hello hello() const { return Hello{1, "codex", {"steer", "settled"}}; }

    void observe(const Output& o) {
        for (const auto& c : o.commands) {
            if (c.kind != Command::Kind::Write) continue;
            std::string_view line = c.line;
            if (line.ends_with('\n')) line.remove_suffix(1);
            const auto decoded = decodeServerMessage(line);
            if (!decoded.message) fail(decoded.error);
            if (const auto* send = std::get_if<Send>(&*decoded.message)) {
                // A cold restart of this walk interrupts a live driver. writeNext adds its
                // notice to Send only. Project it out after checking the entire block against
                // the recorded turn, leaving the actual payload and goal bit for GoalQueue.
                std::string_view body = send->prompt;
                const auto& state = s_->state();
                if (state.endedWorkTurn != 0 && state.endedWorkTurn == send->turn) {
                    const auto notice = Supervisor::endedWorkBlock(
                        state.endedWork, state.endedWorkId, state.endedWorkRepeat);
                    if (send->goalCommand || notice.empty() || !body.starts_with(notice))
                        fail("ended-work notice mismatch on turn " + std::to_string(send->turn));
                    body.remove_prefix(notice.size());
                }
                wire_.push_back("[kind |-> \"send\",item |-> " + item(body, send->goalCommand) + "]");
            }
            if (const auto* steer = std::get_if<Steer>(&*decoded.message))
                wire_.push_back("[kind |-> \"steer\",item |-> " + item(steer->text, steer->goalCommand) + "]");
        }
    }

    void swap() {
        SwapProcess proc;
        proc.pid = 100;
        proc.in = 4;
        proc.out = 5;
        SwapRecord src;
        src.storeLock = 3;
        src.sessions.push_back({1, s_->snapshot(), proc});
        SwapRecord restored;
        std::string why;
        if (!decodeSwapRecord(encodeSwapRecord(src), &restored, &why)) fail(why);
        auto& snap = restored.sessions.at(0).sup;
        if (faulty_) snap.state.queuedGoals.clear();
        s_ = Supervisor::adopt(config(), std::move(snap));
    }

    void coldRestart() {
        store::MemFs fs;
        std::string why;
        {
            DurableStore ds;
            if (!ds.open(fs, "store", &why)) fail(why);
            sync::SessionInfo info;
            info.aiName = "stella";
            info.harness = "codex";
            std::vector<sync::SessionChange> changes = {sync::infoChange(info)};
            for (const auto& prompt : s_->queue()) changes.push_back({nullptr, prompt});
            changes.push_back({nullptr, {}, s_->state()});
            if (!ds.commit(1, changes, "", 0, &why)) fail(why);
        }
        fs.crash(fs.plan_all(false));
        DurableStore recovered;
        if (!recovered.open(fs, "store", &why)) fail(why);
        const auto* session = recovered.find(1);
        if (!session) fail("committed session missing after reopen");
        Output boot;
        s_.emplace(config(), session->driver, now_, &boot, session->queue);
        observe(boot);
        observe(s_->message(hello(), ++now_));
        if (!session->driver.driverLive || !s_->state().openTurn || s_->state().endedWorkTurn != s_->state().openTurn)
            fail("restart did not attach the ended-work notice to the resumed turn");
    }

    void finish(unsigned mask) {
        const auto turn = s_->state().openTurn;
        std::vector<std::uint64_t> all, held;
        for (const auto& w : s_->written()) {
            if (!(mask & (1U << all.size()))) held.push_back(w.id);
            all.push_back(w.id);
        }
        if (!all.empty()) {
            observe(s_->message(Queue{turn, all, {}}, ++now_));
            observe(s_->message(Queue{turn, held, {}}, ++now_));
        }
        const bool stopped = s_->phase() == Phase::Stopping;
        observe(s_->message(Settled{turn, stopped}, ++now_));
        observe(s_->message(Done{turn, stopped ? Outcome::Stopped : Outcome::Ok, std::nullopt, std::nullopt}, ++now_));
    }

    void step(const Action& a) {
        wire_.clear();
        ++now_;
        if (a.op == "queue") { ++issued_; observe(s_->queued(text, now_, a.arg != 0)); }
        else if (a.op == "wait") { ++issued_; observe(s_->prompt(text, now_, true, a.arg != 0)); }
        else if (a.op == "steer") { ++issued_; observe(s_->steer(text, now_, a.arg != 0)); }
        else if (a.op == "take") observe(s_->takeQueue(join, now_));
        else if (a.op == "done") finish(a.arg);
        else if (a.op == "swap") swap();
        else if (a.op == "cold") coldRestart();
        else if (a.op == "reset") { issued_ = 0; observe(s_->prompt(text, now_)); }
        else fail("unknown walk action");
        const auto& state = s_->state();
        std::vector<std::string> written, opened;
        for (const auto& w : s_->written()) written.push_back(item(w.text, w.goalCommand));
        if (state.openTurn) opened.push_back(item(s_->openPrompt(), state.goalTurn));
        out_ << (first_ ? "" : ",\n") << "[action |-> [op |-> \"" << a.op << "\", arg |-> " << a.arg
             << "], seen |-> [waiting |-> " << markedQueue(state.waiting, state.waitingGoals)
             << ",queued |-> " << markedQueue(s_->queue(), state.queuedGoals) << ",written |-> " << seq(written)
             << ",opened |-> " << seq(opened) << ",joining |-> " << tf(s_->joining())
             << ",stopping |-> " << tf(s_->phase() == Phase::Stopping) << ",wire |-> " << seq(wire_) << "]]";
        first_ = false;
    }

    test::Rng rng_;
    bool faulty_;
    std::ostream& out_;
    std::optional<Supervisor> s_;
    std::vector<std::string> wire_;
    Millis now_ = 1000;
    unsigned issued_ = 0;
    bool first_ = true;
};
}

int main(int argc, char** argv) {
    if (argc < 4 || argc > 5 || (argc == 5 && std::string(argv[4]) != "--faulty-unmark")) return 2;
    std::ofstream out(argv[3]);
    out << "---- MODULE GoalQueueTraceData ----\nTraceCap == " << cap << "\nTrace == <<\n";
    Walk walk(std::strtoull(argv[1], nullptr, 10), argc == 5, out);
    walk.run(static_cast<unsigned>(std::strtoul(argv[2], nullptr, 10)));
    out << "\n>>\n====\n";
    return out ? 0 : 1;
}
