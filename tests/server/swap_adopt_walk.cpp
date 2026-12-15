// The swap record's trace walk (models/SwapAdoptTrace.tla): the real Drivers (src/server/drivers.h swappable,
// swapSessions, adopt) over the in-memory rig (drivers_swap_rig.h), driven by a seeded random walk over two sessions of
// one AI: a prompt starts a session's driver, a session is archived (a close that says "archive") with its driver alive
// or not, an ending driver exits, and a swap is taken when the drivers say it is a swap point. At the swap the record
// goes through its text, an entry with a driver may have its reader state spoiled (bad), and the image swapped to
// adopts it or refuses it for a reason of its own, when the build before is exec'd back with the same record; an image
// that refuses it is followed by the build before, and one that cannot take it either ends every driver (the walk stops
// there). Each step's state is written for TLC to check against SwapAdopt.tla.
//
//   swap_adopt_walk <seed> <steps> <out.tla> [--faulty-record-closed | --faulty-all-or-none | --faulty-closed-live |
//                                             --faulty-dropped-idle]
//
// Each --faulty-* plants that fault in the drivers (Drivers::Options::SwapFault), and TLC must reject its trace.

#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "drivers_swap_rig.h"

using namespace swap_rig;

namespace {

struct State {
    bool open[2] = {true, true};
    bool slot[2] = {false, false};
    std::string proc[2] = {"none", "none"};
    std::string img = "serving";
    std::vector<int> record;
    std::vector<int> bad;
    bool orphan = false;
    bool cut = false;
    bool stranded = false;
};

std::string b(bool v) { return v ? "TRUE" : "FALSE"; }

std::string set(const std::vector<int>& v) {
    std::string s = "{";
    for (std::size_t i = 0; i < v.size(); ++i) s += (i ? ", " : "") + std::to_string(v[i]);
    return s + "}";
}

std::string record(const State& s) {
    return "[open |-> <<" + b(s.open[0]) + ", " + b(s.open[1]) + ">>, slot |-> <<" + b(s.slot[0]) + ", " +
           b(s.slot[1]) + ">>, proc |-> <<\"" + s.proc[0] + "\", \"" + s.proc[1] + "\">>, img |-> \"" + s.img +
           "\", record |-> " + set(s.record) + ", bad |-> " + set(s.bad) + ", orphan |-> " + b(s.orphan) +
           ", cut |-> " + b(s.cut) + ", spoiled |-> FALSE, stranded |-> " + b(s.stranded) + "]";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: swap_adopt_walk <seed> <steps> <out.tla> [--faulty-record-closed | "
                             "--faulty-all-or-none | --faulty-closed-live]\n");
        return 2;
    }
    const unsigned seed = static_cast<unsigned>(std::stoul(argv[1]));
    const std::size_t steps = std::stoul(argv[2]);
    Drivers::Options::SwapFault fault = Drivers::Options::SwapFault::None;
    std::string faultName;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-record-closed") == 0) fault = Drivers::Options::SwapFault::RecordClosed;
        else if (std::strcmp(argv[i], "--faulty-all-or-none") == 0) fault = Drivers::Options::SwapFault::AllOrNone;
        else if (std::strcmp(argv[i], "--faulty-closed-live") == 0) fault = Drivers::Options::SwapFault::ClosedLive;
        else if (std::strcmp(argv[i], "--faulty-dropped-idle") == 0) fault = Drivers::Options::SwapFault::DroppedIdle;
        else {
            std::fprintf(stderr, "swap_adopt_walk: unknown flag %s\n", argv[i]);
            return 2;
        }
        faultName = argv[i] + 2;
    }
    std::mt19937 rng(seed);
    auto coin = [&](unsigned in) { return rng() % in == 0; };

    store::MemFs fs;
    FakeHost host;
    auto image = std::make_unique<Image>();
    image->swapFault = fault;
    std::string why;
    std::uint64_t num = 0;
    auto act = [&](sync::Action a) {
        a.num = ++num;
        std::string w;
        const bool ok = image->hub->apply(a, &w, "window");
        bool changed = false;
        (void)image->drivers->serve(kNow, &changed);
        return ok;
    };
    if (!image->open(fs, host, nullptr, &why)) {
        std::fprintf(stderr, "swap_adopt_walk: the image does not open: %s\n", why.c_str());
        return 1;
    }
    sync::Action ensure;
    ensure.kind = sync::ActionKind::Ensure;
    ensure.aiName = "ada";
    act(ensure);
    sync::Action create;
    create.kind = sync::ActionKind::Create;
    create.aiName = "ada";
    act(create);
    const std::vector<sync::SessionId> ids = image->store->ids();
    if (ids.size() != 2) {
        std::fprintf(stderr, "swap_adopt_walk: two sessions wanted, %zu made\n", ids.size());
        return 1;
    }

    State s;
    // The state as the code holds it: open from the store, slot and proc from the drivers.
    auto read = [&] {
        for (int i = 0; i < 2; ++i) {
            s.open[i] = image->store->find(ids[i]) != nullptr;
            s.slot[i] = image->drivers->supervisor(ids[i]) != nullptr;
            const pid_t pid = image->drivers->pid(ids[i]);
            s.proc[i] = pid <= 0 ? "none" : s.open[i] ? "live" : "ending";
        }
    };
    std::vector<std::string> trace{record(s)};
    auto snap = [&] {
        if (trace.size() < steps && record(s) != trace.back()) trace.push_back(record(s));
    };

    while (trace.size() < steps && s.img != "down") {
        const int i = static_cast<int>(rng() % 2);
        const sync::SessionId id = ids[i];
        // Prompts most often, then exits, archives and swaps: a walk keeps sessions open long enough to swap around them.
        const unsigned c = rng() % 10;
        switch (c < 4 ? 0 : c < 5 ? 1 : c < 7 ? 2 : 3) {
        case 0: {   // a prompt starts the driver: its hello and credential let it work
            // Not while a driver is ending: the serve that starts this one would collect that one too, two steps in one.
            if (!s.open[i] || s.proc[i] != "none" || s.proc[0] == "ending" || s.proc[1] == "ending") break;
            sync::Action send;
            send.kind = sync::ActionKind::Send;
            send.session = id;
            send.text = "prompt " + std::to_string(trace.size());
            act(send);
            const pid_t pid = image->drivers->pid(id);
            if (pid <= 0) break;
            host.find(pid)->out += driver::encode(driver::Hello{1, image->harness, {"limit"}}).line;
            host.find(pid)->out += driver::encode(driver::Credential{driver::Billing::Subscription, "max"}).line;
            bool changed = false;
            (void)image->drivers->serve(kNow, &changed);
            read();
            snap();
            break;
        }
        case 1: {   // the archive
            // Not while another driver is ending: the fake's ended driver is gone at its close, so one serve would
            // collect both, two exits in one step.
            if (!s.open[i] || s.proc[0] == "ending" || s.proc[1] == "ending") break;
            sync::Action close;
            close.kind = sync::ActionKind::Close;
            close.session = id;
            close.text = "archive";
            close.num = ++num;
            std::string w;
            (void)image->hub->apply(close, &w, "window");
            read();
            snap();
            break;
        }
        case 2: {   // an ending driver exits and is collected
            if (s.proc[i] != "ending") break;
            host.find(image->drivers->pid(id))->alive = false;
            bool changed = false;
            (void)image->drivers->serve(kNow, &changed);
            read();
            snap();
            break;
        }
        default: {  // the swap, at a swap point
            std::string w;
            if (!image->drivers->swappable(&w)) break;
            SwapRecord rec;
            rec.from = std::string(64, 'a');
            rec.binary = "/s/builds/a/bin/nexus-server";
            rec.storeLock = 3;
            rec.dir = 4;
            rec.sessions = image->drivers->swapSessions();
            SwapRecord back;
            if (!decodeSwapRecord(encodeSwapRecord(rec), &back, &w)) {
                std::fprintf(stderr, "swap_adopt_walk: the record does not read back: %s\n", w.c_str());
                return 1;
            }
            std::vector<SwapSession> sessions = back.sessions;
            s.record.clear();
            s.bad.clear();
            for (SwapSession& e : sessions) {
                const int k = e.id == ids[0] ? 1 : 2;
                s.record.push_back(k);
                if (e.process && coin(4)) {
                    e.process->reader.lineNumber = 0;   // a reader state no driver's output could leave
                    s.bad.push_back(k);
                }
            }
            std::sort(s.record.begin(), s.record.end());
            std::sort(s.bad.begin(), s.bad.end());
            for (int k = 0; k < 2; ++k) {
                if (s.proc[k] != "none" && std::find(s.record.begin(), s.record.end(), k + 1) == s.record.end())
                    s.orphan = true;
            }
            std::vector<pid_t> pids;
            for (sync::SessionId sid : ids)
                if (image->drivers->pid(sid) > 0) pids.push_back(image->drivers->pid(sid));
            image->vanish(host);
            s.img = "exec";
            snap();
            // The image swapped to refuses it for a reason of its own (its formats, the exec) now and then; else it
            // adopts. Refused, by itself or by adopt, the build before is exec'd back with the same record.
            bool adopted = false;
            for (const char* at : {"exec", "back"}) {
                if (std::strcmp(at, "back") == 0) {
                    s.img = "back";
                    snap();
                } else if (coin(5)) {
                    continue;
                }
                image = std::make_unique<Image>();
                image->swapFault = fault;
                std::string aw;
                if (image->open(fs, host, &sessions, &aw)) {
                    adopted = true;
                    break;
                }
                image->vanish(host);
            }
            if (adopted) {
                // A spoiled entry's session, still open, is started again (Drivers::endDropped through startSession):
                // stranded when it has no supervisor.
                for (int k : s.bad) {
                    if (s.open[k - 1] && image->drivers->supervisor(ids[k - 1]) == nullptr) s.stranded = true;
                }
                s.img = "serving";
                s.record.clear();
                s.bad.clear();
                read();
                snap();
                // A driver started again for a recovered turn: its hello and credential, so it works (no step of the
                // model: it is live already).
                for (sync::SessionId sid : ids) {
                    const pid_t pid = image->drivers->pid(sid);
                    if (pid > 0 && image->drivers->supervisor(sid)->phase() == Phase::Starting && host.find(pid)) {
                        host.find(pid)->out += driver::encode(driver::Hello{1, image->harness, {"limit"}}).line;
                        host.find(pid)->out +=
                            driver::encode(driver::Credential{driver::Billing::Subscription, "max"}).line;
                    }
                }
                bool changed = false;
                (void)image->drivers->serve(kNow, &changed);
                read();
                snap();
                break;
            }
            // Neither takes it: the server ends, and every driver with it.
            for (int k = 0; k < 2; ++k) {
                const bool named = std::find(s.record.begin(), s.record.end(), k + 1) != s.record.end();
                const bool spoiled = std::find(s.bad.begin(), s.bad.end(), k + 1) != s.bad.end();
                if (named && !spoiled && s.open[k] && s.proc[k] == "live") s.cut = true;
            }
            for (pid_t pid : pids) host.killGroup(pid, SIGKILL);
            for (int k = 0; k < 2; ++k) {
                s.proc[k] = "none";
                s.slot[k] = false;
            }
            s.img = "down";
            s.record.clear();
            s.bad.clear();
            snap();
            break;
        }
        }
    }

    std::ofstream out(argv[3]);
    if (!out) {
        std::fprintf(stderr, "swap_adopt_walk: cannot write %s\n", argv[3]);
        return 1;
    }
    out << "---- MODULE SwapAdoptTraceData ----\n";
    out << "\\* swap_adopt_walk seed " << seed << ", " << trace.size() << " records"
        << (faultName.empty() ? std::string() : ", " + faultName) << ".\n";
    out << "Trace == <<\n";
    for (std::size_t k = 0; k < trace.size(); ++k) out << "  " << trace[k] << (k + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    std::printf("swap_adopt_walk: seed %u, %zu records\n", seed, trace.size());
    return 0;
}
