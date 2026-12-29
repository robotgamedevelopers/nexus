// Functional test, row 1.16 part 1 (t-sp-instructions): the roster's per-AI settings reach each of the five harnesses
// through the real start path. The engine opens a made-up roster (accounts.json, ais.json, driver-launch.json in its
// own scratch state), provisions each AI's primary session from it, and start_driver builds the launch and wraps it
// in the platform wall (PlatformWallEnforcer). A recording process host keeps each launch, and on Linux reads the wall
// plan the engine hands nexus-wall-exec on its plan descriptor; nothing is executed in the default mode.
//
// Modes (argv[1]):
//   (none)      every setting for every harness, over the mock host; and a reopen that keeps the session's model and
//               effort while taking the roster's new settings
//   api-billed  accounts.json's "billing" is what each session is told at every open
//   acp-model   the part of the row still open, pinned exactly: Grok and Antigravity are not given the session's
//               model (v1 sets it on the harness's session, session/set_model and session/set_config_option;
//               drivers/rpc/nexus_rpc/backends.py:2084, 2342-2365, which needs the session id these harnesses do not
//               wait for yet, row 2.3), and Muse is (its turn/start; v1 used session/setModel, backends.py:2897). It
//               passes today; when Grok or Antigravity is given its model, its check fails by name and is flipped.
//   real-wall   Linux only: the real wall and a real driver process (this binary, started as Grok). It reads a file in
//               one of its old homes, and is refused a file in a keep-out; an AI with an old home inside a keep-out
//               does not start (the plan refuses a grant inside a denied directory).
//   agent ...   (internal) the probe driver real-wall starts: it reads the two start lines, probes, and exits.
#include "claude_token_fixture.h"
#include "app/broker/policy.h"
#include "app/engine/engine.h"
#include "app/engine/imported_memory.h"
#include "app/engine/roster_settings.h"
#include "app/wall/wall.h"
#include "app/drivers/memory_loader.h"
#include "app/drivers/tests/muse_answers.h"
#include "app/drivers/startup_text.h"
#include "committed_definition_rig.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace drv = nexus::app::drivers;
namespace wall = nexus::app::wall;
namespace bus = nexus::app::bus;

namespace {

int g_checks = 0;
int g_fails = 0;

void check(bool cond, const char* expr, int line) {
    ++g_checks;
    if (!cond) {
        ++g_fails;
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}
#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

void write_file(const fs::path& p, const std::string& data) {
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ofs << data;
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

struct Launch {
    drv::HarnessLaunchSpec spec;
    std::optional<wall::LinuxWallPlan> plan;
};

// The mock host, recording each launch and (Linux) the wall plan read from the --plan-fd descriptor at spawn time.
class RecordingHost final : public drv::ProcessHost {
public:
    drv::MockProcessHost inner;
    std::vector<Launch> launches;

    drv::Status spawn(const drv::HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                      std::unique_ptr<drv::ProcessHandle>& out) override {
        Launch l;
        l.spec = spec;
#if defined(__linux__)
        for (std::size_t i = 0; i + 1 < spec.argv.size(); ++i) {
            if (spec.argv[i] != "--plan-fd") continue;
            const int fd = std::atoi(spec.argv[i + 1].c_str());
            std::string text(1u << 20, '\0');
            const ssize_t n = ::pread(fd, text.data(), text.size(), 0);
            text.resize(n > 0 ? static_cast<std::size_t>(n) : 0);
            wall::LinuxWallPlan p;
            if (wall::deserialize_linux_plan(text, p, nullptr)) l.plan = std::move(p);
            break;
        }
#endif
        launches.push_back(std::move(l));
        return inner.spawn(spec, preserve_fds, out);
    }
    drv::Status adopt(const drv::HandoverProcessState& state, std::unique_ptr<drv::ProcessHandle>& out) override {
        return inner.adopt(state, out);
    }
};

bool has_arg(const std::vector<std::string>& argv, const std::string& a) {
    for (const auto& x : argv) {
        if (x == a) return true;
    }
    return false;
}

bool has_pair(const std::vector<std::string>& argv, const std::string& a, const std::string& b) {
    for (std::size_t i = 0; i + 1 < argv.size(); ++i) {
        if (argv[i] == a && argv[i + 1] == b) return true;
    }
    return false;
}

bool any_arg_contains(const std::vector<std::string>& argv, const std::string& part) {
    for (const auto& x : argv) {
        if (x.find(part) != std::string::npos) return true;
    }
    return false;
}

std::string env_of(const drv::HarnessLaunchSpec& spec, const std::string& name) {
    const auto it = spec.env.find(name);
    return it == spec.env.end() ? std::string("<unset>") : it->second;
}

#if defined(__linux__)
// Landlock's file access bits (linux/landlock.h), as the plan's rules carry them.
constexpr std::uint64_t kLandlockWriteFile = 1u << 1;
constexpr std::uint64_t kLandlockReadFile = 1u << 2;

// The rule the plan has for `path` (its resolved spelling), or nullptr.
const wall::LandlockRule* rule_for(const wall::LinuxWallPlan& plan, const fs::path& path) {
    std::error_code ec;
    const std::string real = fs::weakly_canonical(path, ec).string();
    for (const auto& r : plan.rules) {
        if (r.path == real || r.path == path.string()) return &r;
    }
    return nullptr;
}

bool any_rule_under(const wall::LinuxWallPlan& plan, const fs::path& dir) {
    std::error_code ec;
    const std::string real = fs::weakly_canonical(dir, ec).string();
    for (const auto& r : plan.rules) {
        if (r.path == real || r.path.rfind(real + "/", 0) == 0) return true;
    }
    return false;
}
#endif

struct Seat {
    const char* name;
    const char* provider;
    bool memory_on;  // "<x>1": memory on, "limit" absent (limited), max_subagents 7; "<x>2": memory false, limit false
};

constexpr Seat kSeats[] = {
    {"cl1", "claude", true},      {"cl2", "claude", false}, {"cx1", "codex", true}, {"cx2", "codex", false},
    {"gk1", "grok", true},        {"gk2", "grok", false},   {"ag1", "antigravity", true},
    {"ag2", "antigravity", false}, {"mu1", "muse", true},    {"mu2", "muse", false},
};

struct Scratch {
    fs::path root, state, home, kept;
    Scratch() {
#if !defined(_WIN32)
        // In the test's own working directory: v1 refuses an old home inside the login's temporary directories,
        // where other AIs write (src/policy/host.cpp configuredDirRefusal).
        std::string tmpl = (fs::current_path() / "roster-settings-XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        const char* made = ::mkdtemp(buf.data());
        root = made != nullptr ? fs::path(made) : fs::current_path() / "roster-settings";
#else
        root = fs::current_path() / "roster-settings";
#endif
        std::error_code ec;
        root = fs::canonical(root, ec);
        state = root / "state";
        home = root / "home";
        kept = root / "kept";
        fs::create_directories(state / "nexus-config", ec);
        fs::create_directories(home, ec);
        fs::create_directories(kept / "inner", ec);
        write_file(kept / "secret.txt", "KEPT_OUT_CANARY\n");
    }
    ~Scratch() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

#if defined(__linux__)
void roster_warns_about_ai_directories_in_system_roots() {
    Scratch s;
    write_file(s.state / "nexus-config/accounts.json",
               R"({"version":3,"owner":"pat","accounts":[{"name":"work","provider":"claude","billing":"subscription"}]})");
    write_file(s.state / "nexus-config/ais.json", R"({"version":2,"ais":[
        {"name":"boss","accounts":["work"],"admin":true},
        {"name":"worker","accounts":["work"],"memory":"/etc/nexus-roster-memory-fixture",
         "instances":[{"name":"main","machine":"fixture","dir":"/usr/local/share/nexus-roster-fixture"},
                      {"name":"tools","machine":"fixture","dir":"/run/systemd/resolve/nexus-roster-fixture"}]},
        {"name":"neighbor","accounts":["work"],
         "instances":[{"name":"main","machine":"fixture","dir":"/usr-roster-fixture/neighbor"}]}
    ]})");

    const fs::path log = s.root / "roster-stderr.txt";
    std::fflush(stderr);
    const int saved = ::dup(STDERR_FILENO);
    const int capture = ::open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    const bool redirected = saved >= 0 && capture >= 0 && ::dup2(capture, STDERR_FILENO) >= 0;
    if (capture >= 0) ::close(capture);
    if (!redirected) {
        if (saved >= 0) ::close(saved);
        CHECK(redirected);
        return;
    }
    engine::ConfiguredRoster roster;
    const auto loaded = engine::load_configured_roster(s.state.string(), roster);
    std::fflush(stderr);
    const int restored = ::dup2(saved, STDERR_FILENO);
    ::close(saved);
    CHECK(restored >= 0);
    CHECK(loaded.ok() && roster.ais.size() == 3);

    const std::string warnings = read_file(log);
    CHECK(warnings.find("worker's project directory /usr/local/share/nexus-roster-fixture is inside Linux system root /usr") !=
          std::string::npos);
    CHECK(warnings.find("worker's memory directory /etc/nexus-roster-memory-fixture is inside Linux system root /etc") !=
          std::string::npos);
    CHECK(warnings.find("worker's project directory /run/systemd/resolve/nexus-roster-fixture is inside Linux system root "
                        "/run/systemd/resolve") != std::string::npos);
    CHECK(warnings.find("/usr-roster-fixture/neighbor") == std::string::npos);
}
#endif

// This host's name up to its first dot (engine::server_machine with no machine configured).
std::string short_host_name() {
    char host[256] = {};
#if !defined(_WIN32)
    if (::gethostname(host, sizeof host - 1) != 0) host[0] = '\0';
#endif
    return engine::server_machine("", host);
}

std::string old_home(const Scratch& s, const char* ai) { return (s.home / (std::string("old-") + ai)).string(); }
std::string done_home(const Scratch& s, const char* ai) { return (s.home / (std::string("done-") + ai)).string(); }

// accounts.json, ais.json and driver-launch.json for every seat, an admin, and "cx3", whose old home is in a keep-out.
// With `extras`: mu1's memory is a directory of its own (<root>/notes-mu1), and ag1 also names as old homes a
// directory inside mu1's memory and one inside the stored session "extra"'s directory: both refused, since an AI
// writes them (v1 drivers.cpp:866-870, 900-916).
void write_roster(const Scratch& s, const std::string& binary, unsigned cx1_max, bool extras = false) {
    std::string accounts = R"({"version":3,"owner":"pat","accounts":[)";
    const char* providers[] = {"claude", "codex", "grok", "antigravity", "muse"};
    for (std::size_t i = 0; i < 5; ++i) {
        accounts += std::string(i ? "," : "") + R"({"name":")" + providers[i] + R"(-sub","provider":")" +
                    providers[i] + R"(","billing":"subscription"})";
        std::error_code ec;
        fs::create_directories(s.state / "accounts" / (std::string(providers[i]) + "-sub"), ec);
    }
    // Another Codex account, one cx1 may also run on.
    accounts += R"(,{"name":"codex-spare","provider":"codex","billing":"subscription"}]})";
    write_file(s.state / "nexus-config/accounts.json", accounts);

