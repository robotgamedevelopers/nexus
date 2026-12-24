// Deterministic trace walk binding app/engine/models/EngineScriptReload.tla to the real ScriptReloader over a real
// StarlarkHost and a manual-executor AsyncJobCoordinator: no real time, no thread of its own, no socket. Its game
// tree is written under its working directory. It records the code's own state after every step; it is also a
// unit test, failing on its own checks.
//
//   engine_script_reload_walk SEED STEPS OUT.tla [--faulty-wrong-generation | --faulty-install-while-compiling]
#include "app/engine/script_reload.h"
#include "walk.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace engine = nexus::app::engine;
namespace fs = std::filesystem;
namespace sl = nexus::starlark;

namespace {

// Contents 0 and 1 compile; 2 and 3 do not (their module body fails, naming the content).
constexpr int kContents = 4;
bool content_compiles(int v) { return v < 2; }

std::string source_of(int v) {
    if (content_compiles(v)) return "def ver():\n    return " + std::to_string(v) + "\n";
    return "fail(\"bad-v" + std::to_string(v) + "\")\n";
}

[[noreturn]] void die(const std::string& why) {
    std::fprintf(stderr, "engine_script_reload_walk: %s\n", why.c_str());
    std::exit(1);
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;

    std::error_code ec;
    const fs::path root = fs::current_path() / "script_reload_tree";
    fs::remove_all(root, ec);
    const fs::path file = root / "scripts" / "tools" / "ver.star";
    fs::create_directories(file.parent_path(), ec);
    if (ec) die("cannot make " + file.parent_path().string());

    int mtime_step = 0;
    auto write_content = [&](int v) {
        {
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out << source_of(v);
            if (!out.good()) die("cannot write " + file.string());
        }
        // Every edit gets a new mtime with no sleep, so coarse filesystem clocks still see it.
        const auto t = fs::last_write_time(file, ec);
        if (ec) die("cannot stat " + file.string());
        fs::last_write_time(file, t + std::chrono::seconds(++mtime_step * 2), ec);
        if (ec) die("cannot set the mtime of " + file.string());
    };

    write_content(0);
    sl::CapabilityHost caps;
    sl::StarlarkHost host(caps);
    if (const auto boot = host.load_game_tree(root.string()); !boot.ok) die("boot load failed: " + boot.error);
    auto jobs = std::make_shared<engine::AsyncJobCoordinator>(/*manual_executor=*/true);
    engine::ScriptReloader reloader(host, root.string(), jobs);

    int tree = 0;
    int edits = 0;
    int requests = 0;
    int answered = 0;
    int loads = 0;
    bool ran = false;
    std::vector<engine::ScriptReloadAnswer> answers;

    auto served = [&]() -> int {
        const auto r = host.call("scripts/tools/ver.star", "ver", "[]");
        if (!r.ok) die("the bundle in force did not answer: " + r.error);
        return std::stoi(r.result_json);
    };
    auto error_of = [&]() -> int {
        const std::string e = host.last_error();
        if (e.empty()) return -1;
        const auto at = e.find("bad-v");
        if (at == std::string::npos || at + 5 >= e.size()) die("an error naming no content: " + e);
        return e[at + 5] - '0';
    };

    std::vector<std::string> records;
    auto emit = [&](const char* op) {
        const bool compiling = reloader.phase() == engine::ScriptReloader::Phase::compiling;
        const std::size_t job_count = jobs->running_job_count() + jobs->pending_completion_count();
        std::uint64_t gen = host.live_generation();
        if (args.faulty == "wrong-generation" && std::string(op) == "deliver") gen += 1;
        records.push_back(std::string("[op |-> \"") + op + "\", tree |-> " + std::to_string(tree) +
                          ", phase |-> \"" + (compiling ? "compiling" : "idle") + "\", again |-> " +
                          walk::boolean(reloader.look_again()) + ", jobs |-> " + std::to_string(job_count) +
                          ", waitCur |-> " + std::to_string(reloader.waiting_on_compile()) +
                          ", waitNext |-> " + std::to_string(reloader.waiting_on_next()) +
                          ", inForce |-> " + std::to_string(served()) + ", errorOf |-> " +
                          std::to_string(error_of()) + ", gen |-> " + std::to_string(gen) +
                          ", answered |-> " + std::to_string(answered) + "]");
    };
    auto compiling = [&]() { return reloader.phase() == engine::ScriptReloader::Phase::compiling; };

    auto edit = [&](int v) {
        write_content(v);
        tree = v;
        ++edits;
        emit("edit");
    };
    auto request = [&]() {
        ++requests;
        const bool now = reloader.request(engine::AsyncConnectionTag{}, [&](const engine::ScriptReloadAnswer& a) {
            ++answered;
            answers.push_back(a);
        });
        if (now) ++answered;
        emit("request");
        if (args.faulty == "install-while-compiling" && !now && !ran) {
            emit("deliver");  // An install the model refuses: the compile has not run.
        }
        return now;
    };
    auto poke = [&]() {
        (void)reloader.request();
        emit("poke");
    };
    auto worker_run = [&]() {
        if (!jobs->run_next_manual_work()) die("no compile job to run");
        ran = true;
        emit("worker_run");
    };
    auto deliver = [&]() {
        if (jobs->drain_completions() != 1) die("the compile's completion was not delivered");
        ran = false;
        emit("deliver");
    };
    auto cancel = [&]() {
        if (!jobs->cancel_job(reloader.job_id())) die("the running compile could not be cancelled");
        if (jobs->drain_completions() != 1) die("the cancelled compile was not answered");
        ran = false;
        emit("cancel");
    };
    auto sync_reload = [&]() {
        ++loads;
        (void)host.reload_game_tree_if_changed(root.string());
        emit("sync_reload");
    };

    records.push_back("[op |-> \"init\", tree |-> 0, phase |-> \"idle\", again |-> FALSE, jobs |-> 0, waitCur |-> 0, "
                      "waitNext |-> 0, inForce |-> 0, errorOf |-> -1, gen |-> 1, answered |-> 0]");

    // 1. Nothing to do: a poke starts nothing.
    poke();
    if (compiling() || reloader.compiles_started() != 0) die("a poke on an unchanged tree started a compile");

    // 2. An edit; a request starts the compile. While it is in flight the loop answers from the bundle in force.
    edit(1);
    if (request()) die("a request after an edit was answered before its compile");
    if (served() != 0 || host.live_generation() != 1) die("the bundle in force changed before the compile ran");
    // 3. A second request while it runs waits for the next look.
    (void)request();
    if (reloader.waiting_on_next() != 1 || !reloader.look_again()) die("the second request did not wait for the next look");
    worker_run();
    if (served() != 0 || host.live_generation() != 1) die("a prepared compile changed the bundle in force");
    // 4. An edit after the compile read the tree, and a request for it: it must not be answered by that compile.
    edit(2);
    (void)request();
    deliver();
    if (served() != 1 || host.live_generation() != 2 || answered != 1) die("the first compile was not installed alone");
    if (!compiling() || reloader.waiting_on_compile() != 2) die("the next look did not start a compile for the waiters");
    worker_run();
    deliver();
    // 5. A failed compile: the bundle in force stays, the error is recorded, both waiters answered.
    if (served() != 1 || error_of() != 2 || answered != 3 || compiling()) die("a failed compile changed the bundle in force");
    if (answers.size() != 3 || answers[2].result.ok || answers[2].changed) die("the failed compile's waiters were told it worked");
    // 6. The refused tree is not compiled again.
    const auto started = reloader.compiles_started();
    poke();
    sync_reload();
    poke();
    if (reloader.compiles_started() != started || compiling()) die("the refused tree was compiled again");
    // 7. Back to the content in force: an unchanged look clears the error and installs nothing.
    edit(1);
    poke();
    worker_run();
    deliver();
    if (error_of() != -1 || host.live_generation() != 2) die("restoring the content in force was not a clean unchanged look");
    // 8. Another load overtakes a prepared compile: it is thrown away and the tree looked at again.
    edit(3);
    poke();
    worker_run();
    sync_reload();
    deliver();
    if (error_of() != 3 || compiling() || served() != 1) die("an overtaken compile was installed");
    // 9. A cancelled compile changes nothing; its waiter is told.
    edit(0);
    (void)request();
    cancel();
    if (served() != 1 || compiling() || answered != 4 || answers.back().result.ok) die("a cancelled compile changed something");
    poke();
    worker_run();
    deliver();
    if (served() != 0 || host.live_generation() != 3) die("the compile after a cancel was not installed");

    // Seeded steps.
    walk::Random rnd(args.seed);
    while (static_cast<int>(records.size()) - 1 < args.steps && requests < 60 && edits < 190) {
        switch (rnd.below(7)) {
        case 0: edit(static_cast<int>(rnd.below(kContents))); break;
        case 1: (void)request(); break;
        case 2: poke(); break;
        case 3:
            if (compiling() && !ran) worker_run();
            else poke();
            break;
        case 4:
            if (compiling() && ran) deliver();
            else edit(static_cast<int>(rnd.below(kContents)));
            break;
        case 5:
            if (compiling() && !ran) cancel();
            else (void)request();
            break;
        default:
            if (loads < 60) sync_reload();
            else poke();
            break;
        }
    }
    // Settle: every request is answered once its compiles are run and installed.
    for (int i = 0; i < 8 && compiling(); ++i) {
        if (!ran) worker_run();
        deliver();
    }
    if (compiling() || answered != requests) die("requests were left unanswered");

    fs::remove_all(root, ec);
    return walk::write(args.out, "EngineScriptReloadTraceData", records, "") ? 0 : 1;
}
