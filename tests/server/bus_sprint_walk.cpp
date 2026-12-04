// The walk whose traces BusSprintMailTrace.tla checks against models/BusSprintMail.tla: mail for one AI of this server
// taken as BusInbox::receive takes it, with the code's own decisions: busAdmit (who is admitted) and SprintDesk (the
// sprint's nags counted and kept from the AI, its deals taken by the sprint helper before they are shown, one take at
// a time and once a message, and what the AI is shown when a take went well, was refused or failed). Around them, the
// walk keeps what the server keeps: the store's turns, the retained files, the bus's order and its acknowledgements,
// and a roster that lists one AI. The sprint helper is a fake runner whose takes end when the walk says, as wake would
// answer: taken (TAKEN in the deal's place), refused (nova-sprint's refusal in its place), the deal left as it was (no
// time left in wake), timed out (taken or not), or not started. A restart is a new SprintDesk, as a new server image is.
//
//   bus_sprint_walk SEED STEPS OUT.tla [--faulty-nag-turn | --faulty-show-early | --faulty-admit-other |
//                                       --faulty-drop-failed]
//
// The three messages are drawn from every mix of senders (the sprint, a roster AI, an unlisted sender, a name with '/')
// and of the sprint's lines (a deal, a nag, another notice). A step is one of: a pass over the oldest message (the
// server asking BusInbox::receive), its acknowledgement once admitted, a take ending, a restart. After STEPS every take
// ends and the passes run until every message is acknowledged. The faulty walks are what the spec must reject: a nag
// shown as a turn (nag-turn), a deal shown while its take runs (show-early), an unlisted sender shown (admit-other), a
// failed take acknowledged with nothing shown (drop-failed).
#include "server/bus_sprint.h"

#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using nexus::Command;
using nexus::CommandResult;
using nexus::server::BusAdmit;
using nexus::server::BusMessage;
using nexus::server::SprintDesk;

namespace {

constexpr int kN = 3;
constexpr int kMaxRestarts = 1;
const std::string kAI = "bob";
const std::string kDir = "/w/bob";

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

std::string tlaString(const std::string& s) { return "\"" + s + "\""; }

std::string esc(const std::string& field) {
    std::string out;
    for (const char c : field) {
        if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out += c;
    }
    return out;
}

std::vector<std::string> linesOf(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) lines.push_back(line);
    return lines;
}

struct Mail {
    std::string from; // the model's: sprint, peer, stranger, slashed
    std::set<std::string> lines;
    bool operator==(const Mail&) const = default;
};

std::string idOf(int m) { return std::to_string(m) + "-0"; }

std::string dealLine(int m) {
    const std::string ref = "c" + std::to_string(m) + "@1";
    return "DEAL card=c" + std::to_string(m) + " attempt=1 kind=producer stream=s1 tier=frontier model=none epoch=7 "
           "repo=r base=b0 branch=sprint/c" + std::to_string(m) + " brief=do it; in your hand now: run nova-sprint take " +
           ref + " --epoch 7 --as " + kAI + " (acknowledges, prints the whole brief), then do it and run: nova-sprint "
           "finish " + ref + " --head <sha> --as " + kAI + " --epoch 7";
}

std::string noteLine(int m) { return "WITHDRAWN card=w" + std::to_string(m) + " reason=superseded; stop the runner and push its work"; }

std::string nagLine(int m) {
    return "NUDGE you have a new ready card. card=n" + std::to_string(m) + " dealt 40s ago is in your hand, not "
           "acknowledged; run: nova-sprint take n" + std::to_string(m) + "@1 --epoch 7 --as " + kAI;
}

// The message the bus gives for the model's message m: the sprint's lines in nova-sprint's order (its notices, then
// the nags it appends), under the subject it would give them.
BusMessage messageOf(int m, const Mail& mail) {
    if (mail.from != "sprint") {
        const std::string name = mail.from == "peer" ? "ada" : mail.from == "stranger" ? "zed" : "nexus/zed";
        return {idOf(m), name, "", "hello", "a note from " + name};
    }
    std::vector<std::string> lines;
    if (mail.lines.contains("deal")) lines.push_back(dealLine(m));
    if (mail.lines.contains("note")) lines.push_back(noteLine(m));
    if (mail.lines.contains("nag")) lines.push_back(nagLine(m));
    std::string subject = "SPRINT";
    if (mail.lines.size() == 1)
        subject = mail.lines.contains("deal") ? "DEAL" : mail.lines.contains("nag") ? "NUDGE" : "WITHDRAWN";
    std::string body;
    for (const std::string& l : lines) body += (body.empty() ? "" : "\n") + l;
    return {idOf(m), std::string(nexus::server::kSprintBusName), "", subject, body};
}