    std::string ais = R"({"version":2,"max_subagents":11,"limit_keeps_out":[")" + s.kept.string() + R"("],"ais":[)";
    ais += R"({"name":"boss","accounts":["claude-sub"],"admin":true})";
    for (const Seat& seat : kSeats) {
        std::error_code ec;
        fs::create_directories(old_home(s, seat.name), ec);
        fs::create_directories(done_home(s, seat.name), ec);
        fs::create_directories(s.home / "nexus" / seat.name, ec);
        write_file(s.home / "nexus" / seat.name / ".old-homes-done", done_home(s, seat.name) + "\n");
        ais += R"(,{"name":")" + std::string(seat.name) + R"(","accounts":[")" + seat.provider + R"(-sub")";
        if (std::string(seat.name) == "cx1") ais += R"(,"codex-spare")";
        ais += "]";
        ais += R"(,"old_homes":[")" + old_home(s, seat.name) + R"(",")" + done_home(s, seat.name) + "\"";
        if (extras && std::string(seat.name) == "ag1") {
            fs::create_directories(s.root / "notes-mu1" / "inner", ec);
            fs::create_directories(s.root / "extra-proj" / "inner", ec);
            ais += R"(,")" + (s.root / "notes-mu1" / "inner").string() + R"(",")" +
                   (s.root / "extra-proj" / "inner").string() + "\"";
        }
        ais += "]";
        if (extras && std::string(seat.name) == "mu1") {
            fs::create_directories(s.root / "notes-mu1", ec);
            ais += R"(,"memory":")" + (s.root / "notes-mu1").string() + "\"";
        }
        if (seat.memory_on) {
            const unsigned max = std::string(seat.name) == "cx1" ? cx1_max : 7u;
            ais += R"(,"max_subagents":)" + std::to_string(max);
        } else {
            ais += R"(,"memory":false,"limit":false)";
        }
        if (std::string(seat.name) == "cl1") {
            // This host's name up to its first dot, as v1 counts it with no machine configured (serverMachine):
            // the engine is given no machine name, so the instance runs here only through that rule.
            ais += R"(,"instances":[{"name":"main","machine":")" + short_host_name() + R"(","dir":")" +
                   (s.home / "NexusWorkspaces" / "cl1").string() + R"("}])";
        }
        ais += "}";
    }
    ais += R"(,{"name":"cx3","accounts":["codex-sub"],"old_homes":[")" + (s.kept / "inner").string() + R"("]})";
    ais += "]}";
    write_file(s.state / "nexus-config/ais.json", ais);

    std::string launch = R"({"version":1,"binaries":{)";
    for (std::size_t i = 0; i < 5; ++i) {
        launch += std::string(i ? "," : "") + "\"" + providers[i] + "\":\"" + binary + "\"";
    }
    launch += "}}";
    write_file(s.state / "nexus-config/driver-launch.json", launch);
    nexus::app::test::store_claude_fixture_tokens(s.state / "nexus-config");
}

std::string session_of(engine::UnifiedServerEngine& eng, const std::string& ai) {
    for (const auto& id : eng.drivers().session_ids()) {
        const auto* snap = eng.drivers().session(id);
        if (snap != nullptr && snap->config.ai_name == ai) return id;
    }
    return {};
}

engine::EngineConfig config_for(const Scratch& s, bus::ManualClock& clock, drv::ProcessHost* host,
                                const std::string& wall_exec) {
    engine::EngineConfig config;
    config.state_dir = s.state.string();
    config.game_dir = NEXUS_TEST_REPO_ROOT;
    config.repo_root = NEXUS_TEST_REPO_ROOT;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7ab";
    config.clock_override = &clock;
    config.driver_process_host_override = host;
    config.wall_exec_bin = wall_exec;
    config.login_home = s.home.string();  // machine_name left empty: the short host name, as in production
    return config;
}

std::string fake_wall_exec(const Scratch& s) {
    const fs::path bin = s.root / "bin";
    std::error_code ec;
    fs::create_directories(bin, ec);
    const fs::path p = bin / "nexus-wall-exec";
    write_file(p, "#!/bin/sh\nexit 0\n");
    fs::permissions(p, fs::perms::owner_all | fs::perms::group_exec | fs::perms::others_exec,
                    fs::perm_options::replace, ec);
    return p.string();
}

std::string true_binary() { return fs::exists("/usr/bin/true") ? "/usr/bin/true" : "/bin/true"; }

