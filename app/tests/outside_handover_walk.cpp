// HookPort bound to its model: a seeded random walk of the real HookPort (app/engine/outside_bus_port.h) over real files
// in a directory of the walk's own, written as HookHandoverTraceData.tla for TLC to check against
// app/engine/models/HookHandover.tla through HookHandoverTrace.tla. The walk does the helper's steps itself, one system
// call or two each, as the helper's script does them; no program runs and no time passes.
//
// --faulty-KIND sets a PortFault (readpart, answeratonce, keepunkept): each walk must then leave the model.
#include "app/bus/tests/walk.h"
#include "app/engine/outside_bus_port.h"
#include "core/platform/platform.h"

#include <cstdlib>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace nexus::app;
using namespace nexus::app::engine;

namespace {

std::string set_lit(const std::set<int>& s) {
    std::string out = "{";
    for (int m : s) out += (out.size() > 1 ? ", " : "") + std::to_string(m);
    return out + "}";
}

[[noreturn]] void die(const char* what) {
    std::fprintf(stderr, "walk: %s\n", what);
    std::exit(1);
}

void append(const fs::path& p, const std::string& text) {
    const int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0 || ::write(fd, text.data(), text.size()) != static_cast<ssize_t>(text.size())) die("cannot write");
    (void)::close(fd);
}