// What the AI is shown of message m, in the model's words, read from what it is shown: the sender's text, and Nexus's
// note after it (server/bus_inbox.cpp frames the two apart, sync/bus_envelope.h).
std::set<std::string> shownOf(int m, const nexus::server::SprintShown& shown) {
    std::set<std::string> s;
    bool deal = false;
    for (const std::string& line : linesOf(shown.text)) {
        if (line.starts_with("TAKEN c" + std::to_string(m) + " ")) s.insert("receipt");
        if (line.starts_with("WITHDRAWN ") || line.starts_with("a note from ")) s.insert("note");
        if (line.starts_with("NUDGE ") || line.starts_with("MERGING ")) s.insert("nag");
        if (line.starts_with("DEAL ")) deal = true;
    }
    if (contains(shown.note, "nova-sprint's answer is in its place")) s.insert("refused");
    if (contains(shown.note, "nexus could not take this deal for you (") ||
        contains(shown.note, "nova-sprint's wake had no time left"))
        s.insert("reason");
    if (deal && !s.contains("refused") && !s.contains("reason")) s.insert("deal");
    return s;
}

// The model's state, from what the code did and what the walk keeps around it.
struct State {
    std::vector<Mail> mail = std::vector<Mail>(kN + 1);
    std::deque<int> queue;
    std::set<int> ready, acked, store, retained, took;
    std::map<int, std::set<std::string>> shown;
    int deskId = 0;
    std::string run = "idle", out = "none";
    std::uint64_t nags = 0;
    int restarts = 0;

    bool operator==(const State&) const = default;

    std::string tla() const {
        std::ostringstream o;
        const auto set = [&](const std::set<int>& s) {
            o << "{";
            bool comma = false;
            for (int n : s) {
                o << (comma ? ", " : "") << n;
                comma = true;
            }
            o << "}";
        };
        const auto words = [&](const std::set<std::string>& s) {
            o << "{";
            bool comma = false;
            for (const std::string& w : s) {
                o << (comma ? ", " : "") << tlaString(w);
                comma = true;
            }
            o << "}";
        };
        o << "[mail |-> <<";
        for (int m = 1; m <= kN; ++m) {
            o << (m > 1 ? ", " : "") << "[from |-> " << tlaString(mail[m].from) << ", lines |-> ";
            words(mail[m].lines);
            o << "]";
        }
        o << ">>, queue |-> <<";
        for (std::size_t i = 0; i < queue.size(); ++i) o << (i ? ", " : "") << queue[i];
        o << ">>, ready |-> ";
        set(ready);
        o << ", acked |-> ";
        set(acked);
        o << ", store |-> ";
        set(store);
        o << ", shown |-> <<";
        for (int m = 1; m <= kN; ++m) {
            if (m > 1) o << ", ";
            const auto it = shown.find(m);
            words(it == shown.end() ? std::set<std::string>{} : it->second);
        }
        o << ">>, retained |-> ";
        set(retained);
        o << ", desk |-> [id |-> " << deskId << ", run |-> " << tlaString(run) << ", out |-> " << tlaString(out) << "]";
        o << ", took |-> ";
        set(took);
        o << ", nags |-> " << nags << ", restarts |-> " << restarts << "]";
        return o.str();
    }
};

// How the fake helper's wake ends a take: as wake answers, or as the helper fails.
enum class Ending { Taken, Refused, Cut, TimedOut, NotStarted };

struct Walk {
    std::mt19937 rng;
    std::string faulty;
    State s;
    std::unique_ptr<SprintDesk> desk;
    std::uint64_t nagsBefore = 0; // counted by the desks of the servers before this one
    std::deque<std::pair<std::function<CommandResult()>, std::promise<CommandResult>>> held;
    Ending ending = Ending::Taken;
    bool tookAnyway = false; // a take timed out, or cut by its server's end, that took its deal all the same
    std::ostringstream trace;
    State last;
    bool any = false;

