#include "app/engine/outside_bus_runner.h"

#include "app/engine/bus_roster_query.h"
#include "core/platform/platform.h"

#include <utility>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

namespace {

using core::platform::Status;

#if !defined(_WIN32)
// v1 fileSignature: what changes when a file is replaced or made; "" when it is not there.
std::string signature_of(const std::string& path) {
    struct stat s{};
    if (path.empty() || ::stat(path.c_str(), &s) != 0) return {};
    return std::to_string(s.st_dev) + ":" + std::to_string(s.st_ino) + ":" + std::to_string(s.st_size) + ":" +
           std::to_string(static_cast<long long>(s.st_mtime));
}
#endif

}  // namespace

std::string outside_mark_problem(const std::string& home) {
    const std::string folder = home + "/.config/nova-bus";
    const std::string mark = folder + "/nexus-server";
    const std::string creates = "; the deploy creates it (the server never does), and nova-bus acts as nexus/<name> "
                                "only where it is";
    const std::string lead = "the bus names are prefixed, but ";
#if defined(_WIN32)
    return lead + mark + " is missing" + creates;
#else
    struct stat dir{}, file{};
    if (home.empty() || ::lstat(folder.c_str(), &dir) != 0 || ::lstat(mark.c_str(), &file) != 0) {
        return lead + mark + " is missing" + creates;
    }
    if (!S_ISDIR(dir.st_mode) || dir.st_uid != ::getuid() || (dir.st_mode & 022) != 0) {
        return lead + folder + " is not a folder only this login writes" + creates;
    }
    if (!S_ISREG(file.st_mode) || file.st_uid != ::getuid() || (file.st_mode & 077) != 0) {
        return lead + mark + " is not a regular file of this login's with mode 0600" + creates;
    }
    return {};
#endif
}

// A running hook: its hand-over, and what it printed that has no line's end yet (the loop's alone; v1 reads 64 bytes).
struct WalledOutsideRunner::Hook {
    HookPort port;
    std::string partial[2];
};

WalledOutsideRunner::WalledOutsideRunner(WalledProcessRunner& runner, OutsideRunnerConfig config)
    : runner_(runner), cfg_(std::move(config)) {}

WalledOutsideRunner::~WalledOutsideRunner() = default;

bool WalledOutsideRunner::with_secret(WalledRunRequest& req, const std::string& env_name,
                                      const std::string& secret_name) const {
    // Read here, on the loop, as every secret of a run is (broker_walled_run.cpp): the run's start takes it, and a run
    // that never starts wipes it with its request.
    auto held = std::make_shared<vault::SecretBytes>();
    if (!cfg_.secret || !cfg_.secret(secret_name, *held) || held->empty()) return false;
    req.secret_names.push_back(env_name);
    req.fetch_secrets = [held, env_name](std::vector<std::pair<std::string, vault::SecretBytes>>& out) {
        out.emplace_back(env_name, std::move(*held));
        return Status{};
    };
    return true;
}

OutsideRunner::Started WalledOutsideRunner::start_hook(const std::string& inbox, std::uint64_t generation,
                                                       const bus::HookCommand& command) {
    WalledRunRequest req;
    req.caller_ai = "server";
    req.conn = cfg_.conn;
    req.tool_name = "nexus.bus.hook";
    req.mode = WalledRunMode::ServerHelper;
    req.helper_name = command.helper;
    req.argv = command.args;
    req.server_env = command.env;
    req.standing = true;
    req.leave_at_cancel = true;
    if (!with_secret(req, std::string(bus::kHookPasswordSecret), std::string(bus::kHookPasswordSecret))) {
        return {false, "the secret " + std::string(bus::kHookPasswordSecret) + " is not in the server's vault"};
    }
    HookPort::Config pc;
    pc.state_dir = cfg_.state_dir;
    pc.inbox = inbox;
    pc.generation = generation;
    for (const std::string& kv : command.env) {
        if (kv.rfind("NOVA_BUS_REDIS=", 0) == 0) pc.address = kv.substr(15);
    }
    const auto put = [sink = sink_](OutsideEvent ev) {
        std::lock_guard<std::mutex> lk(sink->mu);
        sink->events.push_back(std::move(ev));
    };
    auto hook = std::shared_ptr<Hook>(new Hook{HookPort(std::move(pc), put), {}});
    req.server_pass = [hook](const std::string& scratch) { return hook->port.pass(scratch); };
    req.on_output = [hook, put, inbox, generation](WalledStreamKind stream, std::string_view chunk) {
        std::string& line = hook->partial[stream == WalledStreamKind::Stdout ? 0 : 1];
        for (const char c : chunk) {
            if (c != '\n') {
                if (line.size() < 64) line.push_back(c);
                continue;
            }
            OutsideEvent ev;
            ev.kind = OutsideEvent::Kind::HookLine;
            ev.inbox = inbox;
            ev.generation = generation;
            ev.text = std::exchange(line, {});
            put(std::move(ev));
        }
    };
    const Status st = runner_.submit(std::move(req), [put, inbox, generation](WalledRunResult r) {
        OutsideEvent ev;
        ev.kind = OutsideEvent::Kind::HookEnded;
        ev.inbox = inbox;
        ev.generation = generation;
        ev.launched = r.launched;
        if (!r.launched) ev.text = r.error;
        put(std::move(ev));
    });
    if (!st.ok()) return {false, st.what};
    hooks_[generation] = std::move(hook);
    return {true, {}};
}