// Each seat's launch: what the roster says, through the real start path, for all five harnesses.
void every_setting_every_harness() {
    Scratch s;
    const std::string binary = true_binary();
    write_roster(s, binary, 7);
    RecordingHost host;
    bus::ManualClock clock;
    const auto config = config_for(s, clock, &host, fake_wall_exec(s));
    std::string cx1_session;
    {
        engine::UnifiedServerEngine eng(config);
        const auto opened = eng.open();
        CHECK(opened.ok());
        if (!opened.ok()) {
            std::fprintf(stderr, "open: %s\n", opened.what.c_str());
            return;
        }
        for (const Seat& seat : kSeats) {
            const std::string name = seat.name;
            const std::string id = session_of(eng, name);
            CHECK(!id.empty());
            if (id.empty()) continue;
            if (name == "cx1") cx1_session = id;
            const auto* snap = eng.drivers().session(id);
            const std::string memory = (s.home / ".nexus/server/ais" / name / "memory").string();

            // What provisioning set, from the roster.
            CHECK(snap->config.limited == seat.memory_on);
            CHECK(snap->config.max_subagents == (seat.memory_on ? 7u : 11u));
            // For a limited AI only, as v1.
            CHECK(snap->config.keep_out == (seat.memory_on ? std::vector<std::string>{s.kept.string()}
                                                           : std::vector<std::string>{}));
            CHECK(snap->config.read_dirs == std::vector<std::string>{old_home(s, seat.name)});
            CHECK(snap->config.memory_off == !seat.memory_on);
            CHECK(snap->config.memory_dir == (seat.memory_on ? memory : std::string()));
            CHECK(fs::is_directory(memory) == seat.memory_on);
            if (name == "cl1") {
                CHECK(snap->config.project_dir == (s.home / "NexusWorkspaces" / "cl1").string());
                CHECK(fs::is_directory(s.home / "NexusWorkspaces" / "cl1"));
            } else {
                CHECK(snap->config.project_dir == (s.state / "work" / name).string());
            }

            // The session's own model and effort, as /model and /effort set them.
            drv::SessionConfig chosen = snap->config;
            chosen.model = "model-" + name;
            chosen.effort = "high";
            CHECK(eng.drivers().create_or_update_session(chosen).is_ok());

            const std::size_t before = host.launches.size();
            const auto started = eng.drivers().start_driver(id);
            CHECK(started.is_ok());
            if (!started.is_ok()) std::fprintf(stderr, "%s start: %s\n", name.c_str(), started.message().c_str());
            CHECK(host.launches.size() == before + 1);
            if (host.launches.size() != before + 1) continue;
            const Launch& l = host.launches.back();
            const auto& argv = l.spec.argv;
            CHECK(argv.front() != binary);  // walled: the wall's program comes first

            const std::string provider = seat.provider;
            const std::string max = seat.memory_on ? "7" : "11";
            if (provider == "claude") {
                CHECK(has_pair(argv, "--model", "model-" + name));
                CHECK(has_arg(argv, "--effort=high"));
                CHECK(env_of(l.spec, "CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS") == max);
                CHECK(seat.memory_on ? has_pair(argv, "--settings", "{\"autoMemoryDirectory\":\"" + memory + "\"}")
                                     : has_pair(argv, "--settings", "{\"autoMemoryEnabled\":false}"));
            } else if (provider == "codex") {
                CHECK(has_arg(argv, "model=\"model-" + name + "\""));
                CHECK(has_arg(argv, "model_reasoning_effort=\"high\""));
                CHECK(has_arg(argv, "agents.max_concurrent_threads_per_session=" + max));
                CHECK(has_arg(argv, "sandbox_mode=\"danger-full-access\""));  // limited or not: the wall is round it
                CHECK(has_arg(argv, "features.memories=false") == !seat.memory_on);
                CHECK(has_arg(argv, "memories.generate_memories=false") == !seat.memory_on);
                CHECK(has_arg(argv, "memories.use_memories=false") == !seat.memory_on);
            } else if (provider == "grok") {
                CHECK(env_of(l.spec, "GROK_MAX_CONCURRENT_SUBAGENTS") == max);
                CHECK(env_of(l.spec, "GROK_MEMORY") == (seat.memory_on ? "<unset>" : "0"));
            } else if (provider == "antigravity") {
                // v1 gives Antigravity no sub-agent limit: it has none (drivers/rpc/nexus_rpc/subagent_limit.py).
                for (const auto& [k, v] : l.spec.env) CHECK(k.find("SUBAGENT") == std::string::npos);
                CHECK(!any_arg_contains(argv, "subagent"));
            } else if (provider == "muse") {
                CHECK(has_arg(argv, "agents.execution_capacity=" + std::string(seat.memory_on ? "8" : "12")));
            }

            // Room harnesses use project tools to reach the AI's work, memory and old homes.
#if defined(__linux__)
            const bool room_only = drv::uses_project_shell(chosen.harness);
            CHECK(l.plan.has_value());
            if (l.plan) {
                const auto* work = rule_for(*l.plan, snap->config.project_dir);
                const auto* old = rule_for(*l.plan, old_home(s, seat.name));
                const auto* mem = rule_for(*l.plan, memory);
                if (room_only) {
                    CHECK(work == nullptr);
                    CHECK(old == nullptr);
                    CHECK(mem == nullptr);
                } else {
                    CHECK(work != nullptr && (work->access & kLandlockWriteFile) != 0);
                    CHECK(old != nullptr && (old->access & kLandlockReadFile) != 0 &&
                          (old->access & kLandlockWriteFile) == 0);
                    CHECK(seat.memory_on ? (mem != nullptr && (mem->access & kLandlockWriteFile) != 0) : mem == nullptr);
                }
                CHECK(rule_for(*l.plan, done_home(s, seat.name)) == nullptr);
                CHECK(!any_rule_under(*l.plan, s.kept));
            }
#elif defined(__APPLE__)
            const bool room_only = drv::uses_project_shell(chosen.harness);
            CHECK(any_arg_contains(argv, old_home(s, seat.name)) == !room_only);
            CHECK(!any_arg_contains(argv, done_home(s, seat.name)));
            CHECK(any_arg_contains(argv, s.kept.string()) == seat.memory_on);  // a limited AI's only
            CHECK(any_arg_contains(argv, memory) == (seat.memory_on && !room_only));
#endif
        }

        // A stored session that is no AI's primary, with a directory of its own: an AI writes it.
        {
            drv::SessionConfig extra = eng.drivers().session(session_of(eng, "boss"))->config;
            extra.session_id = "extra-1";
            extra.project_dir = (s.root / "extra-proj").string();
            std::error_code ec;
            fs::create_directories(extra.project_dir, ec);
            CHECK(eng.drivers().create_or_update_session(extra).is_ok());
        }

        // An old home inside a keep-out: the wall refuses the grant, and the driver does not start.
        const std::string cx3 = session_of(eng, "cx3");
        CHECK(!cx3.empty());
        if (!cx3.empty()) {
            CHECK(eng.drivers().session(cx3)->config.read_dirs == std::vector<std::string>{(s.kept / "inner").string()});
            const std::size_t before = host.launches.size();
            const auto refused = eng.drivers().start_driver(cx3);
            CHECK(!refused.is_ok());
            CHECK(refused.message().find("inside") != std::string::npos);
            CHECK(host.launches.size() == before);
        }
        eng.close();
    }

    // Reopen with a changed roster: the session keeps its model and effort, and takes the roster's new value.
    write_roster(s, binary, 4, true);
    RecordingHost host2;
    auto config2 = config_for(s, clock, &host2, config.wall_exec_bin);
    engine::UnifiedServerEngine eng(config2);
    const auto reopened = eng.open();
    CHECK(reopened.ok());
    if (reopened.ok() && !cx1_session.empty()) {
        const auto* snap = eng.drivers().session(cx1_session);
        CHECK(snap != nullptr && snap->config.model == "model-cx1" && snap->config.effort == "high");
        CHECK(snap != nullptr && snap->config.max_subagents == 4u);
        CHECK(eng.drivers().start_driver(cx1_session).is_ok());
        CHECK(!host2.launches.empty() &&
              has_arg(host2.launches.back().spec.argv, "agents.max_concurrent_threads_per_session=4") &&
              has_arg(host2.launches.back().spec.argv, "model=\"model-cx1\""));
    }
    if (reopened.ok()) {
        // Old homes inside another AI's memory directory or a stored session's directory are not granted.
        const std::string ag1 = session_of(eng, "ag1");
        CHECK(!ag1.empty() && eng.drivers().session(ag1)->config.read_dirs ==
                                  std::vector<std::string>{old_home(s, "ag1")});
        const std::string mu1 = session_of(eng, "mu1");
        CHECK(!mu1.empty() && eng.drivers().session(mu1)->config.memory_dir == (s.root / "notes-mu1").string());
    }
    eng.close();
}

// The memory an import brought, through the engine: every session of the AI has the one place, before and after it moves,
// and after ais.json names another home. Two AIs that work in one home each keep their own where it is.
void one_memory() {
    Scratch s;
    std::error_code ec;
    const fs::path one = s.root / "homes/one", two = s.root / "homes/two", both = s.root / "homes/both";
    for (const fs::path& d : {one, two, both}) fs::create_directories(d, ec);
    const auto files = [&](const fs::path& ivy_home) {
        const auto seat = [&](const char* name, const fs::path& dir) {
            return std::string(R"({"name":")") + name + R"(","accounts":["grok-sub"],"instances":[{"name":"main","machine":")" +
                   short_host_name() + R"(","dir":")" + dir.string() + R"("}]})";
        };
        write_file(s.state / "nexus-config/accounts.json",
                   R"({"version":3,"owner":"pat","accounts":[{"name":"grok-sub","provider":"grok","billing":"subscription"}]})");
        write_file(s.state / "nexus-config/ais.json",
                   R"({"version":2,"ais":[{"name":"boss","accounts":["grok-sub"],"admin":true},)" + seat("ivy", ivy_home) +
                       "," + seat("jan", both) + "," + seat("kim", both) + "]}");
        write_file(s.state / "nexus-config/driver-launch.json",
                   R"({"version":1,"binaries":{"grok":")" + true_binary() + R"("}})");
    };
    files(one);
    for (const char* ai : {"ivy", "jan", "kim"}) {
        const fs::path ours = s.state / "ais" / ai;
        fs::create_directories(ours / "memory", ec);
        write_file(ours / "memory/MEMORY.md", std::string(ai) + " remembers\n");
        write_file(ours / engine::kImportedMemoryMark, "");
    }
    RecordingHost host;
    bus::ManualClock clock;
    const auto config = config_for(s, clock, &host, fake_wall_exec(s));
    const std::string moved = (one / "working-memory").string();
    std::string ivy, tab_id;
    for (int open = 0; open < 3; ++open) {
        if (open == 2) files(two);
        engine::UnifiedServerEngine eng(config);
        const auto opened = eng.open();
        CHECK(opened.ok());
        if (!opened.ok()) return;
        ivy = session_of(eng, "ivy");
        const auto* first = eng.drivers().session(ivy);
        CHECK(first != nullptr && first->config.memory_dir == moved);
        CHECK(first != nullptr && first->config.project_dir == (open == 2 ? two : one).string());
        CHECK(read_file(fs::path(moved) / "MEMORY.md") == "ivy remembers\n");
        for (const char* ai : {"jan", "kim"}) {
            const auto* snap = eng.drivers().session(session_of(eng, ai));
            CHECK(snap != nullptr && snap->config.memory_dir == (s.state / "ais" / ai / "memory").string());
        }
        if (first != nullptr && open == 0) {
            // A second tab from before the move, as one opened while the memory was still in the state directory.
            std::uint64_t sid = 0;
            CHECK(eng.bus().open_session("ivy", sid, {}, "local", true).ok);
            tab_id = std::to_string(sid);
            drv::SessionConfig tab = first->config;
            tab.session_id = tab_id;
            tab.memory_dir = (s.state / "ais/ivy/memory").string();
            CHECK(eng.drivers().create_or_update_session(tab).is_ok());
        } else {
            const auto* tab = eng.drivers().session(tab_id);
            CHECK(tab != nullptr && tab->config.memory_dir == moved);
        }
#if !defined(_WIN32)  // no AI is walled there yet, and no link refused
        if (open == 2) {
            // The second tab still writes in the first home. It puts a link to another AI's memory in this one's place:
            // the server neither reads it nor grants it to the session in the second home.
            fs::rename(moved, one / "aside", ec);
            fs::create_directory_symlink(s.state / "ais/jan/memory", moved, ec);
            const auto linked = eng.drivers().start_driver(ivy);
            CHECK(!linked.is_ok() && linked.message().find("working-memory is a link") != std::string::npos);
            CHECK(host.launches.empty());
            fs::remove(moved, ec);
            fs::rename(one / "aside", moved, ec);
            const auto written = eng.drivers().written_dirs("ivy");
            CHECK(std::find(written.begin(), written.end(), one.string()) != written.end());
            CHECK(first != nullptr && eng.drivers().session(ivy)->former_dirs == std::vector<std::string>{one.string()});
        }
#endif
        eng.close();
    }
    // The person moves the first home; ais.json names the new place.
    const fs::path three = s.root / "homes/three";
    fs::rename(one, three, ec);
    files(three);
    engine::UnifiedServerEngine eng(config);
    CHECK(eng.open().ok());
    for (const std::string& id : {ivy, tab_id}) {
        const auto* snap = eng.drivers().session(id);
        CHECK(snap != nullptr && snap->config.memory_dir == (three / "working-memory").string());
    }
    CHECK(read_file(three / "working-memory/MEMORY.md") == "ivy remembers\n");
    eng.close();
}