    Walk(unsigned seed, std::string f) : rng(seed), faulty(std::move(f)) {
        static const char* senders[] = {"sprint", "peer", "stranger", "slashed"};
        for (int m = 1; m <= kN; ++m) {
            Mail& mail = s.mail[m];
            mail.from = senders[pick(4)];
            if (mail.from != "sprint") {
                mail.lines = {"note"};
                continue;
            }
            const int bits = 1 + pick(7);
            if (bits & 1) mail.lines.insert("deal");
            if (bits & 2) mail.lines.insert("nag");
            if (bits & 4) mail.lines.insert("note");
        }
        if (faulty == "nag-turn") s.mail[1] = {"sprint", {"nag"}};
        if (faulty == "show-early" || faulty == "drop-failed") s.mail[1] = {"sprint", {"deal"}};
        if (faulty == "admit-other") s.mail[1] = {"stranger", {"note"}};
        for (int m = 1; m <= kN; ++m) s.queue.push_back(m);
        start();
        emit();
    }

    int pick(int n) { return std::uniform_int_distribution<int>(0, n - 1)(rng); }

    // A server's desk: the fake helper answers as `ending` says, when the walk ends the take.
    void start() {
        desk = std::make_unique<SprintDesk>(
            "/b/nexus-sprint", "/srv/services.json",
            [this](const Command&, int, std::string_view) { return answer(); },
            [this](std::function<CommandResult()> job) {
                held.emplace_back(std::move(job), std::promise<CommandResult>());
                return held.back().second.get_future();
            });
    }

    // wake's answer for the message whose take runs: its line, the deal's line replaced as `ending` says.
    CommandResult answer() {
        CommandResult r;
        if (ending == Ending::TimedOut) {
            r.end = CommandResult::End::TimedOut;
            return r;
        }
        if (ending == Ending::NotStarted) {
            r.end = CommandResult::End::NotStarted;
            return r;
        }
        const int m = s.deskId;
        const BusMessage message = messageOf(m, s.mail[m]);
        std::string body;
        for (const std::string& line : linesOf(nexus::server::sortSprintMail(message.subject, message.body).body)) {
            std::string out = line;
            if (line.starts_with("DEAL ") && ending == Ending::Taken)
                out = "TAKEN c" + std::to_string(m) + " repo=r base=b0 branch=sprint/c" + std::to_string(m) +
                      " deadline=3600s forge=none\nthe brief";
            if (line.starts_with("DEAL ") && ending == Ending::Refused)
                out = "REFUSED take c" + std::to_string(m) + "@1: the card is not in your hand";
            body += (body.empty() ? "" : "\n") + out;
        }
        r.end = CommandResult::End::Exited;
        r.out = esc(message.id) + "\tsprint\t-\t" + esc(message.subject) + "\t" + esc(body) + "\n";
        return r;
    }

    void emit() {
        s.nags = nagsBefore + desk->nags(kAI);
        require(desk->taking(kAI) == (s.deskId == 0 ? std::string() : idOf(s.deskId)),
                "the desk's take is not the one the walk started");
        if (any && s == last) return;
        trace << (any ? ",\n" : "") << s.tla();
        last = s;
        any = true;
    }

    void show(int m, std::set<std::string> what) {
        s.store.insert(m);
        s.shown[m] = std::move(what);
        s.ready.insert(m);
    }

    // One pass of BusInbox::receive over the oldest message, as the server makes it.
    void pass() {
        if (s.queue.empty() || s.ready.contains(s.queue.front())) return;
        const int m = s.queue.front();
        const BusMessage message = messageOf(m, s.mail[m]);
        const BusAdmit admit = nexus::server::busAdmit(message.from, s.retained.contains(m));
        const bool listed = admit == BusAdmit::Roster && message.from == "ada"; // the roster lists ada alone
        if (admit == BusAdmit::Filter || (admit == BusAdmit::Roster && !listed)) {
            if (faulty == "admit-other" && admit == BusAdmit::Roster) {
                show(m, shownOf(m, {message.body, ""}));
                return emit();
            }
            s.retained.insert(m);
            s.ready.insert(m);
            return emit();
        }
        if (s.store.contains(m)) {
            s.ready.insert(m);
            return emit();
        }
        if (admit == BusAdmit::Roster) {
            show(m, shownOf(m, {message.body, ""}));
            return emit();
        }
        nexus::server::SprintShown shown;
        const std::size_t before = held.size();
        switch (desk->receive(kAI, kDir, message, &shown)) {
        case SprintDesk::Step::Quiet:
            if (faulty == "nag-turn") show(m, shownOf(m, {message.body, ""}));
            else s.ready.insert(m);
            return emit();
        case SprintDesk::Step::Wait:
            if (held.size() > before) {
                s.deskId = m;
                s.run = "running";
                s.out = "none";
            }
            if (faulty == "show-early" && s.deskId == m && s.run == "running")
                show(m, shownOf(m, {nexus::server::sortSprintMail(message.subject, message.body).body, ""}));
            return emit();
        case SprintDesk::Step::Show:
            require(held.size() == before, "a take started for a message shown at once");
            if (faulty == "drop-failed" && contains(shown.note, "could not take")) s.ready.insert(m);
            else show(m, shownOf(m, shown));
            return emit();
        }
    }

