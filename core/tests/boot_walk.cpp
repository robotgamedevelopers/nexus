// The launcher's and `core install`'s walk for CoreBootTrace.tla: a root set up with a first core started good
// (not recorded: CoreBoot's Init), then in a seeded walk installs of new builds (copies of this program, each with a
// salt of its own) and launches, each build's first start following a plan (good, crash or hang; boot_core.h), any
// call stopped right after a step it reports (an install only after placing) as a process that died there. A record
// per step the code reports (boot::Observer), with what is on disk after it; a build's own `good` mark is recorded
// ("marked") just before the launcher's step that first shows it. --faulty-earlypromote also points `fallback` at
// each build as its first start begins (a launcher that promotes before the mark), which the check must reject.
#include <chrono>
#include <cstdlib>
#include <map>
#include <set>
#include <thread>

#include "boot_core.h"
#include "walk.h"

using namespace nexus::core;
namespace fs = std::filesystem;

namespace {

// Time moves only while a hanging build is waited on; otherwise a real millisecond passes and the clock stands
// still, so a build that writes its mark or exits is never cut off by the deadline.
class WalkClock : public boot::Clock {
public:
    bool hang = false;
    std::int64_t now = 0;
    std::int64_t now_ms() override { return now; }
    void sleep_ms(int ms) override {
        if (hang) {
            now += ms;
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
};

class Recorder : public boot::Observer {
public:
    std::string root;
    bool early_promote = false;
    bool faulted = false;
    std::map<std::string, int> ids;  // build id -> the model's number for it, in the order first seen
    std::set<int> known_good;
    std::vector<std::string> records;
    platform::Lock gate;  // holds boot_core from marking `good` until Step::spawnfirst is recorded

    int number(const std::string& id) {
        if (id.empty()) return 0;
        return ids.emplace(id, static_cast<int>(ids.size()) + 1).first->second;
    }
    bool has(const std::string& id, const char* name) const { return fs::exists(root + "/cores/" + id + "/" + name); }
    int link(const char* name) {
        std::string text;
        if (!platform::read_file(root + "/" + name, 64, text).ok()) return 0;
        if (!text.empty() && text.back() == '\n') text.pop_back();
        return number(text);
    }
    std::string marks(const char* name) const {
        std::string out;
        for (const auto& [id, n] : ids) {
            if (has(id, name)) out += (out.empty() ? "" : ", ") + std::to_string(n);
        }
        return "{" + out + "}";
    }
    int tried_starts(const std::string& id) const { return boot::first_starts(root, id); }
    std::string starts_seq() const {
        std::vector<int> by_num(ids.size(), 0);
        for (const auto& [id, n] : ids) {
            if (n >= 1 && static_cast<std::size_t>(n) <= by_num.size()) by_num[static_cast<std::size_t>(n - 1)] = tried_starts(id);
        }
        std::string out;
        for (std::size_t i = 0; i < by_num.size(); ++i) {
            out += (i == 0 ? "" : ", ") + std::to_string(by_num[i]);
        }
        return "<<" + out + ">>";
    }
    void emit(const std::string& op, const std::string& id, const std::string& next = "") {
        records.push_back("[op |-> \"" + op + "\", c |-> " + std::to_string(number(id)) + ", next |-> \"" + next +
                          "\", current |-> " + std::to_string(link("current")) + ", fallback |-> " +
                          std::to_string(link("fallback")) + ", good |-> " + marks("good") + ", tried |-> " +
                          marks("tried") + ", refused |-> " + marks("refused") + ", starts |-> " + starts_seq() + "]");
    }
    // A mark the running build wrote since the last record (only a build in its first start can write one): recorded
    // before the step that shows it, while the model's build still runs.
    void catch_up() {
        for (const auto& [id, n] : ids) {
            if (known_good.count(n) == 0 && has(id, "good")) {
                known_good.insert(n);
                emit("marked", id);
            }
        }
    }
    void seen(boot::Step step, const std::string& id, const char* next) override {
        static const char* names[] = {"",         "start",    "prepromote", "spawnfirst", "spawn", "seen",
                                      "exit",     "deadline", "judge",      "promote",    "place", "link",
                                      "termstop", "judgebusy"};
        if (step == boot::Step::seen || step == boot::Step::ended || step == boot::Step::deadline ||
            step == boot::Step::termstop) catch_up();
        if (step == boot::Step::start && std::string(next) == "spawnfirst") {
            if (!platform::Lock::try_acquire(root + "/walk_gate.lock", gate).ok()) std::abort();
        }
        if (early_promote && step == boot::Step::start && std::string(next) == "spawnfirst") {
            const std::string text = id + "\n";
            if (!platform::durable_replace(root + "/fallback", text.data(), text.size()).ok()) std::abort();
            faulted = true;
        }
        if (step == boot::Step::spawnfirst) {
            in_first_start = true;
            saw_spawnfirst_this_launch = true;
        }
        if (step == boot::Step::seen || step == boot::Step::termstop) in_first_start = false;
        if (step == boot::Step::judgebusy) {
            if (saw_spawnfirst_this_launch) {
                saw_judgebusy_site2 = true;
            } else {
                saw_judgebusy_site1 = true;
            }
        }
        if ((step == boot::Step::ended || step == boot::Step::deadline) && in_first_start) {
            in_first_start = false;
            if (hold_judge_lock && stop_after == 0 && !has(id, "good")) {
                (void)platform::Lock::try_acquire(root + "/cores/" + id + "/judge.lock", judge_lock);
            }
        }
        emit(names[static_cast<int>(step)], id, next);
        if (step == boot::Step::spawnfirst || step == boot::Step::ended || step == boot::Step::termstop) gate.release();
        if (step == boot::Step::termstop) {
            saw_termstop = true;
        }
        if (trigger_termstop_on_spawn && (step == boot::Step::spawn || step == boot::Step::spawnfirst)) {
            trigger_termstop_on_spawn = false;
#if !defined(_WIN32)
            ::raise(SIGTERM);
#else
            boot::request_stop();
#endif
        }
    }
    bool trigger_termstop_on_spawn = false;
    bool saw_termstop = false;
    bool hold_judge_lock = false;
    bool saw_judgebusy_site1 = false;
    bool saw_judgebusy_site2 = false;
    bool saw_spawnfirst_this_launch = false;
    bool in_first_start = false;
    platform::Lock judge_lock;
};

bool stopped(const platform::Status& s) { return s.what.rfind("stopped after step", 0) == 0; }

}  // namespace

int main(int argc, char** argv) {
    int core = boot_core::run(argc, argv);
    if (core >= 0) return core;
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "earlypromote") return 2;
    const std::string root = fs::absolute("root").string(), builds = fs::absolute("builds").string();
    fs::remove_all(root);
    fs::remove_all(builds);
    fs::create_directories(builds);
    auto fail = [](const char* what, const platform::Status& s) {
        std::fprintf(stderr, "%s: %s\n", what, s.what.c_str());
        return 1;
    };