// accounts.json's "billing" reaches the session's settings at every open: "api" for an account paid by what it uses, and
// not for a subscription. At the second open the two accounts have changed places.
void api_billed_at_every_open() {
    Scratch s;
    write_roster(s, true_binary(), 7);
    // An account paid by use may only be linked by a limited AI: here every one is.
    const fs::path ais_file = s.state / "nexus-config/ais.json";
    std::string ais = read_file(ais_file);
    const std::string unlimited = R"(,"limit":false)";
    for (auto at = ais.find(unlimited); at != std::string::npos; at = ais.find(unlimited)) ais.erase(at, unlimited.size());
    write_file(ais_file, ais);
    const fs::path file = s.state / "nexus-config/accounts.json";
    const std::string subscriptions = read_file(file);
    const auto with_api = [&](const std::string& account, const std::string& provider) {
        const std::string head = R"({"name":")" + account + R"(","provider":")" + provider + R"(","billing":")";
        std::string text = subscriptions;
        const auto at = text.find(head + "subscription\"");
        CHECK(at != std::string::npos);
        if (at != std::string::npos) text.replace(at + head.size(), std::strlen("subscription"), "api");
        write_file(file, text);
    };
    RecordingHost host;
    bus::ManualClock clock;
    const auto config = config_for(s, clock, &host, fake_wall_exec(s));
    for (const bool codex_api : {true, false}) {
        with_api(codex_api ? "codex-sub" : "grok-sub", codex_api ? "codex" : "grok");
        engine::UnifiedServerEngine eng(config);
        const auto opened = eng.open();
        CHECK(opened.ok());
        if (!opened.ok()) {
            std::fprintf(stderr, "open: %s\n", opened.what.c_str());
            return;
        }
        for (const Seat& seat : kSeats) {
            const auto* snap = eng.drivers().session(session_of(eng, seat.name));
            CHECK(snap != nullptr);
            if (snap == nullptr) continue;
            const std::string api = codex_api ? "codex-sub" : "grok-sub";
            if (snap->config.api_billed != (snap->config.account == api)) {
                std::fprintf(stderr, "%s on %s: api_billed %d\n", seat.name, snap->config.account.c_str(),
                             snap->config.api_billed ? 1 : 0);
            }
            CHECK(snap->config.api_billed == (snap->config.account == api));
        }
        CHECK(eng.drivers().session(session_of(eng, "cx1"))->config.api_billed == codex_api);
        eng.close();
    }
}

// Every open tab of an AI is settled at the server's start, not only its main one (v1.0.80 src/server/drivers.cpp:687-812
// resolves each session from the drivers file and ais.json), and none of them can keep the server from opening.
void every_tab_is_settled() {
    Scratch s;
    const std::string binary = true_binary();
    write_roster(s, binary, 7);
    RecordingHost host;
    bus::ManualClock clock;
    const auto config = config_for(s, clock, &host, fake_wall_exec(s));
    std::string main_tab, second, other_account;
    {
        engine::UnifiedServerEngine eng(config);
        CHECK(eng.open().ok());
        main_tab = session_of(eng, "cx1");
        // Two more tabs as an import leaves them: the bus's session, and a record with no program, home or directory.
        for (std::string* id : {&second, &other_account}) {
            std::uint64_t sid = 0;
            CHECK(eng.bus().open_session("cx1", sid, {}, "local", true).ok);
            *id = std::to_string(sid);
            drv::SessionConfig bare;
            bare.session_id = *id;
            bare.ai_name = "cx1";
            bare.harness = drv::Harness::Codex;
            bare.account = id == &second ? "codex-sub" : "codex-spare";
            bare.model = "model-of-" + *id;
            CHECK(eng.drivers().create_or_update_session(bare).is_ok());
        }
        // The main tab is on another account of the AI's than its default.
        auto moved = eng.drivers().session(main_tab)->config;
        moved.account = "codex-spare";
        CHECK(eng.drivers().create_or_update_session(moved).is_ok());
        eng.close();
    }
    // The roster changes too: another limit on sub-agents, and another program.
    const std::string program = (s.root / "bin" / "codex-new").string();
    write_file(program, "#!/bin/sh\nexit 0\n");
    std::error_code ec;
    fs::permissions(program, fs::perms::owner_all, fs::perm_options::replace, ec);
    write_roster(s, program, 5);
    RecordingHost host2;
    engine::UnifiedServerEngine eng(config_for(s, clock, &host2, config.wall_exec_bin));
    const auto opened = eng.open();
    CHECK(opened.ok());
    if (!opened.ok()) {
        std::fprintf(stderr, "open: %s\n", opened.what.c_str());
        return;
    }
    const auto* main_snap = eng.drivers().session(main_tab);
    const auto* snap = eng.drivers().session(second);
    const auto* old = eng.drivers().session(other_account);
    CHECK(main_snap != nullptr && snap != nullptr && old != nullptr);
    if (main_snap == nullptr || snap == nullptr || old == nullptr) return;
    CHECK(main_snap->config.account == "codex-spare" && old->config.account == "codex-spare");  // each keeps its own
    for (const auto* tab : {main_snap, snap, old}) {
        const auto& c = tab->config;
        CHECK(c.binary == program);
        CHECK(!c.account_home.empty() && c.account_home == main_snap->config.account_home);
        CHECK(!c.project_dir.empty() && c.project_dir == main_snap->config.project_dir);
        CHECK(c.max_subagents == 5u);
        CHECK(c.keep_out == std::vector<std::string>{s.kept.string()});
        CHECK(!c.memory_dir.empty() && c.memory_dir == main_snap->config.memory_dir);
        CHECK(c.limited);
    }
    CHECK(snap->config.model == "model-of-" + second);
    // cx1's Codex home is for the account it had when the home was first used, whatever the main tab is on now: a tab on
    // another one is refused in words, and nothing is started.
    for (const std::string& id : {main_tab, other_account}) {
        const auto refused = eng.drivers().start_driver(id);
        CHECK(!refused.is_ok() && refused.message().find("cx1's codex login is the account codex-sub's") != std::string::npos);
    }
    CHECK(host2.launches.empty());
    const auto started = eng.drivers().start_driver(second);
    CHECK(started.is_ok());
    if (!started.is_ok()) std::fprintf(stderr, "second tab: %s\n", started.message().c_str());
    CHECK(host2.launches.size() == 1);
    // A driver that runs and may not start any more gets no other turn.
    auto moved = eng.drivers().session(second)->config;
    moved.account = "codex-spare";
    const auto changed = eng.drivers().create_or_update_session(moved);
    CHECK(!changed.is_ok() && !eng.drivers().session(second)->driver_alive);
    CHECK(host2.launches.size() == 1);
    moved.account = "codex-sub";
    CHECK(eng.drivers().create_or_update_session(moved).is_ok());
    eng.close();

    const fs::path home = s.state / "harness" / "codex" / "cx1";
    const fs::path aside = home.parent_path() / ".aside-cx1-codex-sub";
    fs::create_directories(home / ".codex", ec);
    write_file(home / ".codex" / "auth.json", "MADE-UP-LOGIN");
    // One tab has talked: its conversation belongs to the login kept in this home.
    {
        auto files = nexus::app::store::make_os_fs();
        std::unique_ptr<nexus::app::store::Store> st;
        CHECK(nexus::app::store::Store::open(*files, (s.state / "store").string(), nexus::app::store::OpenOptions{}, st).is_ok());
        const std::string kind(drv::DriverSessionManager::kSessionKind);
        const auto kept = st ? st->get(kind, second) : std::nullopt;
        CHECK(kept.has_value());
        std::string record = kept ? std::string(kept->value.begin(), kept->value.end()) : "";
        const std::string none = R"("vendor_session_id":"")";
        CHECK(record.find(none) != std::string::npos);
        record.replace(record.find(none), none.size(), R"("vendor_session_id":"made-up-thread")");
        CHECK(st->transact([&](nexus::app::store::Transaction& tx) {
            return tx.put(kind, second, nexus::app::store::Bytes(record.begin(), record.end()),
                          nexus::app::store::SchemaVersion{1, 1, 1});
        }).is_ok());
    }

    // A malformed account is missing from the partial roster. The other account survives, but cannot use its login.
    const fs::path accounts = s.state / "nexus-config/accounts.json";
    const std::string good_accounts = read_file(accounts);
    std::string broken_accounts = good_accounts;
    const std::string codex = R"("name":"codex-sub","provider":"codex")";
    const auto at = broken_accounts.find(codex);
    CHECK(at != std::string::npos);
    if (at == std::string::npos) return;
    broken_accounts.replace(at, codex.size(), R"("name":"codex-sub","provider":false)");
    write_file(accounts, broken_accounts);
    {
        RecordingHost partial_host;
        engine::UnifiedServerEngine partial(config_for(s, clock, &partial_host, config.wall_exec_bin));
        const auto opened_partial = partial.open();
        CHECK(opened_partial.ok());
        if (!opened_partial.ok()) return;
        CHECK(read_file(home / ".codex" / "auth.json") == "MADE-UP-LOGIN");
        CHECK(!fs::exists(aside));
        const auto bound = partial.store().get("roster", "home:codex/cx1");
        CHECK(bound && std::string(bound->value.begin(), bound->value.end()) == "codex-sub");
        const auto* kept_tab = partial.drivers().session(second);
        CHECK(kept_tab && kept_tab->config.account == "codex-sub");
        CHECK(kept_tab && kept_tab->vendor_session_id == "made-up-thread");
        const auto refused = partial.drivers().start_driver(main_tab);
        CHECK(!refused.is_ok());
        CHECK(refused.message().find("cx1's codex login is the account codex-sub's") != std::string::npos);
        CHECK(partial_host.launches.empty());
        partial.close();
    }

    // A complete roster explicitly unlinks the account. The home goes aside and the old conversation is detached.
    write_file(accounts, good_accounts);
    const fs::path ais = s.state / "nexus-config/ais.json";
    std::string text = read_file(ais);
    const std::string both = R"("accounts":["codex-sub","codex-spare"])";
    CHECK(text.find(both) != std::string::npos);
    text.replace(text.find(both), both.size(), R"("accounts":["codex-spare"])");
    write_file(ais, text);
    RecordingHost host3;
    engine::UnifiedServerEngine later(config_for(s, clock, &host3, config.wall_exec_bin));
    CHECK(later.open().ok());
    CHECK(read_file(aside / ".codex" / "auth.json") == "MADE-UP-LOGIN");
    CHECK(!fs::exists(home / ".codex" / "auth.json") && fs::is_directory(home));
    CHECK(later.drivers().session(second)->vendor_session_id.empty());
    for (const std::string& id : {main_tab, second, other_account}) {
        CHECK(later.drivers().session(id)->config.account == "codex-spare");
        const auto on = later.drivers().start_driver(id);
        CHECK(on.is_ok());
        if (!on.is_ok()) std::fprintf(stderr, "after the unlink: %s\n", on.message().c_str());
    }
    later.close();
}