    void flush() {
        if (s.queue.empty() || !s.ready.contains(s.queue.front())) return;
        const int m = s.queue.front();
        s.queue.pop_front();
        s.ready.erase(m);
        s.acked.insert(m);
        emit();
    }

    // The take that runs ends as `e` says.
    void end(Ending e) {
        if (held.empty()) return;
        ending = e;
        auto [job, promise] = std::move(held.front());
        held.pop_front();
        promise.set_value(job());
        s.run = "ended";
        s.out = e == Ending::Taken ? "taken" : e == Ending::Refused ? "refused" : "failed";
        if (e == Ending::Taken || (e == Ending::TimedOut && pick(2) == 0)) s.took.insert(s.deskId);
        emit();
    }

    Ending anyEnding() { return static_cast<Ending>(pick(5)); }

    // The server ends and another starts: its desk goes; a take that ran on may have taken its deal.
    void restart() {
        if (s.restarts >= kMaxRestarts) return;
        if (!held.empty() && pick(2) == 0) s.took.insert(s.deskId);
        held.clear();
        nagsBefore += desk->nags(kAI);
        s.restarts += 1;
        s.ready.clear();
        s.deskId = 0;
        s.run = "idle";
        s.out = "none";
        start();
        emit();
    }

    void step() {
        switch (pick(9)) {
        case 0: case 1: case 2: case 3: pass(); break;
        case 4: case 5: flush(); break;
        case 6: case 7: end(anyEnding()); break;
        default: if (pick(4) == 0) restart(); break;
        }
    }

    void run(int steps) {
        if (faulty == "drop-failed") {
            pass();
            end(Ending::NotStarted);
            pass();
            flush();
        } else if (!faulty.empty()) {
            pass();
        }
        for (int i = 0; i < steps; ++i) step();
        // The end: every take ends, and the passes run until every message is acknowledged.
        for (int i = 0; i < 100 && !s.queue.empty(); ++i) {
            end(anyEnding());
            pass();
            flush();
        }
        require(s.queue.empty(), "a message was never acknowledged");
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4 || argc > 5) {
        std::fprintf(stderr, "usage: bus_sprint_walk SEED STEPS OUT.tla [--faulty-nag-turn|--faulty-show-early|"
                             "--faulty-admit-other|--faulty-drop-failed]\n");
        return 2;
    }
    std::string faulty;
    if (argc == 5) {
        const std::string flag = argv[4];
        for (const char* f : {"nag-turn", "show-early", "admit-other", "drop-failed"})
            if (flag == std::string("--faulty-") + f) faulty = f;
        if (faulty.empty()) {
            std::fprintf(stderr, "bus_sprint_walk: unknown flag %s\n", flag.c_str());
            return 2;
        }
    }
    try {
        Walk walk(static_cast<unsigned>(std::atoi(argv[1])), faulty);
        walk.run(std::atoi(argv[2]));
        std::ofstream out(argv[3]);
        out << "---- MODULE BusSprintMailTraceData ----\nEXTENDS Naturals\n";
        out << "\\* Written by tests/server/bus_sprint_walk (seed " << argv[1] << ", steps " << argv[2]
            << (faulty.empty() ? "" : ", faulty " + faulty) << ").\n";
        out << "TraceN == " << kN << "\nTraceRestarts == " << kMaxRestarts << "\n";
        out << "Trace == <<\n" << walk.trace.str() << "\n>>\n====\n";
        out.close();
        require(out.good(), "could not write the trace");
        return 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "bus_sprint_walk: %s\n", ex.what());
        return 1;
    }
}
