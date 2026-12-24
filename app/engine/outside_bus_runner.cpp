#include "app/engine/outside_bus_runner.h"

#include "app/engine/bus_roster_query.h"
#include "core/crypto/pq_sign.h"
#include "core/platform/platform.h"

#include <cerrno>
#include <cstring>
#include <limits>
#include <set>
#include <utility>

#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

namespace {

using core::platform::Code;
using core::platform::Status;

// The helper (outside_bus_runner.h). `read` answers a line; the pipe closed without one leaves `a` empty.
constexpr const char* kDeliverScript =
    "set -eu; umask 077; d=$(mktemp -d \"$NEXUS_RUN_DIR/part.XXXXXX\"); r=\"$NEXUS_RUN_DIR/in.${d##*.}\"; "
    "cat > \"$d/m\"; mkfifo \"$d/a\"; mv \"$d\" \"$r\"; a=; read -r a < \"$r/a\" || :; [ \"$a\" = K ]";

void put_u32(std::string& out, std::size_t n) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((n >> (8 * i)) & 0xffu));
}

#if !defined(_WIN32)
bool read_whole(const std::string& path, std::string& out) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return false;
    core::platform::Handle h(fd);
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) return false;
    out.clear();
    out.reserve(static_cast<std::size_t>(st.st_size));
    char buf[65536];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return false;
        if (n == 0) return true;
        out.append(buf, static_cast<std::size_t>(n));
    }
}

// v1 fileSignature: what changes when a file is replaced or made; "" when it is not there.
std::string signature_of(const std::string& path) {
    struct stat s{};
    if (path.empty() || ::stat(path.c_str(), &s) != 0) return {};
    return std::to_string(s.st_dev) + ":" + std::to_string(s.st_ino) + ":" + std::to_string(s.st_size) + ":" +
           std::to_string(static_cast<long long>(s.st_mtime));
}

// v1's envelope on disk before its acknowledgement: false when it could not be made durable.
bool keep_envelope(const std::string& state_dir, const std::string& address, const std::string& inbox,
                   const bus::HookDelivery& d) {
    std::string bytes;
    if (!kept_envelope(address, inbox, d, bytes)) return false;
    const std::string path = kept_envelope_path(state_dir, address, inbox, d.id);
    const std::string dir = path.substr(0, path.rfind('/'));
    return core::platform::durable_make_directory(state_dir + "/bus-filtered").ok() &&
           core::platform::durable_make_directory(dir).ok() &&
           core::platform::durable_replace(path, bytes.data(), bytes.size()).ok();
}

bool is_kept(const std::string& state_dir, const std::string& address, const std::string& inbox, const std::string& id) {
    struct stat st{};
    return ::lstat(kept_envelope_path(state_dir, address, inbox, id).c_str(), &st) == 0 && S_ISREG(st.st_mode);
}
#endif

}  // namespace

std::vector<std::string> outside_deliver_words() { return {"/bin/sh", "-c", kDeliverScript, "nexus-bus-deliver"}; }

std::string kept_envelope_path(const std::string& state_dir, const std::string& address, const std::string& inbox,
                               const std::string& id) {
    std::string key;
    for (const std::string* f : {&address, &inbox, &id}) {
        put_u32(key, f->size());
        key += *f;
    }
    return state_dir + "/bus-filtered/" +
           core::crypto::sha256_hex(reinterpret_cast<const std::uint8_t*>(key.data()), key.size()) + "/envelope.bin";
}

bool kept_envelope(const std::string& address, const std::string& inbox, const bus::HookDelivery& d, std::string& out) {
    out.assign("NBUS\x01", 5);
    for (const std::string* f : {&address, &inbox, &d.id, &d.from, &d.reply_to, &d.subject, &d.body}) {
        if (f->size() > std::numeric_limits<std::uint32_t>::max()) return false;
        put_u32(out, f->size());
        out += *f;
    }
    return true;
}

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

struct WalledOutsideRunner::Port {
    std::string state_dir, inbox, address;
    std::uint64_t generation = 0;
    std::shared_ptr<Sink> sink;
    std::uint64_t job_id = 0;

    std::mutex mu;
    bool end_asked = false;
    std::map<std::uint64_t, OutsideReply> replies;

    // The worker's alone, from here.
    struct Given {
        std::string dir;
        bus::HookDelivery delivery;
        core::platform::Handle pipe;
    };
    std::set<std::string> seen;
    std::map<std::uint64_t, Given> given;
    std::uint64_t numbers = 0;
    // The loop's alone: a printed line not ended yet, by stream, its first bytes only (v1 reads 64).
    std::string partial[2];

    void put(OutsideEvent ev) {
        ev.inbox = inbox;
        ev.generation = generation;
        std::lock_guard<std::mutex> lk(sink->mu);
        sink->events.push_back(std::move(ev));
    }

    void printed(WalledStreamKind stream, std::string_view chunk) {
        std::string& line = partial[stream == WalledStreamKind::Stdout ? 0 : 1];
        for (const char c : chunk) {
            if (c != '\n') {
                if (line.size() < 64) line.push_back(c);
                continue;
            }
            OutsideEvent ev;
            ev.kind = OutsideEvent::Kind::HookLine;
            ev.text = std::exchange(line, {});
            put(std::move(ev));
        }
    }

#if !defined(_WIN32)
    static void say(const core::platform::Handle& pipe, const char* word) {
        // The pipe is held open for reading here too: a write never waits, and never meets a closed reader.
        ssize_t n = 0;
        do {
            n = ::write(static_cast<int>(pipe.get()), word, 2);
        } while (n < 0 && errno == EINTR);
    }