    // The first core, set up at home: installed and started good.
    std::string first;
    platform::ExitStatus ended;
    WalkClock clock;
    boot::LaunchOptions options;
    options.deadline_ms = 50;
    options.poll_ms = 5;
    if (!boot_core::copy_of_self(builds + "/0", "0")) return 1;
    platform::Status s = boot::install(root, builds + "/0", first);
    if (!s.ok()) return fail("install the first core", s);
    if (!boot_core::set_plan(root, "good")) return 1;
    if (!(s = boot::launch(root, clock, options, ended)).ok()) return fail("the first core's first start", s);

    if (!(s = platform::durable_replace(root + "/walk_gate", "1", 1)).ok()) return fail("create walk_gate", s);
    Recorder recorder;
    recorder.root = root;
    recorder.early_promote = args.faulty == "earlypromote";
    recorder.known_good.insert(recorder.number(first));
    recorder.emit("init", first);
    walk::Random random(args.seed);
    int installs = 0, deaths = 0;
    boot::install_stop_signals();
    static const char* plans[] = {"good", "crash", "hang"};
    auto current_id = [&]() {
        std::string text;
        if (!platform::read_file(root + "/current", 64, text).ok()) return std::string{};
        if (!text.empty() && text.back() == '\n') text.pop_back();
        return text;
    };
    auto can_judge_busy = [&](const std::string& cid) {
        return !cid.empty() && !recorder.has(cid, "good") && !recorder.has(cid, "refused");
    };
    while (static_cast<int>(recorder.records.size()) - 1 < args.steps || (recorder.early_promote && !recorder.faulted)) {
        const std::string cur = current_id();
        const int cur_starts = cur.empty() ? 0 : boot::first_starts(root, cur);
        const bool need_site1 = !recorder.early_promote && recorder.saw_termstop && !recorder.saw_judgebusy_site1;
        const bool need_site2 = !recorder.early_promote && recorder.saw_termstop && recorder.saw_judgebusy_site1 && !recorder.saw_judgebusy_site2;
        const bool need_install_for_judgebusy =
            installs < 8 && ((need_site1 && !can_judge_busy(cur)) || (need_site2 && (!can_judge_busy(cur) || cur_starts >= 3)));
        const bool setup_done = recorder.early_promote || (recorder.saw_termstop && recorder.saw_judgebusy_site1 && recorder.saw_judgebusy_site2);
        if ((need_install_for_judgebusy || (setup_done && random.below(10) < 3)) && installs < 8) {
            const std::string path = builds + "/" + std::to_string(++installs);
            if (!boot_core::copy_of_self(path, std::to_string(installs))) return 1;
            recorder.stop_after = (!recorder.early_promote && !need_install_for_judgebusy && random.below(4) == 0) ? 1 : 0;  // die after placing
            std::string id;
            s = boot::install(root, path, id, &recorder);
            if (stopped(s)) {
                recorder.emit("idie", id);
                ++deaths;
            } else if (!s.ok()) {
                return fail("install", s);
            }
        } else {
            const bool force_site1_cut = need_site1 && can_judge_busy(cur) && cur_starts < 3;
            const bool force_site1_busy = need_site1 && can_judge_busy(cur) && cur_starts >= 3;
            const bool force_site2_busy = need_site2 && can_judge_busy(cur) && cur_starts < 3;
            const bool force_judgebusy = force_site1_busy || force_site2_busy;
            const char* plan = (!recorder.early_promote && !recorder.saw_termstop)
                                   ? "hang"
                                   : ((force_site1_cut || force_judgebusy) ? "crash" : plans[random.below(3)]);
            if (!boot_core::set_plan(root, plan)) return 1;
            clock.hang = std::string(plan) == "hang";
            const bool do_termstop = (!recorder.early_promote && !recorder.saw_termstop && std::string(plan) == "hang");
            const bool try_judgebusy = force_judgebusy || (!recorder.early_promote && !do_termstop && !force_site1_cut && random.below(5) == 0);
            recorder.stop_after = force_site1_cut
                                      ? 1
                                      : ((do_termstop || try_judgebusy) ? 0 : (random.below(5) == 0 ? 1 + static_cast<int>(random.below(6)) : 0));
            recorder.trigger_termstop_on_spawn = do_termstop;
            recorder.hold_judge_lock = try_judgebusy && recorder.stop_after == 0;
            recorder.in_first_start = false;
            recorder.saw_spawnfirst_this_launch = false;
            if (recorder.hold_judge_lock && can_judge_busy(cur) && cur_starts >= 3) {
                (void)platform::Lock::try_acquire(root + "/cores/" + cur + "/judge.lock", recorder.judge_lock);
            }
            const bool had_termstop_before = recorder.saw_termstop;
            s = boot::launch(root, clock, options, ended, &recorder);
            boot::clear_stop_signal();
            recorder.trigger_termstop_on_spawn = false;
            recorder.hold_judge_lock = false;
            recorder.in_first_start = false;
            recorder.saw_spawnfirst_this_launch = false;
            recorder.judge_lock.release();
            recorder.gate.release();
            if (!had_termstop_before && recorder.saw_termstop) {
                ++deaths;
            }
            if (recorder.faulted) break;  // the planted fault is in the trace; what follows it is not the code's
            if (stopped(s)) {
                recorder.catch_up();
                recorder.emit("die", "");
                ++deaths;
            } else if (!s.ok()) {
                return fail("launch", s);
            }
        }
    }
    if (!recorder.early_promote && (!recorder.saw_termstop || !recorder.saw_judgebusy_site1 || !recorder.saw_judgebusy_site2)) return 1;
    const std::string bounds = "TraceCores == 1.." + std::to_string(recorder.ids.size()) +
                               "\nTraceMaxCrashes == " + std::to_string(deaths + 1) + "\n";
    return walk::write(args.out, "CoreBootTraceData", recorder.records, bounds) ? 0 : 1;
}