// Grok and Antigravity are never told the session's model; Muse is (as its session starts). Each AI's answer is checked
// exactly: Muse told, Grok and Antigravity not, so a crash or any other failure fails the test. The day Grok or
// Antigravity is told its model, its "not told" check fails by name: flip it to "told" in that pull request.
void acp_model() {
    Scratch s;
    write_roster(s, true_binary(), 7);
    RecordingHost host;
    std::vector<std::string> written;
    // Each session's open is answered with a session id, so its first prompt goes (row 2.3).
    host.inner.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
        written.emplace_back(line);
        // Muse's start, one request after another (muse_host.cpp).
        if (auto muse = drv::muse_answers::at_start(line, "root"); !muse.empty()) return muse;
        if (line.find("\"method\":\"session/new\"") == std::string_view::npos &&
            line.find("\"method\":\"session/start\"") == std::string_view::npos)
            return {};
        const auto at = line.find("\"id\":");
        if (at == std::string_view::npos) return {};
        const auto end = line.find_first_not_of("0123456789", at + 5);
        const std::string id(line.substr(at + 5, end - at - 5));
        return {"{\"jsonrpc\":\"2.0\",\"id\":" + id +
                ",\"result\":{\"sessionId\":\"root\",\"session\":{\"sessionId\":\"root\"}}}"};
    });
    bus::ManualClock clock;
    const auto config = config_for(s, clock, &host, fake_wall_exec(s));
    engine::UnifiedServerEngine eng(config);
    const auto opened = eng.open();
    CHECK(opened.ok());
    if (!opened.ok()) return;
    auto told_model = [&](const char* name) -> std::optional<bool> {
        const std::string id = session_of(eng, name);
        if (id.empty()) return std::nullopt;
        drv::SessionConfig chosen = eng.drivers().session(id)->config;
        chosen.model = std::string("model-") + name;
        if (!eng.drivers().create_or_update_session(chosen).is_ok()) return std::nullopt;
        written.clear();
        const std::size_t before = host.launches.size();
        if (!eng.drivers().start_driver(id).is_ok() || host.launches.size() != before + 1) return std::nullopt;
        if (!eng.drivers().submit_prompt(id, "hello").is_ok()) return std::nullopt;
        for (int i = 0; i < drv::muse_answers::kStartPolls; ++i) {
            if (!eng.drivers().poll_session(id, 0, clock.now_ms()).is_ok()) return std::nullopt;
        }
        if (eng.drivers().session(id)->open_turn == 0) return std::nullopt;
        bool told = any_arg_contains(host.launches.back().spec.argv, chosen.model);
        for (const auto& line : written) told = told || line.find(chosen.model) != std::string::npos;
        return told;
    };
    const auto muse = told_model("mu1");
    CHECK(muse.has_value() && *muse);
    // EXPECTED TO FAIL in v1's terms (row 1.16, after row 2.3): v1 sets the model on the ACP session
    // (session/set_model, session/set_config_option; drivers/rpc/nexus_rpc/backends.py:2084, 2342-2365).
    const auto grok = told_model("gk1");
    CHECK(grok.has_value() && !*grok);
    const auto agy = told_model("ag1");
    CHECK(agy.has_value() && !*agy);
    eng.close();
}

// Row 1.16 part 2: the standing instructions and memory index reach each harness as v1 hands them over
// (app/drivers/startup_text.h): the project's AGENTS.md block for all five; the memory and its MEMORY.md index for
// Codex, Grok, Antigravity and Muse (Claude reads its own from its auto-memory directory); Claude on initialize's
// appendSystemPrompt, Codex on thread/start's developerInstructions, Antigravity on session/new's
// _meta.antigravity.systemPrompt.append, Grok as a nexus://ai/startup resource and Muse as a text part, first in the
// first prompt only.
void startup_text_handed_over() {
    Scratch s;
    write_roster(s, true_binary(), 7);
    RecordingHost host;
    std::vector<std::string> written;
    host.inner.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
        written.emplace_back(line);
        // Codex answers initialize, so its boot goes on to thread/start.
        drv::JsonValue doc;
        if (drv::parse_json(line, doc).is_ok() && doc.get_str("method").value_or("") == "initialize" &&
            doc.get_u64("id").has_value()) {
            return {"{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(*doc.get_u64("id")) + ",\"result\":{}}"};
        }
        // Codex's account is read before its thread opens, Muse's as its driver starts (row 2.5).
        if (doc.get_str("method").value_or("") == "account/read" && doc.get_u64("id").has_value()) {
            return {"{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(*doc.get_u64("id")) +
                    ",\"result\":{\"account\":{\"type\":\"chatgpt\",\"planType\":\"plus\"},"
                    "\"state\":\"accountLogin\",\"credentialRequired\":true}}"};
        }
        if (doc.get_str("method").value_or("") == "usage/refresh" && doc.get_u64("id").has_value()) {
            return {"{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(*doc.get_u64("id")) +
                    ",\"result\":{\"subscriptionActive\":true,\"tierName\":\"Fixture\"}}"};
        }
        // The open is answered too: Grok, Antigravity and Muse are given their first prompt only then (row 2.3).
        const std::string method = doc.get_str("method").value_or("");
        if (method != "session/start") {
            if (auto muse = drv::muse_answers::at_start(line, "fixture-sid"); !muse.empty()) return muse;
        }
        if ((method == "session/new" || method == "session/start") && doc.get_u64("id").has_value()) {
            return {"{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(*doc.get_u64("id")) +
                    ",\"result\":{\"sessionId\":\"fixture-sid\",\"session\":{\"sessionId\":\"fixture-sid\"}}}"};
        }
        return {};
    });
    bus::ManualClock clock;
    const auto config = config_for(s, clock, &host, fake_wall_exec(s));
    engine::UnifiedServerEngine eng(config);
    const auto opened = eng.open();
    CHECK(opened.ok());
    if (!opened.ok()) return;
    const std::string rules = "Never say FIXTURE-RULE-WORD.";
    std::uint64_t now = 1000;
    for (const char* name : {"cl1", "cx1", "gk1", "ag1", "mu1"}) {
        const std::string id = session_of(eng, name);
        CHECK(!id.empty());
        if (id.empty()) continue;
        const auto& cfg = eng.drivers().session(id)->config;
        const std::string harness(drv::harness_name(cfg.harness));
        write_file(fs::path(cfg.project_dir) / "AGENTS.md", rules + "\n");
        write_file(fs::path(cfg.memory_dir) / "MEMORY.md", std::string("- [note](note.md) ") + name + " remembers\n");
        written.clear();
        const auto started = eng.drivers().start_driver(id);
        CHECK(started.is_ok());
        if (!started.is_ok()) {
            std::fprintf(stderr, "%s start: %s\n", name, started.message().c_str());
            continue;
        }
        for (int i = 0; i < 4; ++i) (void)eng.drivers().poll_session(id, 0, now += 10);
        for (int i = 0; i < drv::muse_answers::kStartPolls; ++i) (void)eng.drivers().poll_session(id, 0, now += 10);
        CHECK(eng.drivers().submit_prompt(id, "first").is_ok());
        for (int i = 0; i < 4; ++i) (void)eng.drivers().poll_session(id, 0, now += 10);
        const std::string agents_block = std::string(drv::kProjectAgentsBegin) + "\nThe project's rules, from " +
                                         cfg.project_dir + "/AGENTS.md:\n\n" + rules + "\n\n" +
                                         std::string(drv::kProjectAgentsEnd);
        std::string memory_real = cfg.memory_dir;
        (void)drv::posix_realpath(cfg.memory_dir, memory_real);
        const std::string memory = std::string("Your memory is the directory ") + memory_real + ".";
        const std::string index = std::string("as it stood when this conversation began:\n\n- [note](note.md) ") +
                                  name + " remembers";
        // The one line that carries the instructions, by harness, and that it carries them whole.
        auto carrier = [&](const char* method) -> std::string {
            for (const auto& l : written) {
                if (l.find(method) != std::string::npos) return l;
            }
            return {};
        };
        drv::JsonValue doc;
        std::string carried;
        if (harness == "claude") {
            const std::string l = carrier("\"initialize\"");
            if (drv::parse_json(l, doc).is_ok() && doc.get("request") != nullptr)
                carried = doc.get("request")->get_str("appendSystemPrompt").value_or("");
        } else if (harness == "codex") {
            const std::string l = carrier("\"thread/start\"");
            if (drv::parse_json(l, doc).is_ok() && doc.get("params") != nullptr)
                carried = doc.get("params")->get_str("developerInstructions").value_or("");
        } else if (harness == "antigravity") {
            const std::string l = carrier("\"session/new\"");
            if (drv::parse_json(l, doc).is_ok() && doc.get("params") != nullptr) {
                const auto* meta = doc.get("params")->get("_meta");
                const auto* agy = meta != nullptr ? meta->get("antigravity") : nullptr;
                const auto* sp = agy != nullptr ? agy->get("systemPrompt") : nullptr;
                carried = sp != nullptr ? sp->get_str("append").value_or("") : "";
            }
        } else {
            const char* method = harness == "grok" ? "\"session/prompt\"" : "\"turn/start\"";
            const std::string l = carrier(method);
            if (drv::parse_json(l, doc).is_ok() && doc.get("params") != nullptr) {
                const auto* parts = doc.get("params")->get(harness == "grok" ? "prompt" : "input");
                const auto* arr = parts != nullptr ? parts->as_array() : nullptr;
                if (arr != nullptr && !arr->empty()) {
                    const auto& first = arr->front();
                    if (harness == "grok" && first.get_str("type").value_or("") == "resource" &&
                        first.get("resource") != nullptr &&
                        first.get("resource")->get_str("uri").value_or("") == "nexus://ai/startup") {
                        carried = first.get("resource")->get_str("text").value_or("");
                    } else if (harness == "muse" && first.get_str("type").value_or("") == "text") {
                        carried = first.get_str("text").value_or("");
                        CHECK(carried.size() >= 2 && carried.compare(carried.size() - 2, 2, "\n\n") == 0);
                    }
                }
            }
        }
        CHECK(carried.find(agents_block) != std::string::npos);
        // nexus's own words for every AI, and the project shell named only to the harnesses that work through it.
        CHECK(carried.find(drv::kAiSetupGuide) != std::string::npos);
        CHECK(carried.find(drv::kFileAccessRule) != std::string::npos);
        CHECK((carried.find("nexus_project project_shell tool there") != std::string::npos) ==
              drv::uses_project_shell(cfg.harness));
        if (carried.find(agents_block) == std::string::npos) std::fprintf(stderr, "%s carried:\n%s\n", name, carried.c_str());
        if (harness == "claude") {
            CHECK(carried.find("Your memory is the directory") == std::string::npos);  // Claude reads its own
        } else {
            CHECK(carried.find(memory) != std::string::npos);
            CHECK(carried.find(index) != std::string::npos);
        }
    }
    eng.close();
}