std::string id_of(int m) { return std::to_string(m) + "-0"; }
std::string body_of(int m) { return "the text of message " + std::to_string(m); }

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    PortFault fault = PortFault::None;
    if (args.faulty == "readpart") fault = PortFault::ReadPart;
    else if (args.faulty == "answeratonce") fault = PortFault::AnswerAtOnce;
    else if (args.faulty == "keepunkept") fault = PortFault::KeepUnkept;
    else if (!args.faulty.empty()) die("unknown fault");
    walk::Random rnd(args.seed);

    const fs::path base = fs::absolute(args.out + ".files");
    (void)nexus::core::platform::remove_tree(base.string());
    const fs::path scratch = base / "run", state_dir = base / "state";
    fs::create_directories(scratch);
    fs::create_directories(state_dir);
    const fs::path filtered = state_dir / "bus-filtered";

    std::vector<OutsideEvent> events;
    HookPort::Config cfg;
    cfg.state_dir = state_dir.string();
    cfg.inbox = "ada";
    cfg.address = "127.0.0.1:6400";
    HookPort port(cfg, [&](OutsideEvent ev) { events.push_back(std::move(ev)); });
    port.set_fault_for_test(fault);

    int msg = 0, got = 0;
    std::uint64_t number = 0;
    std::string helper = "none", want = "none", state = "none", said = "none";
    bool full = true, keeps_fail = false;
    std::set<int> placed, taken, filed, dropped;
    std::map<int, int> pipes;  // each message's pipe, opened as its helper opens it
    int cuts = 0, kept = 0, unkept = 0, replaced = 0;

    const auto dir_of = [&](int m, const char* as) { return scratch / (std::string(as) + std::to_string(m)); };
    std::vector<std::string> records;
    const auto record = [&] {
        if (const auto p = pipes.find(got); p != pipes.end() && said == "none") {
            char word[8];
            const ssize_t n = ::read(p->second, word, sizeof word);
            if (n > 0) said = word[0] == 'K' ? "yes" : "no";
        }
        std::set<int> disk;
        for (int m = 1; m <= msg; ++m) {
            if (fs::exists(kept_envelope_path(state_dir.string(), false, cfg.address, cfg.inbox, id_of(m)))) disk.insert(m);
        }
        records.push_back("[msg |-> " + std::to_string(msg) + ", helper |-> \"" + helper + "\", placed |-> " +
                          set_lit(placed) + ", got |-> " + std::to_string(got) + ", full |-> " + walk::boolean(full) +
                          ", want |-> \"" + want + "\", state |-> \"" + state + "\", said |-> \"" + said +
                          "\", taken |-> " + set_lit(taken) + ", filed |-> " + set_lit(filed) + ", disk |-> " +
                          set_lit(disk) + ", dropped |-> " + set_lit(dropped) + "]");
    };
    const auto answer = [&](bool yes, bool from_file) {
        port.answer(number, yes);
        want = yes ? "yes" : "no";
        state = "answered";
        if (yes) taken.insert(got);
        if (from_file) filed.insert(got);
    };

    record();
    while (static_cast<int>(records.size()) <= args.steps) {
        const bool unread = !placed.empty();
        switch (rnd.below(9)) {
            case 0:  // Runs
                if (helper != "none" && helper != "yes" && helper != "no" && helper != "cut") continue;
                ++msg;
                helper = "half";
                if (::mkdir(dir_of(msg, "part.").c_str(), 0700) != 0) die("mkdir");
                append(dir_of(msg, "part.") / "m", id_of(msg) + "\tmill\t-\ta subject\t");
                break;
            case 1:  // Writes
                if (helper != "half") continue;
                append(dir_of(msg, "part.") / "m", body_of(msg) + "\n");
                if (::mkfifo((dir_of(msg, "part.") / "a").c_str(), 0600) != 0) die("mkfifo");
                helper = "whole";
                break;
            case 2:  // Places: one at a time in place unread, so that each look reads one
                if (helper != "whole" || unread) continue;
                fs::rename(dir_of(msg, "part."), dir_of(msg, "in."));
                pipes[msg] = ::open((dir_of(msg, "in.") / "a").c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
                if (pipes[msg] < 0) die("the helper cannot open its pipe");
                helper = "placed";
                placed.insert(msg);
                break;
            case 3:  // Cut
                if ((helper != "half" && helper != "whole" && helper != "placed") || rnd.below(4) != 0) continue;
                helper = "cut";
                ++cuts;
                break;
            case 4:  // Reads
                if (helper != "placed" || got != msg || said == "none") continue;
                helper = said;
                if (said == "yes") dropped.insert(msg);
                break;
            case 5: {  // Loop
                if (state == "given") {
                    const unsigned what = rnd.below(3);
                    if (what == 2) {
                        port.keep(number, false);
                        want = "keep";
                        state = "asked";
                    } else {
                        answer(what == 0, false);
                    }
                } else if (state == "kept" || state == "unkept") {
                    answer(state == "kept", state == "kept");
                } else {
                    continue;
                }
                break;
            }
            default: {  // the worker looks: TakesIn, Keeps, Says
                if (!unread && want == "none" && fault != PortFault::ReadPart) continue;
                // With something new in place what was asked of the one before goes nowhere, as in the model.
                keeps_fail = rnd.below(3) == 0;
                if (keeps_fail) {
                    if (fs::exists(filtered)) fs::rename(filtered, state_dir / "aside");
                    append(filtered, "not a directory");
                }
                if (port.pass(scratch.string()) != ServerAsk::Nothing) die("the port asked for something of its own");
                if (keeps_fail) {
                    fs::remove(filtered);
                    if (fs::exists(state_dir / "aside")) fs::rename(state_dir / "aside", filtered);
                }
                bool took = false;
                if (events.empty() && (want == "yes" || want == "no")) {
                    want = "none";
                    took = true;
                }
                for (OutsideEvent& ev : events) {
                    took = true;
                    if (ev.kind == OutsideEvent::Kind::StepDone) {
                        want = "none";
                        state = ev.ok ? "kept" : "unkept";
                        ++(ev.ok ? kept : unkept);
                        continue;
                    }
                    if (state != "none" && state != "answered") ++replaced;  // the one before had no answer yet
                    number = ev.number;
                    want = "none";
                    state = "given";
                    said = "none";
                    if (ev.kind == OutsideEvent::Kind::Delivery && ev.delivery) {
                        got = std::stoi(ev.delivery->id);
                        full = full && ev.delivery->body == body_of(got) && placed.count(got) != 0;
                    } else {
                        got = msg;
                        full = false;
                    }
                    placed.erase(got);
                }
                events.clear();
                if (!took) continue;
                break;
            }
        }
        record();
    }
    for (const auto& p : pipes) (void)::close(p.second);
    (void)nexus::core::platform::remove_tree(base.string());
    // Every hazard was met.
    if (args.faulty.empty() && (cuts == 0 || kept == 0 || unkept == 0 || dropped.empty() || replaced == 0)) {
        std::fprintf(stderr, "the walk missed a step kind: cuts %d kept %d unkept %d dropped %zu replaced %d\n", cuts,
                     kept, unkept, dropped.size(), replaced);
        return 1;
    }
    return walk::write(args.out, "HookHandoverTraceData", records, "TraceMax == " + std::to_string(msg + 1) + "\n") ? 0 : 1;
}
