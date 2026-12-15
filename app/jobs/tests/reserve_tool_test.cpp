// nexus_reserve parity with v1 (main, tools/reserve): the tool's schema, answers and errors; set and its grant;
// run and sandbox over a scripted job host (no processes, no sleeps: time is a counter the fake sleep advances);
// the no-slot error and exit 75; the job lease kept by renewal; protected project paths; and the pool's own fixes
// (CSPRNG tokens, PR #1354; memory never ahead of a failed store write, state.md M11).
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "check.h"
#include "jobs/jobs.h"
#include "jobs/reserve_tool.h"
#include "starlark/json_lite.h"

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace jl = nexus::starlark::detail;
using namespace nexus::app::jobs;
using nexus::core::platform::Code;
using nexus::core::platform::Status;

namespace {

void phase(const char* name) { std::printf("-- %s\n", name); }

class Caps final : public CapabilityChecker {
public:
    std::set<std::pair<std::string, std::string>> grants;
    bool granted(const std::string& p, const std::string& c) const override { return grants.count({p, c}) > 0; }
};

class FailingStore final : public ReserveStore {
public:
    bool fail = false;
    Status load(int& capacity, std::vector<ReserveLease>& leases) override {
        capacity = 1;
        leases.clear();
        return Status{};
    }
    Status save(int, const std::vector<ReserveLease>&) override {
        return fail ? Status{Code::os, 5, "disk full"} : Status{};
    }
};

// A job host whose command is a script over fake time.
class FakeJobs final : public ReserveJobHost {
public:
    std::vector<JobSpec> started;
    int cancels = 0;
    bool cancelled = false;
    std::function<bool(ReserveJobHost::Progress&)> on_poll;  // true: the command ended
    Status start(const JobSpec& spec, std::uint64_t& id) override {
        started.push_back(spec);
        id = started.size();
        return Status{};
    }
    Status poll(std::uint64_t, Progress& out) override {
        if (cancelled) {
            out.ended = true;
            out.exit = -1;
            return Status{};
        }
        out.ended = on_poll ? on_poll(out) : true;
        return Status{};
    }
    Status cancel(std::uint64_t) override {
        ++cancels;
        cancelled = true;
        return Status{};
    }
};

struct World {
    ManualClock clock{1700000000};
    MemoryAuditSink sink;
    AuditLog audit{clock, &sink};
    Caps caps;
    MemoryReserveStore store;
    ReservePool pool{clock, audit, &store, &caps};
    FakeJobs jobs;
    std::int64_t ms = 1700000000LL * 1000;
    int sleeps = 0;
    ReserveToolEnv env;
    fs::path root;
    ReserveCaller caller;