// Row 1.16 part 2b: cx1's committed definition (a made-up registry row and home checkout, answered in memory by
// committed_definition_rig.h), read at open with git through the walled runner as cx1's own seat, and handed to Codex
// first in its developerInstructions, as v1's launcher puts the resolved text before the project's AGENTS.md block.
fs::path s_identities(const Scratch& s) { return s.state / "nexus-config" / "identities.json"; }

struct CommittedRig {
    Scratch s;
    RecordingHost host;
    std::vector<std::string> written;
    bus::ManualClock clock;
    std::shared_ptr<committed_rig::GitBackend> backend = std::make_shared<committed_rig::GitBackend>();
    committed_rig::StandInWall wall;
    fs::path home;
    engine::EngineConfig config;

    CommittedRig() {
        write_roster(s, true_binary(), 7);
        // cx1's home: it names no instance, so it works in <state>/work/cx1, the session's project directory.
        home = s.state / "work" / "cx1";
        std::error_code ec;
        fs::create_directories(home, ec);
        committed_rig::Checkout k;
        k.top = home.string();
        k.files["README.md"] = {"100644", "Committed CX1-README-WORD.\n"};
        backend->checkouts[home.string()] = k;
        host.inner.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
            written.emplace_back(line);
            drv::JsonValue doc;
            if (drv::parse_json(line, doc).is_ok() && doc.get_str("method").value_or("") == "initialize" &&
                doc.get_u64("id").has_value()) {
                return {"{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(*doc.get_u64("id")) + ",\"result\":{}}"};
            }
            // Codex's account is read before its thread opens (row 2.5).
            if (doc.get_str("method").value_or("") == "account/read" && doc.get_u64("id").has_value()) {
                return {"{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(*doc.get_u64("id")) +
                        ",\"result\":{\"account\":{\"type\":\"chatgpt\",\"planType\":\"plus\"}}}"};
            }
            return {};
        });
        config = config_for(s, clock, &host, fake_wall_exec(s));
        config.async_jobs_manual_executor = true;
        config.walled_process_backend_override = backend;
        config.seat_wall_builder_override = &wall;
        config.git_program = "/usr/bin/git";
        config.committed_definition_source = [this](const std::string& ai)
            -> std::optional<drv::CommittedInstructionsRequest> {
            if (ai != "cx1") return std::nullopt;
            drv::CommittedInstructionsRequest d;
            d.ai_name = "cx1";
            d.harness = "codex";
            d.home_repo_dir = home.string();
            d.prefix = "You are cx1, a made-up AI.";
            d.files = {"README.md"};
            return d;
        };
    }

    // Everything queued off the loop run and landed, as the engine's loop does it; the runs made.
    int settle(engine::UnifiedServerEngine& eng) {
        int runs = 0;
        (void)eng.drain_async_completions();  // the loop's pass that takes a start's wanted definition
        while (runs < 200 && eng.async_jobs().run_next_manual_work()) {
            (void)eng.drain_async_completions();
            ++runs;
        }
        return runs;
    }

    // cx1's developerInstructions on thread/start, after starting its driver and letting its definition land.
    std::string start_cx1(engine::UnifiedServerEngine& eng) {
        const std::string id = session_of(eng, "cx1");
        if (id.empty()) return "<no session>";
        written.clear();
        if (!eng.drivers().start_driver(id).is_ok()) return "<no start>";
        (void)settle(eng);
        std::uint64_t now = 1000;
        for (int i = 0; i < 4; ++i) (void)eng.drivers().poll_session(id, 0, now += 10);
        for (const auto& l : written) {
            drv::JsonValue doc;
            if (l.find("\"thread/start\"") != std::string::npos && drv::parse_json(l, doc).is_ok() &&
                doc.get("params") != nullptr)
                return doc.get("params")->get_str("developerInstructions").value_or("");
        }
        return "<no thread/start>";
    }

    std::string v1_text() const {
        return "You are cx1, a made-up AI.\n\nHome checkout: " + home.string() +
               "\n\nnova-config friend: {\"name\": \"cx1\", \"harness\": \"codex\"}\n\n# README.md\n\nCommitted "
               "CX1-README-WORD.\n";
    }
};

// Each start reads its own definition, off the loop, before anything of the driver is spawned (v1: ai_identity.resolve
// in the launcher, at every start).
void committed_definition_through_the_wall() {
    using Wait = drv::DriverSessionManager::DefinitionWait;
    CommittedRig r;
    engine::UnifiedServerEngine eng(r.config);
    const auto opened = eng.open();
    CHECK(opened.ok());
    if (!opened.ok()) {
        std::fprintf(stderr, "open: %s\n", opened.what.c_str());
        return;
    }
    // Nothing is read at open.
    (void)eng.drain_async_completions();
    CHECK(r.backend->argvs.empty() && !eng.async_jobs().run_next_manual_work());

    // The start waits: ok, nothing spawned, and the two prompts given meanwhile stay in the queue in order.
    const std::string id = session_of(eng, "cx1");
    CHECK(eng.drivers().submit_prompt(id, "first").is_ok());
    CHECK(eng.drivers().submit_prompt(id, "second").is_ok());
    CHECK(r.host.launches.empty());
    CHECK(eng.drivers().definition_wait(id) == Wait::Wanted);
    const auto* snap = eng.drivers().session(id);
    CHECK(snap->queue.size() == 2 && snap->queue[0].text == "first" && snap->queue[1].text == "second");
    (void)eng.drain_async_completions();
    CHECK(eng.drivers().definition_wait(id) == Wait::Loading);
    CHECK(r.backend->argvs.empty());  // queued, not run: nothing of it waited on the loop
    CHECK(r.settle(eng) == 5);        // rev-parse twice, then ls-tree, cat-file -s and cat-file blob for README.md
    for (const auto& a : r.backend->argvs) {
        // Each run is git in cx1's home, behind cx1's own seat wall.
        CHECK(a.size() > 6 && a[0] == committed_rig::kWallExec && a[2] == "cx1" && a[4] == "/usr/bin/git" &&
              a[5] == "-C" && a[6] == r.home.string());
    }
    CHECK(r.host.launches.size() == 1);
    CHECK(eng.drivers().definition_wait(id) == Wait::None);

    // A restart reads it again: a commit made since is in its text.
    r.backend->checkouts.at(r.home.string()).files["README.md"].second = "Committed CX1-NEWER-WORD.\n";
    CHECK(eng.drivers().handle_driver_crash(id, "the rig ends it").is_ok());
    const std::string carried = r.start_cx1(eng);
    CHECK(carried.find("You are cx1, a made-up AI.") == 0);
    CHECK(carried.find("CX1-NEWER-WORD") != std::string::npos && carried.find("CX1-README-WORD") == std::string::npos);
    eng.close();
}

// The first start has its definition, whole, before the project's AGENTS.md (v1 resolves before the driver starts).
void committed_first_start() {
    CommittedRig r;
    engine::UnifiedServerEngine eng(r.config);
    CHECK(eng.open().ok());
    const std::string carried = r.start_cx1(eng);
    CHECK(carried.rfind(r.v1_text(), 0) == 0);
    if (carried.rfind(r.v1_text(), 0) != 0) std::fprintf(stderr, "carried:\n%s\n", carried.c_str());
    eng.close();
}

// A definition that cannot be read refuses the start, says why, and keeps the prompt; the next start tries again. A
// person's stop ends the wait, and the answer that lands after it starts nothing.
void committed_refused() {
    CommittedRig r;
    auto& files = r.backend->checkouts.at(r.home.string()).files;
    const auto good = files;
    files.clear();
    engine::UnifiedServerEngine eng(r.config);
    CHECK(eng.open().ok());
    const std::string id = session_of(eng, "cx1");
    CHECK(eng.drivers().submit_prompt(id, "kept").is_ok());
    CHECK(r.settle(eng) == 3);
    const auto* snap = eng.drivers().session(id);
    CHECK(r.host.launches.empty());
    CHECK(snap->driver_down && snap->last_error_message.find("README.md is not a committed regular file") != std::string::npos);
    CHECK(snap->queue.size() == 1 && snap->queue.front().text == "kept");

    files = good;
    CHECK(eng.drivers().submit_prompt(id, "again").is_ok());
    CHECK(r.settle(eng) == 5);
    CHECK(r.host.launches.size() == 1);

    CHECK(eng.drivers().handle_driver_crash(id, "the rig ends it").is_ok());
    CHECK(eng.drivers().start_driver(id).is_ok());
    (void)eng.drain_async_completions();
    CHECK(eng.drivers().definition_wait(id) == drv::DriverSessionManager::DefinitionWait::Loading);
    CHECK(eng.drivers().blank_slate(id).is_ok());
    (void)r.settle(eng);
    CHECK(r.host.launches.size() == 1);
    eng.close();
}