    void look(const std::string& scratch) {
        DIR* d = ::opendir(scratch.c_str());
        if (d == nullptr) return;
        std::vector<std::string> fresh;
        while (const dirent* e = ::readdir(d)) {
            const std::string name = e->d_name;
            if (name.compare(0, 3, "in.") == 0 && seen.count(name) == 0) fresh.push_back(name);
        }
        (void)::closedir(d);
        for (const std::string& name : fresh) {
            seen.insert(name);
            Given g;
            g.dir = scratch + "/" + name;
            const int fd = ::open((g.dir + "/a").c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
            if (fd < 0) continue;  // its helper waits no more, or never made it: it exits nonzero, the mail stays
            g.pipe = core::platform::Handle(fd);
            struct stat st{};
            if (::fstat(fd, &st) != 0 || !S_ISFIFO(st.st_mode)) continue;
            std::string bytes;
            const bool whole = read_whole(g.dir + "/m", bytes) && bus::decode_hook_delivery(bytes, g.delivery);
            // The helper before this one has ended (its hook gives one message at a time): what it left goes.
            for (const auto& old : given) {
                (void)core::platform::remove_tree(old.second.dir);
                seen.erase(old.second.dir.substr(scratch.size() + 1));
            }
            given.clear();
            const std::uint64_t number = ++numbers;
            OutsideEvent ev;
            ev.number = number;
            if (whole) {
                ev.kind = OutsideEvent::Kind::Delivery;
                ev.delivery = g.delivery;
                ev.kept = is_kept(state_dir, address, inbox, g.delivery.id);
            } else {
                ev.kind = OutsideEvent::Kind::BadDelivery;
                say(g.pipe, "N\n");
            }
            given[number] = std::move(g);  // its pipe stays open until the helper has read the answer
            put(std::move(ev));
        }
    }

    void reply_now() {
        std::map<std::uint64_t, OutsideReply> now;
        {
            std::lock_guard<std::mutex> lk(mu);
            now.swap(replies);
        }
        for (const auto& [number, reply] : now) {
            const auto g = given.find(number);
            if (g == given.end()) continue;
            bool take = reply != OutsideReply::Withhold;
            if (reply == OutsideReply::KeepAndAcknowledge) {
                take = keep_envelope(state_dir, address, inbox, g->second.delivery);
            }
            say(g->second.pipe, take ? "K\n" : "N\n");
            g->second.delivery = {};
        }
    }
#endif

    // On the worker, at each look at the running hook.
    bool pass(const std::string& scratch) {
#if defined(_WIN32)
        (void)scratch;
#else
        look(scratch);
        reply_now();
#endif
        std::lock_guard<std::mutex> lk(mu);
        return end_asked;
    }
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
    if (!with_secret(req, std::string(bus::kHookPasswordSecret), std::string(bus::kHookPasswordSecret))) {
        return {false, "the secret " + std::string(bus::kHookPasswordSecret) + " is not in the server's vault"};
    }
    auto port = std::make_shared<Port>();
    port->state_dir = cfg_.state_dir;
    port->inbox = inbox;
    port->generation = generation;
    port->sink = sink_;
    for (const std::string& kv : command.env) {
        if (kv.rfind("NOVA_BUS_REDIS=", 0) == 0) port->address = kv.substr(15);
    }
    req.server_pass = [port](const std::string& scratch) { return port->pass(scratch); };
    req.on_output = [port](WalledStreamKind stream, std::string_view chunk) { port->printed(stream, chunk); };
    const Status st = runner_.submit(
        std::move(req),
        [port](WalledRunResult r) {
            OutsideEvent ev;
            ev.kind = OutsideEvent::Kind::HookEnded;
            ev.launched = r.launched;
            if (!r.launched) ev.text = r.error;
            port->put(std::move(ev));
        },
        &port->job_id);
    if (!st.ok()) return {false, st.what};
    ports_[generation] = std::move(port);
    return {true, {}};
}

void WalledOutsideRunner::release_hook(std::uint64_t generation) {
    const auto p = ports_.find(generation);
    if (p == ports_.end()) return;
    std::lock_guard<std::mutex> lk(p->second->mu);
    p->second->end_asked = true;
}

void WalledOutsideRunner::kill_hook(std::uint64_t generation) {
    const auto p = ports_.find(generation);
    if (p != ports_.end() && cfg_.kill) (void)cfg_.kill(p->second->job_id);
}

void WalledOutsideRunner::answer(std::uint64_t generation, std::uint64_t number, OutsideReply reply) {
    const auto p = ports_.find(generation);
    if (p == ports_.end()) return;
    std::lock_guard<std::mutex> lk(p->second->mu);
    p->second->replies[number] = reply;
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
    if (st.ok()) ++sends_;
    // A refusal is the runner's, before anything ran (no such program, one that others may write): v1's words for a
    // program that could not be run.
    return {st.ok(), st.ok() ? std::string() : std::string("the server could not run nova-secrets and nova-bus")};
}

OutsideRunner::Started WalledOutsideRunner::start_query(std::uint64_t ticket) {
    std::string dsn, password_name, why;
    if (!cfg_.registry || !cfg_.registry(dsn, password_name, why)) return {false, why};
    WalledRunRequest req = bus_roster_run_request(cfg_.conn);
    req.server_env = {"NOVA_PG_DSN=" + dsn};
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
        if (ev.kind == OutsideEvent::Kind::HookEnded) ports_.erase(ev.generation);
        if (ev.kind == OutsideEvent::Kind::SendEnded && sends_ > 0) --sends_;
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
