// Seeded trace walk binding app/engine/models/CommittedLoad.tla to the real CommittedDefinitionLoader, over the real
// WalledProcessRunner and AsyncJobCoordinator (manual executor: no thread, process, clock or sleep; git answered in
// memory by committed_definition_rig.h). After every step it records the loader's own state (its view of each
// session, the generation it gave, and how often `done` was called), which CommittedLoadTrace.tla checks step by step.
//
// Two sessions: "s1" (AI nova, one committed file, so a load needs 5 runs and meets the walk's bound of 3) and "s2"
// (AI orla, whose home is not its checkout's root, so the reader refuses after one run). A load whose seat the walk
// has made unknown is refused by the wall before any run, so it finishes at once.
//
// Faults (--faulty-KIND): extra-finish records one more finish than `done` was called at the first landing (Matches
// must refuse it);
// disabled-step records a landing for a run that was never made (the trace must deadlock).
#include "app/engine/committed_definition.h"
#include "committed_definition_rig.h"
#include "walk.h"

#include <array>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace drv = nexus::app::drivers;
namespace rig = committed_rig;

namespace {

constexpr int kSessions = 2;
constexpr std::uint64_t kMaxGen = 20;
constexpr std::size_t kMaxRuns = 3;
const std::array<const char*, kSessions> kIds{{"s1", "s2"}};
const std::array<const char*, kSessions> kAis{{"nova", "orla"}};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "extra-finish" && args.faulty != "disabled-step") {
        std::fprintf(stderr, "committed_definition_walk: unknown fault '%s'\n", args.faulty.c_str());
        return 1;
    }

    const fs::path root = fs::current_path() / "committed-walk";
    std::error_code ec;
    fs::remove_all(root, ec);
    std::array<fs::path, kSessions> homes;
    for (int i = 0; i < kSessions; ++i) {
        fs::create_directories(root / kAis[i], ec);
        homes[i] = fs::canonical(root / kAis[i], ec);
    }
    fs::create_directories(root / "bin", ec);
    fs::permissions(root / "bin", fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                                      fs::perms::others_read | fs::perms::others_exec,
                    fs::perm_options::replace, ec);

    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    rig::StandInWall wall;
    auto backend = std::make_shared<rig::GitBackend>();
    for (int i = 0; i < kSessions; ++i) {
        rig::Checkout k;
        k.top = i == 0 ? homes[i].string() : root.string();
        k.files["README.md"] = {"100644", std::string("# ") + kAis[i] + "\n"};
        backend->checkouts[homes[i].string()] = k;
    }
    std::array<bool, kSessions> seat_known{{true, true}};

    engine::WalledRunnerConfig cfg;
    cfg.state_dir = (root / "state").string();
    cfg.pinned_helper_dir = (root / "bin").string();
    cfg.wall_builder = &wall;
    cfg.backend = backend;
    cfg.clock_ms = [] { return std::uint64_t{1000}; };
    cfg.seat_lookup = [&](std::string_view caller, engine::AsyncConnectionTag) -> std::optional<engine::WalledSeatConfig> {
        for (int i = 0; i < kSessions; ++i) {
            if (caller != kAis[i] || !seat_known[i]) continue;
            engine::WalledSeatConfig sc;
            sc.seat_name = kAis[i];
            sc.session_id = kIds[i];
            sc.rw_roots = {homes[i].string()};
            return sc;
        }
        return std::nullopt;
    };
    std::optional<engine::WalledProcessRunner> runner;
    runner.emplace(coord, cfg);

    std::array<engine::AsyncConnectionTag, kSessions> conns{};
    for (int i = 0; i < kSessions; ++i) conns[i] = coord.open_connection(200 + static_cast<std::uint64_t>(i));
    std::array<int, kSessions> finishes{{0, 0}};
    engine::CommittedLoadConfig lcfg;
    lcfg.git_program = "/usr/bin/git";
    lcfg.max_runs = kMaxRuns;
    std::optional<engine::CommittedDefinitionLoader> loader;
    loader.emplace(
        *runner,
        [&](const std::string& session, const std::string&) { return conns[session == kIds[0] ? 0 : 1]; }, lcfg,
        [&](const std::string& session, std::uint64_t, const drv::Status&, const drv::CommittedInstructionsResult&) {
            ++finishes[session == kIds[0] ? 0 : 1];
        },
        nullptr,
        [&](const std::string& session, const std::string& ai, engine::RegistryLanded landed) {
            const int i = session == kIds[0] ? 0 : 1;
            if (!seat_known[i]) return nexus::core::platform::Status{nexus::core::platform::Code::invalid, 0, "made up"};
            engine::AsyncJobSpec job;
            job.ai_name = engine::server_job_owner(ai);
            job.conn = conns[i];
            job.tool_name = "registry_definition";
            job.work = [row = std::string(R"({"result":{"status":"ok"},"items":[{"kind":"friend","fields":{"name":")") + ai +
                              R"(","harness":"codex","enabled":true,"note":"","startup":{"home":")" + homes[i].string() +
                              R"(","prefix":"P","files":["README.md"]}}}]})"](const std::atomic<bool>&) { return row; };
            job.on_reply = [landed = std::move(landed)](std::string row) { landed(true, std::move(row)); };
            return coord.submit(std::move(job));
        });

    auto def_for = [&](int i) {
        drv::CommittedInstructionsRequest d;
        d.ai_name = kAis[i];
        d.harness = "codex";
        d.home_repo_dir = homes[i].string();
        d.prefix = std::string("You are ") + kAis[i] + ".";
        d.files = {"README.md"};
        return d;
    };

    std::uint64_t next_gen = 1;
    std::vector<std::string> records;
    auto emit = [&](const char* op, int s, std::uint64_t g, const char* outcome) {
        std::string gen = "<<", phase = "<<", inflight = "<<", runs = "<<", stale = "<<", fin = "<<";
        for (int i = 0; i < kSessions; ++i) {
            const char* sep = i ? ", " : "";
            const auto v = loader->view(kIds[i]);
            const bool live = v.has_value() && v->generation != 0;
            gen += sep + std::to_string(live ? v->generation : 0);
            phase += std::string(sep) + "\"" +
                     (!live ? "none" : v->phase == engine::CommittedLoadPhase::Waiting ? "waiting" : "done") + "\"";
            inflight += sep + walk::boolean(live && v->in_flight);
            runs += sep + std::to_string(live ? v->runs : 0);
            stale += sep + std::to_string(v.has_value() ? v->stale_in_flight : 0);
            fin += sep + std::to_string(finishes[i]);
        }
        records.push_back(std::string("[op |-> \"") + op + "\", s |-> " + std::to_string(s + 1) +
                          ", g |-> " + std::to_string(g) + ", outcome |-> \"" + outcome +
                          "\", nextGen |-> " + std::to_string(next_gen) + ", gen |-> " + gen + ">>, phase |-> " +
                          phase + ">>, inflight |-> " + inflight + ">>, runs |-> " + runs + ">>, stale |-> " + stale +
                          ">>, finishes |-> " + fin + ">>]");
    };

    // The runs out, oldest first, as (session, generation): the manual executor runs them in that order.
    std::deque<std::pair<int, std::uint64_t>> out;
    bool fault_reached = false;
    walk::Random rnd(args.seed);
    emit("init", 0, 0, "none");
    int idle = 0;
    while (static_cast<int>(records.size()) < args.steps + 1 && idle < 1000) {
        const std::size_t had = records.size();
        if (args.faulty == "disabled-step" && !fault_reached && records.size() == 4) {
            // A landing for a run that was never made: the model has no such step.
            fault_reached = true;
            emit("land", 0, kMaxGen + 1, "finish");
            continue;
        }
        const unsigned pick = rnd.below(10);
        const int s = static_cast<int>(rnd.below(kSessions));
        const auto v = loader->view(kIds[s]);
        if (pick < 4 && next_gen <= kMaxGen) {
            seat_known[s] = rnd.below(5) != 0;
            // Half the loads ask the registry first: that run is one of the load's, as git's are.
            const std::uint64_t g = rnd.below(2) == 0 ? loader->load(kIds[s], def_for(s))
                                                      : loader->load_from_registry(kIds[s], kAis[s], "codex");
            next_gen = g + 1;
            const auto after = loader->view(kIds[s]);
            const bool submitted = after.has_value() && after->in_flight;
            if (submitted) out.emplace_back(s, g);
            emit("load", s, g, submitted ? "submit" : "finish");
        } else if (pick < 5 && v.has_value() && v->generation != 0) {
            loader->forget(kIds[s]);
            emit("forget", s, 0, "none");
        } else if (!out.empty()) {
            const auto [ls, lg] = out.front();
            out.pop_front();
            const auto before = loader->view(kIds[ls]);
            const bool current = before.has_value() && before->generation == lg &&
                                 before->phase == engine::CommittedLoadPhase::Waiting;
            if (!coord.run_next_manual_work()) {
                std::fprintf(stderr, "committed_definition_walk: a run the walk counted was not queued\n");
                return 1;
            }
            (void)coord.drain_completions();
            const auto after = loader->view(kIds[ls]);
            const bool submitted = current && after.has_value() && after->in_flight;
            if (submitted) out.emplace_back(ls, lg);
            if (args.faulty == "extra-finish" && !fault_reached) {
                fault_reached = true;
                ++finishes[ls];
            }
            emit("land", ls, lg, submitted ? "submit" : "finish");
        }
        idle = records.size() == had ? idle + 1 : 0;
    }
    if (!args.faulty.empty() && !fault_reached) {
        std::fprintf(stderr, "committed_definition_walk: fault '%s' was never reached\n", args.faulty.c_str());
        return 1;
    }
    loader.reset();
    coord.shutdown();
    runner.reset();
    fs::remove_all(root, ec);
    return walk::write(args.out, "CommittedLoadTraceData", records, "") ? 0 : 1;
}