// The person's /restart, through the window: it stops the AI and its jobs, and the start it asks for still reads its
// definition and comes up. One that cannot be read says so in the conversation.
void committed_restart() {
    CommittedRig r;
    r.config.allow_window_prompt = [](const std::string&, const std::string& ai) { return ai == "cx1"; };
    engine::UnifiedServerEngine eng(r.config);
    CHECK(eng.open().ok());
    const std::string id = session_of(eng, "cx1");
    CHECK(eng.drivers().start_driver(id).is_ok());
    CHECK(r.settle(eng) == 5);
    CHECK(r.host.launches.size() == 1);

    nexus::app::sync::MemoryChannelPair link;
    CHECK(eng.start_sync_channel(link.server_side()).ok());
    engine::UnifiedWindowEngine window(r.config);
    CHECK(window.open(&link.window_side()).ok());
    auto* replica = window.window_sync();
    CHECK(replica != nullptr);
    if (replica == nullptr) return;
    const auto pump = [&] {
        for (int i = 0; i < 6; ++i) {
            eng.pump_sync();
            CHECK(replica->tick().is_ok());
        }
    };
    pump();
    CHECK(window.submit_session_prompt(id, "/restart").is_ok());
    pump();
    CHECK(eng.bus().stopped("cx1") && eng.async_jobs().is_ai_stopped("cx1"));
    (void)r.settle(eng);
    const auto* snap = eng.drivers().session(id);
    CHECK(r.host.launches.size() == 2);
    CHECK(snap->driver_alive && !snap->driver_down);
    if (snap->driver_down) std::fprintf(stderr, "restart: %s\n", snap->last_error_message.c_str());

    r.backend->checkouts.at(r.home.string()).files.clear();
    CHECK(window.submit_session_prompt(id, "/restart").is_ok());
    pump();
    (void)r.settle(eng);
    snap = eng.drivers().session(id);
    CHECK(r.host.launches.size() == 2 && snap->driver_down);
    CHECK(!snap->transcript.empty() && snap->transcript.back().text.find("driver: the start failed: ") != std::string::npos);
    eng.close();
}

// A swap hands an idle driver over, and the drivers file names another program since it started: the new server ends that
// driver and starts it again as it opens, and that start reads the definition too.
void committed_swap() {
    CommittedRig r;
    r.host.inner.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
        r.written.emplace_back(line);
        drv::JsonValue doc;
        if (!drv::parse_json(line, doc).is_ok() || !doc.get_u64("id").has_value()) return {};
        const std::string method = doc.get_str("method").value_or("");
        std::string result = "{}";
        if (method == "account/read") result = R"({"account":{"type":"chatgpt","planType":"plus"}})";
        else if (method == "thread/start" || method == "thread/resume") result = R"({"thread":{"id":"made-up-thread"}})";
        else if (method != "initialize") return {};
        return {"{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(*doc.get_u64("id")) + ",\"result\":" + result + "}"};
    });
    std::map<std::string, drv::HandoverProcessState> live;
    std::string id;
    {
        engine::UnifiedServerEngine eng(r.config);
        CHECK(eng.open().ok());
        id = session_of(eng, "cx1");
        CHECK(r.start_cx1(eng).find("CX1-README-WORD") != std::string::npos);
        CHECK(r.host.launches.size() == 1);
        const auto detached = eng.drivers().detach_session_for_handover(id, live[id]);
        CHECK(detached.is_ok());
        if (!detached.is_ok()) std::fprintf(stderr, "swap: %s\n", detached.message().c_str());
        std::vector<std::uint8_t> cursor;
        CHECK(eng.save_handover(cursor).ok());
        eng.close();
    }
    const fs::path other = r.s.root / "another-program";
    fs::copy_file(true_binary(), other);
    write_roster(r.s, other.string(), 7);
    r.written.clear();
    engine::UnifiedServerEngine after(r.config);
    CHECK(after.open(false, &live).ok());
    CHECK(r.host.launches.size() == 1 && after.drivers().start_waits(id));
    (void)r.settle(after);
    CHECK(r.host.launches.size() == 2);
    std::uint64_t now = 5000;
    for (int i = 0; i < 4; ++i) (void)after.drivers().poll_session(id, 0, now += 10);
    bool told = false;
    for (const auto& l : r.written) {
        told = told || (l.find("\"thread/") != std::string::npos && l.find("CX1-README-WORD") != std::string::npos);
    }
    CHECK(told);
    after.close();
}

// The production path: <state>/nexus-config/identities.json names the registry command, which is run off the loop as
// v1 ran it (`<nova-config> friend show <AI> --json <its arguments>`), and its row gives the home and files.
void committed_from_the_registry() {
    struct Registry final : nexus::app::broker::ProcessRunner {
        std::vector<std::vector<std::string>> argvs;
        std::string answer;
        int exit_code = 0;
        nexus::app::broker::CommandOutput run(const nexus::app::broker::CommandSpec& spec, int seconds,
                                              std::string_view) override {
            CHECK(seconds == 10);
            argvs.push_back(spec.argv);
            nexus::app::broker::CommandOutput out;
            out.exit_code = exit_code;
            out.stdout_text = answer;
            return out;
        }
    } registry;
    CommittedRig r;
    r.config.committed_definition_source = nullptr;
    r.config.registry_runner = &registry;
    write_file(s_identities(r.s), R"({"nova_config": ["/opt/made-up/nova-config", "--db", "/made/up"]})");
    const auto row = [&](const std::string& harness) {
        return R"({"result":{"status":"ok"},"items":[{"kind":"friend","fields":{"name":"cx1","harness":")" + harness +
               R"(","enabled":true,"startup":{"home":")" + r.home.string() +
               R"(","prefix":"You are cx1, a made-up AI.","files":["README.md"]}}}]})";
    };
    registry.answer = row("codex");
    engine::UnifiedServerEngine eng(r.config);
    CHECK(eng.open().ok());
    const std::string carried = r.start_cx1(eng);
    CHECK(carried.rfind(r.v1_text(), 0) == 0);
    if (carried.rfind(r.v1_text(), 0) != 0) std::fprintf(stderr, "carried:\n%s\n", carried.c_str());
    CHECK((registry.argvs == std::vector<std::vector<std::string>>{
              {"/opt/made-up/nova-config", "friend", "show", "cx1", "--json", "--db", "/made/up"}}));

    // The registry down, then naming another harness: each refuses the start with its reason.
    const std::string id = session_of(eng, "cx1");
    const std::size_t launched = r.host.launches.size();
    registry.exit_code = 1;
    CHECK(eng.drivers().handle_driver_crash(id, "the rig ends it").is_ok());
    CHECK(eng.drivers().start_driver(id).is_ok());
    (void)r.settle(eng);
    CHECK(eng.drivers().session(id)->last_error_message.find("nova-config could not read cx1's definition: it exited 1") !=
          std::string::npos);
    registry.exit_code = 0;
    registry.answer = row("claude");
    CHECK(eng.drivers().start_driver(id).is_ok());
    (void)r.settle(eng);
    CHECK(eng.drivers().session(id)->last_error_message ==
          "cx1 uses the claude harness in nova-config; the configured driver is codex");
    CHECK(r.host.launches.size() == launched);
    eng.close();

    // A prompt given while a start waited is kept across the server's own restart, and starts the driver then.
    registry.answer = row("codex");
    {
        engine::UnifiedServerEngine one(r.config);
        CHECK(one.open().ok());
        CHECK(one.drivers().submit_prompt(id, "across").is_ok());
        CHECK(r.host.launches.size() == launched);
        one.close();
    }
    engine::UnifiedServerEngine two(r.config);
    CHECK(two.open().ok());
    CHECK(two.drivers().session(id)->queue.size() == 1);
    // The first poll says that the old driver is gone; the next one starts what waited (restart.cpp start_owed_work).
    CHECK(two.drivers().poll_session(id, 0, 5000).is_ok());
    CHECK(two.drivers().poll_session(id, 0, 5001).is_ok());
    (void)r.settle(two);
    CHECK(r.host.launches.size() == launched + 1);
    two.close();
}

#if defined(__linux__)
std::string g_self_exe;