HookPort* WalledOutsideRunner::port(std::uint64_t generation) {
    const auto h = hooks_.find(generation);
    return h == hooks_.end() ? nullptr : &h->second->port;
}

void WalledOutsideRunner::release_hook(std::uint64_t generation) {
    if (HookPort* p = port(generation)) p->ask(ServerAsk::End);
}
void WalledOutsideRunner::kill_hook(std::uint64_t generation) {
    if (HookPort* p = port(generation)) p->ask(ServerAsk::Kill);
}
void WalledOutsideRunner::answer(std::uint64_t generation, std::uint64_t number, bool take) {
    if (HookPort* p = port(generation)) p->answer(number, take);
}
void WalledOutsideRunner::keep(std::uint64_t generation, std::uint64_t number, bool refused) {
    if (HookPort* p = port(generation)) p->keep(number, refused);
}
void WalledOutsideRunner::place(std::uint64_t generation, std::uint64_t number, const std::string& working_dir) {
    if (HookPort* p = port(generation)) p->place(number, working_dir);
}

OutsideRunner::Started WalledOutsideRunner::start_send(const std::string& key, const bus::NovaBusSend& send,
                                                       const std::string& redis_address) {
    WalledRunRequest req;
    req.caller_ai = "server";
    req.conn = cfg_.conn;
    req.tool_name = "nexus.bus.send";
    req.mode = WalledRunMode::ServerHelper;
    req.helper_name = "nova-bus";
    req.argv = send.args;
    req.server_env = {"NOVA_BUS_REDIS=" + redis_address, "NOVA_BUS_USER=bus"};
    req.server_stdin = send.stdin_text;
    req.timeout_ms = bus::kNovaBusSendDeadlineS * 1000;
    if (!with_secret(req, std::string(bus::kHookPasswordSecret), std::string(bus::kHookPasswordSecret))) {
        return {false, "the secret " + std::string(bus::kHookPasswordSecret) + " is not in the server's vault"};
    }
    const Status st = runner_.submit(std::move(req), [sink = sink_, key](WalledRunResult r) {
        OutsideEvent ev;
        ev.kind = OutsideEvent::Kind::SendEnded;
        ev.key = key;
        // A run the coordinator ended (its deadline, the server's end) is not known never to have started.
        ev.send.launched = r.launched || r.timed_out || r.cancelled || r.stopped;
        ev.send.timed_out = r.timed_out;
        // Cut with the server or its job: it may have gone, as for a program a signal ended.
        ev.send.signaled = r.signaled || r.cancelled || r.stopped;
        ev.send.exit_code = (r.cancelled || r.stopped) ? 9 : r.exit_code;
        ev.send.out = std::move(r.stdout_text);
        ev.send.err = std::move(r.stderr_text);
        std::lock_guard<std::mutex> lk(sink->mu);
        sink->events.push_back(std::move(ev));
    });
    // A refusal is the runner's, before anything ran (no such program, one that others may write): v1's words for a
    // program that could not be run.
    return {st.ok(), st.ok() ? std::string() : std::string("the server could not run nova-secrets and nova-bus")};
}

OutsideRunner::Started WalledOutsideRunner::start_query(std::uint64_t ticket) {
    std::string dsn, password_name, why;
    if (!cfg_.registry || !cfg_.registry(dsn, password_name, why)) return {false, why};
    WalledRunRequest req = bus_roster_run_request(cfg_.conn);
    req.server_env = {"NOVA_PG_DSN=" + dsn};
    req.standing = true;  // no one's answer waits for it, so it stands in no upgrade's way
    (void)with_secret(req, "NOVA_PG_PASSWORD", password_name);  // none: the registry says so itself
    const Status st = runner_.submit(std::move(req), [sink = sink_, ticket](WalledRunResult r) {
        OutsideEvent ev;
        ev.kind = OutsideEvent::Kind::QueryEnded;
        ev.number = ticket;
        ev.query = bus_roster_query_end(r);
        std::lock_guard<std::mutex> lk(sink->mu);
        sink->events.push_back(std::move(ev));
    });
    return {st.ok(), st.what};
}

std::vector<OutsideEvent> WalledOutsideRunner::take_events() {
    std::vector<OutsideEvent> out;
    {
        std::lock_guard<std::mutex> lk(sink_->mu);
        out.swap(sink_->events);
    }
    for (const OutsideEvent& ev : out) {
        if (ev.kind == OutsideEvent::Kind::HookEnded) hooks_.erase(ev.generation);
    }
    return out;
}

std::string WalledOutsideRunner::mark_problem() const { return outside_mark_problem(cfg_.login_home); }

std::string WalledOutsideRunner::helper_signature() const {
#if defined(_WIN32)
    return {};
#else
    return signature_of(cfg_.helper_dir + "/nova-bus");
#endif
}

std::string WalledOutsideRunner::mark_signature() const {
#if defined(_WIN32)
    return {};
#else
    return signature_of(cfg_.login_home + "/.config/nova-bus/nexus-server");
#endif
}

}  // namespace nexus::app::engine