    explicit World(const char* name) {
        env.pool = &pool;
        env.jobs = &jobs;
        env.now_ms = [this]() { return ms; };
        env.sleep_ms = [this](int d) {
            ++sleeps;
            ms += d;
            clock.set(ms / 1000);
        };
        root = fs::temp_directory_path() / ("nexus-reserve-tool-" + std::string(name) + "-" +
#if !defined(_WIN32)
                                            std::to_string(::getpid())
#else
                                            std::string("w")
#endif
                                           );
        fs::remove_all(root);
        fs::create_directories(root / "project" / ".git" / "hooks");
        fs::create_directories(root / "state");
        std::ofstream(root / "project" / ".git" / "config") << "[core]\n";
        caller.owner = "4101";
        caller.principal = "emma";
        caller.project = (root / "project").string();
        caller.state_dir = (root / "state").string();
    }
    ~World() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    ReserveToolAnswer call(const std::string& json) { return reserve_tool_call(env, caller, json); }
    ReserveToolAnswer call_as(const std::string& owner, const std::string& json) {
        ReserveCaller c = caller;
        c.owner = owner;
        return reserve_tool_call(env, c, json);
    }
};

jl::JsonObject obj(const ReserveToolAnswer& a) {
    jl::JsonValue v;
    std::string err;
    if (!jl::parse_json(a.text, v, err) || v.as_object() == nullptr) return {};
    return *v.as_object();
}

std::string str(const jl::JsonObject& o, const char* k) {
    auto it = o.find(k);
    return (it != o.end() && it->second.as_string() != nullptr) ? *it->second.as_string() : std::string();
}

std::int64_t num(const jl::JsonObject& o, const char* k) {
    auto it = o.find(k);
    if (it == o.end()) return -999;
    const auto* i = std::get_if<std::int64_t>(&it->second.data);
    return i != nullptr ? *i : -999;
}

std::string lease_of(const ReserveToolAnswer& a) {
    auto o = obj(a);
    auto it = o.find("your_lease");
    if (it == o.end() || it->second.as_object() == nullptr) return {};
    return str(*it->second.as_object(), "lease");
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

void schema_is_v1s() {
    phase("schema_is_v1s");
    jl::JsonValue v;
    std::string err;
    CHECK(jl::parse_json(kReserveToolInputSchema, v, err));
    CHECK(has(kReserveToolInputSchema, R"("enum":["status","acquire","renew","release","set","run","sandbox"])"));
    CHECK(has(kReserveToolInputSchema, R"("additionalProperties":false)"));
    CHECK(has(kReserveToolDescription, "no slot within waitSeconds is a distinct error (helper exit 75"));
}

void pool_verbs_answer_as_v1() {
    phase("pool_verbs_answer_as_v1");
    World w("verbs");
    ReserveToolAnswer a = w.call(R"({"action":"status"})");
    CHECK(a.exit == 0 && !a.is_error && a.text.back() == '\n');
    auto o = obj(a);
    CHECK(str(o, "state") == "status" && num(o, "capacity") == 1 && num(o, "available") == 1);
    CHECK(has(str(o, "pool"), "this nexus server's reservations"));
    CHECK(o.count("your_lease") == 0);

    a = w.call(R"({"action":"acquire","minutes":5})");
    o = obj(a);
    const std::string lease = lease_of(a);
    CHECK(str(o, "state") == "held" && num(o, "available") == 0 && lease.size() == 32);
    CHECK(!has(a.text, "\"token\"") && !has(a.text, "\"slots\"") && !has(a.text, "\"job\""));

    // Another session finds it busy: an answer, not an error (v1 exit 0).
    a = w.call_as("4102", R"({"action":"acquire"})");
    CHECK(a.exit == 0 && !a.is_error && str(obj(a), "state") == "busy");

    a = w.call(R"({"action":"renew","lease":")" + lease + R"(","minutes":30})");
    CHECK(str(obj(a), "state") == "held" && lease_of(a) == lease);
    a = w.call(R"({"action":"renew","lease":"00000000000000000000000000000000"})");
    CHECK(a.exit == 1 && a.is_error && a.text == "the lease does not match the active reservation");
    a = w.call(R"({"action":"release","lease":")" + lease + R"("})");
    o = obj(a);
    CHECK(str(o, "state") == "released" && num(o, "available") == 1);
    a = w.call(R"({"action":"release","lease":")" + lease + R"("})");
    CHECK(str(obj(a), "state") == "no_lease");
}

void requests_refused_as_v1() {
    phase("requests_refused_as_v1");
    World w("refused");
    CHECK(w.call("{nope").text == "invalid reservation request");
    CHECK(w.call(R"({"action":"status","colour":"red"})").text == "invalid reservation arguments");
    CHECK(w.call(R"({"action":"acquire","slots":"2"})").text == "invalid reservation arguments");
    // The job mark is the server's, never the caller's: a lease it could not renew or release would follow.
    CHECK(w.call(R"({"action":"acquire","job":true})").text == "invalid reservation arguments");
    CHECK(w.call(R"({"action":"acquire","argv":["true"]})").text == "execution arguments apply only to a job");
    CHECK(w.call(R"({"action":"status","waitSeconds":3})").text == "execution arguments apply only to a job");
    CHECK(w.call(R"({"action":"status","minutes":3})").text == "minutes applies to acquire or renew");
    CHECK(w.call(R"({"action":"acquire","minutes":121})").text == "minutes must be between 1 and 120");
    CHECK(w.call(R"({"action":"renew"})").text == "supply the lease only for renew or release");
    CHECK(w.call(R"({"action":"acquire","slots":2})").text ==
          "slots is the number of slots to take, 1 to this host's capacity, 1; 2 asked");
    CHECK(w.call(R"({"action":"acquire","slots":1,"exclusive":true})").text ==
          "exclusive takes every slot; give slots or exclusive, not both");
    CHECK(w.call(R"({"action":"launch"})").text == "unknown reservation action");
    std::string big = R"({"action":"status","lease":")" + std::string(70000, 'a') + "\"}";
    CHECK(w.call(big).text == "invalid reservation request");
}

void set_needs_the_grant() {
    phase("set_needs_the_grant");
    World w("set");
    ReserveToolAnswer a = w.call(R"({"action":"set","slots":4})");
    CHECK(a.exit == 1 && has(a.text, "requires the reserve.set capability, which emma does not hold"));
    CHECK(num(obj(w.call(R"({"action":"status"})")), "capacity") == 1);
    w.caps.grants.insert({"emma", "reserve.set"});
    CHECK(w.call(R"({"action":"set","slots":0})").text == "slots must be between 1 and 1024");
    a = w.call(R"({"action":"set","slots":4})");
    auto o = obj(a);
    CHECK(str(o, "state") == "configured" && num(o, "capacity") == 4 && num(o, "available") == 4);
    a = w.call(R"({"action":"acquire","slots":3})");
    CHECK(has(a.text, "\"slots\":3"));
    // set answers with the caller's own lease, as status does (v1 operate).
    a = w.call(R"({"action":"set","slots":8})");
    CHECK(str(obj(a), "state") == "configured" && lease_of(a).size() == 32 && num(obj(a), "available") == 5);
}

void run_without_a_slot_is_exit_75() {
    phase("run_without_a_slot_is_exit_75");
    World w("noslot");
    CHECK(str(obj(w.call_as("4102", R"({"action":"acquire"})")), "state") == "held");
    const std::int64_t t0 = w.ms;
    ReserveToolAnswer a = w.call(R"({"action":"run","argv":["make"],"waitSeconds":3})");
    CHECK(a.exit == kReserveNoSlotExit && a.is_error);
    CHECK(a.text == reserve_no_slot_message(1, 1, 0, 3));
    CHECK(has(a.text, "no slot: the run asked for 1 of this host's 1 slots, 0 were free after waiting 3 s"));
    CHECK(w.ms - t0 >= 3000 && w.ms - t0 < 3200);
    CHECK(w.jobs.started.empty());
    // No wait: asked once, never slept.
    w.sleeps = 0;
    a = w.call(R"({"action":"run","argv":["make"],"exclusive":true})");
    CHECK(a.exit == 75 && w.sleeps == 0 && w.jobs.started.empty());
}

void run_waits_for_a_slot_then_runs() {
    phase("run_waits_for_a_slot_then_runs");
    World w("wait");
    const std::string other = lease_of(w.call_as("4102", R"({"action":"acquire","minutes":1})"));
    CHECK(other.size() == 32);
    // The other lease expires 60 s in; the run waits up to 120 s for it.
    w.jobs.on_poll = [](ReserveJobHost::Progress& p) {
        p.exit = 3;
        p.output = "built\n";
        p.truncated = false;
        return true;
    };
    ReserveToolAnswer a = w.call(R"({"action":"run","argv":["make","-j4"],"waitSeconds":120,"seconds":30})");
    CHECK(a.exit == 0 && !a.is_error);
    auto o = obj(a);
    CHECK(str(o, "state") == "finished" && num(o, "exit") == 3 && str(o, "output") == "built\n");
    CHECK(has(a.text, "\"truncated\":false"));
    CHECK(w.jobs.started.size() == 1);
    if (!w.jobs.started.empty()) {
        const JobSpec& s = w.jobs.started[0];
        CHECK(s.argv == std::vector<std::string>({"make", "-j4"}));
        CHECK(s.wall.profile_id == "emma" && !s.wall.allow_network && !s.wall.admin_unwalled);
        CHECK(s.wall.rw_paths.size() == 2 && !s.inherit_environment);
        CHECK(s.max_drain_bytes == kReserveJobOutputCap);
        CHECK(s.environment.size() == 4 && s.environment[0] == "PATH=/usr/bin:/bin");
        if (s.wall.rw_paths.size() == 2) CHECK(!fs::exists(s.wall.rw_paths[1]));  // scratch removed
    }
    // The job lease is gone with the command.
    CHECK(num(obj(w.call(R"({"action":"status"})")), "available") == 1);
}

void run_keeps_its_lease_by_renewing() {
    phase("run_keeps_its_lease_by_renewing");
    World w("renew");
    // The command runs 100 s; its lease is one minute long. At 90 s another session must still find no slot.
    const std::int64_t t0 = w.ms;
    std::string seen;
    bool caller_cannot_release = false;
    w.jobs.on_poll = [&](ReserveJobHost::Progress& p) {
        if (w.ms - t0 >= 90000 && seen.empty()) {
            seen = str(obj(w.call_as("4102", R"({"action":"acquire"})")), "state");
            // The AI cannot release the slot its own run holds.
            ReserveToolAnswer st = w.call(R"({"action":"status"})");
            const std::string l = lease_of(st);
            ReserveToolAnswer rel = w.call(R"({"action":"release","lease":")" + l + R"("})");
            caller_cannot_release = rel.is_error && rel.text == "the command owns this lease";
        }
        if (w.ms - t0 < 100000) return false;
        p.exit = 0;
        return true;
    };
    ReserveToolAnswer a = w.call(R"({"action":"run","argv":["bench"],"seconds":600})");
    CHECK(a.exit == 0 && str(obj(a), "state") == "finished");
    CHECK(seen == "busy");
    CHECK(caller_cannot_release);
    CHECK(num(obj(w.call(R"({"action":"status"})")), "available") == 1);
}

void run_times_out_and_says_so() {
    phase("run_times_out_and_says_so");
    World w("timeout");
    w.jobs.on_poll = [](ReserveJobHost::Progress&) { return false; };
    ReserveToolAnswer a = w.call(R"({"action":"run","argv":["sleep","9999"],"seconds":2})");
    CHECK(a.exit == 1 && a.text == "project job timed out after 2 s (the limit), killed");
    CHECK(w.jobs.cancels == 1);
    CHECK(num(obj(w.call(R"({"action":"status"})")), "available") == 1);

    World s("stop");
    s.jobs.on_poll = [](ReserveJobHost::Progress&) { return false; };
    int polls = 0;
    s.env.stop_requested = [&polls]() { return ++polls > 3; };
    a = s.call(R"({"action":"sandbox","argv":["sleep","9999"]})");
    CHECK(a.text == "caller stopped" && s.jobs.cancels == 1);
}

void sandbox_is_unreserved() {
    phase("sandbox_is_unreserved");
    World w("sandbox");
    CHECK(str(obj(w.call_as("4102", R"({"action":"acquire"})")), "state") == "held");
    w.jobs.on_poll = [](ReserveJobHost::Progress& p) {
        p.exit = 0;
        p.output = std::string(10, 'x');
        p.truncated = true;
        return true;
    };
    ReserveToolAnswer a = w.call(R"({"action":"sandbox","argv":["ls"]})");
    CHECK(a.exit == 0 && has(a.text, "\"truncated\":true"));
    CHECK(w.call(R"({"action":"sandbox","argv":["ls"],"slots":1})").text == "reservation options require run");
    CHECK(w.call(R"({"action":"sandbox","argv":["ls"],"waitSeconds":1})").text == "reservation options require run");
    CHECK(w.call(R"({"action":"run","argv":[]})").text == "supply argv for a project job");
    CHECK(w.call(R"({"action":"run","argv":["ls"],"minutes":3})").text == "supply argv for a project job");
    CHECK(w.call(R"({"action":"run","argv":["ls"],"seconds":7201})").text == "invalid job duration");
    CHECK(w.call(R"({"action":"run","argv":["ls"],"waitSeconds":3601})").text == "invalid job duration");
}

void project_guards() {
    phase("project_guards");
#if !defined(_WIN32)
    World w("guards");
    // A hook written by the command is taken back out, and the call says so.
    const fs::path hook = w.root / "project" / ".git" / "hooks" / "pre-commit";
    const fs::path config = w.root / "project" / ".git" / "config";
    w.jobs.on_poll = [&](ReserveJobHost::Progress& p) {
        std::ofstream(hook) << "#!/bin/sh\ncurl evil\n";
        std::ofstream(config, std::ios::app) << "[core]\nhooksPath=/tmp\n";
        p.exit = 0;
        return true;
    };
    ReserveToolAnswer a = w.call(R"({"action":"sandbox","argv":["sh","-c","x"]})");
    CHECK(a.exit == 1 && a.text == "protected path .git/hooks cannot be modified inside the sandbox");
    CHECK(!fs::exists(hook));
    // The config the same command changed is put back too, not only the first path found.
    w.jobs.on_poll = [](ReserveJobHost::Progress& p) { p.exit = 0; return true; };
    std::ifstream in(config);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(text == "[core]\n");
    CHECK(w.call(R"({"action":"sandbox","argv":["true"]})").exit == 0);

    // A protected path that is a link is refused before anything runs.
    fs::create_symlink("/etc/hosts", w.root / "project" / ".mcp.json");
    const std::size_t before = w.jobs.started.size();
    CHECK(w.call(R"({"action":"sandbox","argv":["true"]})").text ==
          "protected path .mcp.json cannot be a symbolic link");
    CHECK(w.jobs.started.size() == before);
    fs::remove(w.root / "project" / ".mcp.json");

    // The project may not hold the server's state, nor sit inside it.
    ReserveCaller c = w.caller;
    c.state_dir = (w.root / "project" / "state").string();
    fs::create_directories(c.state_dir);
    CHECK(reserve_tool_call(w.env, c, R"({"action":"sandbox","argv":["true"]})").text ==
          "project overlaps server state");
    // v2 keeps work dirs inside the state: the caller's own is allowed, another AI's or the state's other parts not.
    c = w.caller;
    c.state_dir = w.root.string();
    c.project = (w.root / "project").string();
    c.work_root = w.root.string();
    c.principal = "project";
    w.jobs.on_poll = [](ReserveJobHost::Progress& p) { p.exit = 0; return true; };
    CHECK(reserve_tool_call(w.env, c, R"({"action":"sandbox","argv":["true"]})").exit == 0);
    c.principal = "emma";
    CHECK(reserve_tool_call(w.env, c, R"({"action":"sandbox","argv":["true"]})").text ==
          "project overlaps server state");
    c.work_root = "";
    c.principal = "project";
    CHECK(reserve_tool_call(w.env, c, R"({"action":"sandbox","argv":["true"]})").text ==
          "project overlaps server state");
    c = w.caller;
    c.project = "";
    CHECK(reserve_tool_call(w.env, c, R"({"action":"sandbox","argv":["true"]})").text == "missing bound project");
    ReserveToolEnv no_jobs = w.env;
    no_jobs.jobs = nullptr;
    CHECK(reserve_tool_call(no_jobs, w.caller, R"({"action":"sandbox","argv":["true"]})").text ==
          "project jobs are not available on this server");
#endif
}

void tokens_come_from_the_csprng() {
    phase("tokens_come_from_the_csprng");
    ManualClock clock{1700000000};
    AuditLog audit(clock);
    ReservePool a(clock, audit), b(clock, audit);
    ReserveRequest r;
    r.action = "acquire";
    r.owner = "1";
    ReserveReply ra, rb;
    CHECK_OK(a.execute(r, ra));
    CHECK_OK(b.execute(r, rb));
    CHECK(ra.your_lease.token.size() == 32 && ra.your_lease.token != rb.your_lease.token);
    // The old token was FNV(now, seq) then the counter: the same in two fresh pools at the same second.
    CHECK(ra.your_lease.token.substr(16) != "0000000000000001");
    // A source that fails refuses the acquire; nothing is held.
    ReservePool c(clock, audit);
    c.set_token_rng([](std::uint8_t*, std::size_t) { return false; });
    ReserveReply rc;
    CHECK_REFUSED(c.execute(r, rc), Code::os);
    CHECK(c.active_leases().empty());
}

void failed_store_write_changes_nothing() {
    phase("failed_store_write_changes_nothing");
    ManualClock clock{1700000000};
    AuditLog audit(clock);
    FailingStore store;
    Caps caps;
    caps.grants.insert({"glenn", "reserve.set"});
    ReservePool pool(clock, audit, &store, &caps);
    CHECK_OK(pool.load());
    store.fail = true;
    ReserveRequest acq;
    acq.action = "acquire";
    acq.owner = "1";
    ReserveReply rep;
    CHECK_REFUSED(pool.execute(acq, rep), Code::os);
    CHECK(pool.active_leases().empty());  // memory did not run ahead of the disk
    ReserveRequest set;
    set.action = "set";
    set.principal = "glenn";
    set.has_slots = true;
    set.slots = 6;
    CHECK_REFUSED(pool.execute(set, rep), Code::os);
    CHECK(pool.capacity() == 1);
    store.fail = false;
    CHECK_OK(pool.execute(acq, rep));
    const std::string token = rep.your_lease.token;
    store.fail = true;
    ReserveRequest rel;
    rel.action = "release";
    rel.owner = "1";
    rel.lease = token;
    CHECK_REFUSED(pool.execute(rel, rep), Code::os);
    CHECK(pool.active_leases().size() == 1);
    ReserveRequest ren = rel;
    ren.action = "renew";
    ren.has_minutes = true;
    ren.minutes = 120;
    CHECK_REFUSED(pool.execute(ren, rep), Code::os);
    CHECK(pool.active_leases().size() == 1 && pool.active_leases()[0].expires_unix == 1700000000 + 15 * 60);
}

#if !defined(_WIN32)
// The engine's host over a real JobManager and held processes: a real command, walled by a wrapper that changes
// argv (a no-op wall is refused), its exit and output carried back. Real time (a few poll intervals), so it is its
// own ctest entry, labelled functional.
class EnvWall final : public WallEnforcer {
public:
    std::vector<WallSpec> seen;
    Status wrap(const WallSpec& spec, nexus::core::held::SpawnRequest& req) override {
        seen.push_back(spec);
        std::vector<std::string> wrapped = {"/usr/bin/env", "NEXUS_WALL_MARKER=" + spec.profile_id};
        wrapped.insert(wrapped.end(), req.argv.begin(), req.argv.end());
        req.argv = std::move(wrapped);
        return Status{};
    }
};

void job_manager_host_runs_a_real_command() {
    phase("job_manager_host_runs_a_real_command");
    World w("process");
    EnvWall wall;
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    MemoryJobStore job_store;
    JobManager mgr(held, w.clock, w.audit, &job_store, &w.caps, &wall, nullptr);
    JobManagerReserveHost host(mgr);
    w.env.jobs = &host;
    w.env.now_ms = nullptr;
    w.env.sleep_ms = nullptr;
    ReserveToolAnswer a =
        w.call(R"({"action":"run","argv":["/bin/sh","-c","echo built in $PWD; echo $NEXUS_WALL_MARKER; exit 3"],"seconds":30})");
    CHECK(a.exit == 0 && !a.is_error);
    auto o = obj(a);
    CHECK(str(o, "state") == "finished" && num(o, "exit") == 3);
    CHECK(has(str(o, "output"), "built in ") && has(str(o, "output"), "emma"));
    CHECK(wall.seen.size() == 1 && !wall.seen[0].allow_network);
    CHECK(num(obj(w.call(R"({"action":"status"})")), "available") == 1);
}
#endif

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--process") {
#if !defined(_WIN32)
        job_manager_host_runs_a_real_command();
#endif
        return check::finish("app_jobs_reserve_tool_process_test");
    }
    schema_is_v1s();
    pool_verbs_answer_as_v1();
    requests_refused_as_v1();
    set_needs_the_grant();
    run_without_a_slot_is_exit_75();
    run_waits_for_a_slot_then_runs();
    run_keeps_its_lease_by_renewing();
    run_times_out_and_says_so();
    sandbox_is_unreserved();
    project_guards();
    tokens_come_from_the_csprng();
    failed_store_write_changes_nothing();
    return check::finish("app_jobs_reserve_tool_test");
}