// The probe driver (started as Grok: argv[1] == "agent"; as Codex: "app-server"). Its orders are in probe.txt in its working directory:
// "<a file in an old home> <a file in a keep-out> <result file>", then any number of files to try to make.
int probe_driver_main(int lines) {
    // First the lines the engine writes as it starts a driver (Grok: initialize, session/new; Codex: initialize): exiting before
    // them makes start_driver's write fail (EPIPE), which is the race this avoids. Bounded: SIGALRM after 20 s.
    ::alarm(20);
    std::string line;
    for (int i = 0; i < lines && std::getline(std::cin, line); ++i) {
    }
    std::ifstream in("probe.txt");
    std::string visible, kept, result;
    if (!(in >> visible >> kept >> result)) return 90;
    std::ofstream out(result, std::ios::trunc);
    auto try_read = [](const std::string& p, int& err) {
        const int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
        err = fd >= 0 ? 0 : errno;
        if (fd >= 0) ::close(fd);
        return fd >= 0;
    };
    int err = 0;
    out << "OLD_HOME=" << (try_read(visible, err) ? 1 : 0) << " errno=" << err << "\n";
    out << "KEEP_OUT=" << (try_read(kept, err) ? 1 : 0) << " errno=" << err << "\n";
    for (std::string make; in >> make;) {
        const int fd = ::open(make.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        out << "MAKE " << make << (fd >= 0 ? " yes" : " no") << "\n";
        if (fd >= 0) ::close(fd);
    }
    out.flush();
    return 0;
}

void real_wall_keep_out() {
    Scratch s;
    // Keep the probe binary separate from both of the files the driver tries to read.
    const fs::path exe_dir = s.root / "probe-bin";
    const fs::path old_home_dir = s.home / "old-walt";
    std::error_code ec;
    fs::create_directories(exe_dir, ec);
    fs::copy_file(g_self_exe, exe_dir / "probe", fs::copy_options::overwrite_existing, ec);
    CHECK(!ec);
    fs::permissions(exe_dir / "probe", fs::perms::owner_all, fs::perm_options::replace, ec);
    const std::string probe = (exe_dir / "probe").string();
    fs::create_directories(old_home_dir, ec);
    fs::create_directories(s.state / "accounts" / "grok-sub", ec);
    write_file(old_home_dir / "note.txt", "OLD_HOME_NOTE\n");
    write_file(s.kept / "inner" / "note.txt", "OLD_HOME_NOTE\n");
    write_file(s.state / "nexus-config/accounts.json",
               R"({"version":3,"owner":"pat","accounts":[{"name":"grok-sub","provider":"grok","billing":"subscription"},)"
               R"({"name":"codex-sub","provider":"codex","billing":"subscription"}]})");
    write_file(s.state / "nexus-config/ais.json",
               R"({"version":2,"limit_keeps_out":[")" + s.kept.string() + R"("],"ais":[)"
               R"({"name":"boss","accounts":["grok-sub"],"admin":true},)"
               R"({"name":"walt","accounts":["grok-sub"],"memory":false,"old_homes":[")" +
                   old_home_dir.string() + R"("]},)"
               R"({"name":"wanda","accounts":["grok-sub"],"memory":false,"old_homes":[")" +
                   (s.kept / "inner").string() + R"("]},)"
               // willa works in a home of her own outside the state directory, reached through a link; an import brought
               // her memory. wendy works in the home beside it, her memory named inside it. Codex starts there itself (Grok, in a
               // room of its account's home).
               R"({"name":"willa","accounts":["codex-sub"],"old_homes":[")" + exe_dir.string() + R"("],)"
               R"("instances":[{"name":"main","machine":")" + short_host_name() + R"(","dir":")" +
                   (s.root / "homes/willa").string() + R"("}]},)"
               R"({"name":"wendy","accounts":["codex-sub"],"memory":")" + (s.root / "homes/wendy/working-memory").string() +
                   R"(","old_homes":[")" + exe_dir.string() + R"("],"instances":[{"name":"main","machine":")" +
                   short_host_name() + R"(","dir":")" + (s.root / "homes/wendy").string() + R"("}]}]})");
    const fs::path willa_home = s.root / "homes/willa-real", wendy_home = s.root / "homes/wendy";
    fs::create_directories(willa_home, ec);
    fs::create_directories(wendy_home / "working-memory", ec);
    fs::create_directory_symlink(willa_home, s.root / "homes/willa", ec);
    fs::create_directories(s.state / "ais/willa/memory", ec);
    write_file(s.state / "ais/willa/memory/MEMORY.md", "- willa remembers\n");
    write_file(s.state / "ais/willa" / engine::kImportedMemoryMark, "");
    write_file(s.state / "nexus-config/driver-launch.json",
               R"({"version":1,"binaries":{"grok":")" + probe + R"(","codex":")" + probe + R"("}})");

    engine::EngineConfig config;
    config.state_dir = s.state.string();
    config.game_dir = NEXUS_TEST_REPO_ROOT;
    config.repo_root = NEXUS_TEST_REPO_ROOT;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7ac";
    config.login_home = s.home.string();
    engine::UnifiedServerEngine eng(config);  // the real process host and the real wall
    const auto opened = eng.open();
    CHECK(opened.ok());
    if (!opened.ok()) {
        std::fprintf(stderr, "open: %s\n", opened.what.c_str());
        return;
    }
    // A room harness can start even when its old home is inside a keep-out, because the driver does not get that grant.
    for (const auto& [name, old_dir] : {std::pair{"walt", old_home_dir}, std::pair{"wanda", s.kept / "inner"}}) {
        const std::string id = session_of(eng, name);
        CHECK(!id.empty());
        if (id.empty()) continue;
        const auto* snap = eng.drivers().session(id);
        CHECK(snap->config.read_dirs == std::vector<std::string>{old_dir.string()});
        const fs::path account = snap->config.account_home;
        CHECK(account.is_absolute());
        if (!account.is_absolute()) continue;
        const fs::path room = account / "room";
        fs::create_directories(room, ec);
        CHECK(!ec);
        for (const auto& dir : {account, room}) {
            fs::permissions(dir, fs::perms::owner_all, fs::perm_options::replace, ec);
            CHECK(!ec);
        }
        const fs::path result = account / ".grok" / "probe-result.txt";
        write_file(room / "probe.txt", (old_dir / "note.txt").string() + " " + (s.kept / "secret.txt").string() +
                                           " " + result.string() + "\n");
        const auto st = eng.drivers().start_driver(id);
        CHECK(st.is_ok());
        if (!st.is_ok()) std::fprintf(stderr, "%s start: %s\n", name, st.message().c_str());
        // Bounded: at most 500 polls of 20 ms plus 10 ms each.
        for (int i = 0; st.is_ok() && i < 500; ++i) {
            (void)eng.drivers().poll_session(id, 20, static_cast<std::uint64_t>(100000 + i * 30));
            const auto* running = eng.drivers().session(id);
            if (running != nullptr && !running->driver_alive) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        const std::string out = read_file(result);
        CHECK(out.find("OLD_HOME=0") != std::string::npos);
        CHECK(out.find("KEEP_OUT=0") != std::string::npos);
        if (out.find("OLD_HOME=0") == std::string::npos || out.find("KEEP_OUT=0") == std::string::npos) {
            std::fprintf(stderr, "%s probe said:\n%s\n", name, out.c_str());
        }
    }
    const std::string willa = session_of(eng, "willa"), wendy = session_of(eng, "wendy");
    CHECK(!willa.empty() && !wendy.empty());
    if (!willa.empty() && !wendy.empty()) {
        const auto& w = eng.drivers().session(willa)->config;
        CHECK(w.project_dir == willa_home.string());
        CHECK(w.memory_dir == (willa_home / "working-memory").string());
        CHECK(read_file(willa_home / "working-memory/MEMORY.md") == "- willa remembers\n");
        CHECK(!fs::exists(s.state / "ais/willa/memory"));
        CHECK(eng.drivers().session(wendy)->config.project_dir == wendy_home.string());
        // nexus_ssh copy and the board land in the home too.
        const auto roots = nexus::app::broker::ssh_copy_roots_for(
            eng.broker().directory(),
            nexus::app::broker::CallerContext{"willa", "pat", "", false, "s", false, {}, {}, ""});
        CHECK(roots.size() == 1 && roots.front().path == willa_home.string());

        // Each writes her home and the memory in it, and never the other's, the state directory or their parent.
        const auto run = [&](const std::string& sid, const fs::path& own, const fs::path& other) {
            const fs::path result = own / "probe-result.txt";
            write_file(own / "probe.txt", "/none /none " + result.string() + " " + (own / "made").string() + " " +
                                              (own / "working-memory/made").string() + " " + (other / "stray").string() +
                                              " " + (other / "working-memory/stray").string() + " " +
                                              (s.root / "homes/stray").string() + " " + (s.state / "stray").string() +
                                              "\n");
            const auto st = eng.drivers().start_driver(sid);
            CHECK(st.is_ok());
            if (!st.is_ok()) std::fprintf(stderr, "%s start: %s\n", own.c_str(), st.message().c_str());
            for (int i = 0; st.is_ok() && i < 500; ++i) {
                (void)eng.drivers().poll_session(sid, 20, static_cast<std::uint64_t>(200000 + i * 30));
                const auto* snap = eng.drivers().session(sid);
                if (snap != nullptr && !snap->driver_alive) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            const std::string out = read_file(result);
            std::size_t yes = 0, no = 0;
            for (std::size_t at = 0; (at = out.find(" yes\n", at)) != std::string::npos; ++at) ++yes;
            for (std::size_t at = 0; (at = out.find(" no\n", at)) != std::string::npos; ++at) ++no;
            CHECK(yes == 2 && no == 4);
            CHECK(fs::exists(own / "made") && fs::exists(own / "working-memory/made"));
            CHECK(!fs::exists(other / "stray") && !fs::exists(other / "working-memory/stray"));
            if (yes != 2 || no != 4) std::fprintf(stderr, "probe said:\n%s\n", out.c_str());
        };
        run(willa, willa_home, wendy_home);
        run(wendy, wendy_home, willa_home);
    }
    eng.close();
}
#endif

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
#if defined(__linux__)
    if (mode == "agent" || mode == "app-server") return probe_driver_main(mode == "agent" ? 2 : 1);
    char exe[4096];
    const ssize_t en = ::readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (en > 0) {
        exe[en] = '\0';
        g_self_exe = exe;
    }
#endif
    if (mode == "one-memory") {
        one_memory();
    } else if (mode == "acp-model") {
        acp_model();
    } else if (mode == "api-billed") {
        api_billed_at_every_open();
    } else if (mode == "every-tab") {
        every_tab_is_settled();
    } else if (mode == "startup-text") {
        startup_text_handed_over();
    } else if (mode == "committed-definition") {
        committed_definition_through_the_wall();
    } else if (mode == "committed-first-start") {
        committed_first_start();
    } else if (mode == "committed-refused") {
        committed_refused();
    } else if (mode == "committed-restart") {
        committed_restart();
    } else if (mode == "committed-swap") {
        committed_swap();
    } else if (mode == "committed-registry") {
        committed_from_the_registry();
    } else if (mode == "real-wall") {
#if defined(__linux__)
        real_wall_keep_out();
#else
        std::printf("app_engine_roster_settings_test real-wall: Linux only, nothing run\n");
#endif
    } else {
#if defined(__linux__)
        roster_warns_about_ai_directories_in_system_roots();
#endif
        every_setting_every_harness();
    }
    std::printf("app_engine_roster_settings_test %s: %d checks, %d failed\n", mode.c_str(), g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
