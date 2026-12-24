// The outside message bus in the engine (outside_bus.h): made at open when it is turned on, ticked with the bus, and
// released before the server's jobs end.
#include "app/broker/ssh_fleet.h"
#include "app/bus/addressing.h"
#include "app/engine/engine.h"
#include "app/engine/outside_bus_runner.h"
#include "app/engine/store_health.h"
#include "app/starlark/json_lite.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <utility>

namespace nexus::app::engine {

namespace {

// The engine's own connection for the server's bus programs: no transport's id, and never closed while the engine is
// open (committed definitions take theirs from 1 << 62).
constexpr std::uint64_t kOutsideBusConn = std::uint64_t{1} << 61;
// How long close waits for the hooks and the sends: BusHooks kills a hook 5 s after it was asked, and it then ends.
constexpr std::uint64_t kReleaseBoundMs = 7000;

// The bridge's outbox: one record of the server's own store, whose version is the store's.
class OutsideOutboxStore final : public bus::StoreBackend {
public:
    explicit OutsideOutboxStore(store::Store& store) : store_(store) {}
    bus::Status load(bus::StoredState& out) override {
        out = bus::StoredState{};
        store::Record rec;
        if (store_.get_into(kKind, kKey, rec)) {
            out.version = rec.version;
            out.encoded_bytes.assign(reinterpret_cast<const char*>(rec.value.data()), rec.value.size());
        }
        return bus::Status::Ok();
    }
    bus::Status commit(std::uint64_t expected_version, const bus::StoredState& next) override {
        const auto* p = reinterpret_cast<const std::uint8_t*>(next.encoded_bytes.data());
        const store::Bytes bytes(p, p + next.encoded_bytes.size());
        return bus_status_from_store(store_.transact(
            [&](store::Transaction& tx) { return tx.put_if_version(kKind, kKey, bytes, expected_version); }));
    }

private:
    static constexpr const char* kKind = "bus_outside";
    static constexpr const char* kKey = "outbox";
    store::Store& store_;
};

std::uint64_t steady_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

}  // namespace

void UnifiedServerEngine::open_outside_bus(const ConfiguredRoster& loaded, const std::string& host) {
    outside_elsewhere_.clear();
    if (cfg_.outside_bus == OutsideNames::Off) return;
    // v1 BusInbox::refresh: an AI whose default instance is on another machine is that machine's server's.
    for (std::size_t i = 0; i < loaded.ais.size() && i < loaded.settings.size(); ++i) {
        const auto& at = loaded.settings[i].instances;
        if (!at.empty() && !same_machine(at.front().machine, server_machine(cfg_.machine_name, host), host)) {
            outside_elsewhere_.insert(loaded.ais[i]);
        }
    }
    outside_runner_ = cfg_.outside_runner_override;
    if (!outside_runner_) {
        OutsideRunnerConfig rc;
        rc.state_dir = cfg_.state_dir;
        rc.login_home = cfg_.login_home;
        rc.helper_dir = walled_runner_->pinned_helper_dir();
        rc.conn = open_async_connection(kOutsideBusConn);
        rc.kill = [this](std::uint64_t job_id) {
            const auto jobs = shared_async_jobs();
            return jobs && jobs->cancel_job(job_id);
        };
        rc.secret = [this](const std::string& name, vault::SecretBytes& out) {
            return vault_ && vault_->unwrap_secret("server", "server", name, server_pq_id_, out).ok();
        };
        rc.registry = [this](std::string& dsn, std::string& password_name, std::string& why) {
            broker::FleetRegistryAddress reg;
            if (!broker::read_fleet_registry_address(cfg_.state_dir + "/nexus-config/nova-registry.json", reg, why)) {
                return false;
            }
            dsn = reg.dsn;
            password_name = reg.password_secret;
            return true;
        };
        outside_runner_ = std::make_shared<WalledOutsideRunner>(*walled_runner_, std::move(rc));
    }
    OutsideBusHost at;
    at.local_ais = [this] {
        std::map<std::string, std::string> out;
        if (!drivers_) return out;
        for (const std::string& sid : drivers_->session_ids()) {
            const auto* snap = drivers_->session(sid);
            if (snap == nullptr || outside_elsewhere_.count(snap->config.ai_name) != 0) continue;
            // A session may outlive its AI's place on the roster: only an AI of this server has an inbox here.
            if (!roster_ais_.empty() &&
                std::find(roster_ais_.begin(), roster_ais_.end(), snap->config.ai_name) == roster_ais_.end()) {
                continue;
            }
            out.emplace(snap->config.ai_name, std::string(drivers::harness_name(snap->config.harness)));
        }
        return out;
    };
    at.takes_mail = [this](const std::string& ai, std::string& why) {
        const std::string low = bus::ascii_lower(ai);
        if (bus_->presence(low).duty == bus::Duty::Off) {
            why = "off_duty";
            return false;
        }
        // Stopped, or restarted and waiting for the person: nothing of another AI's opens a turn before the person does.
        if (bus_->stopped(low) || bus_->awaiting_person(low)) {
            why = "stopped";
            return false;
        }
        return true;
    };
    at.applied = [this](const std::string& key) { return bus_->upstream_applied(key); };
    at.apply = [this](const bus::BridgeReceiveRequest& req) { return bus_->receive_bridge(req); };
    at.tell = [this](const std::string& ai, const std::string& subject, const std::string& body) {
        return bus_->notice(ai, subject, body);
    };
    at.report = [this](const OutsideNotice& n) { log_outside_bus(n); };
    outside_store_ = std::make_unique<OutsideOutboxStore>(*store_);
    outside_bus_ = std::make_unique<OutsideBus>(*outside_store_, *outside_runner_, std::move(at), cfg_.outside_bus);
    bus_->set_outside_roster_fn([this](const std::string& ai, const std::string& name) {
        return outside_bus_ && outside_bus_->may_send(ai, name);
    });
    bus_->set_outside_relay_fn([this](const std::string& endpoint, const bus::SendRequest& req) {
        if (!outside_bus_) {
            return bus::Status::Refused("no_bridge_relay", "This nexus server cannot send on the message bus.",
                                        "turn the message bus on");
        }
        return outside_bus_->relay(endpoint, req, bus_clock_->now_ms());
    });
    outside_bus_->start(bus_clock_->now_ms());
}

void UnifiedServerEngine::log_outside_bus(const OutsideNotice& n) {
    namespace jl = starlark::detail;
    std::string text;
    if (starlark_) {
        const auto said = starlark_->call("scripts/views/bus_notices.star", "outside_bus_line",
                                          "[" + jl::json_escape(n.kind) + "," + jl::json_escape(n.inbox) + "," +
                                              jl::json_escape(n.detail) + "]");
        jl::JsonValue value;
        std::string why;
        if (said.ok && jl::parse_json(said.result_json, value, why)) {
            if (const auto* t = value.as_string()) text = *t;
        }
    }
    if (text.empty()) text = "message bus: " + n.kind + " " + n.inbox + " " + n.detail;  // the scripts have no words
    if (shared_redactor_) text = shared_redactor_->scrub(text);
    std::fprintf(stderr, "nexus engine: %s\n", text.c_str());
}

std::size_t UnifiedServerEngine::pump_outside_bus(bool tick) {
    // Fail stop (row 3.8, ENG-4): nothing more is taken or sent once the store has failed.
    if (!outside_bus_ || !fail_stop().ok()) return 0;
    const std::uint64_t now_ms = bus_clock_->now_ms();
    if (tick) {
        outside_bus_->tick(now_ms);
        return 0;
    }
    return outside_bus_->pump(now_ms);
}

std::set<std::string> UnifiedServerEngine::outside_names(const std::string& ai) const {
    return outside_bus_ ? outside_bus_->outside_names(ai) : std::set<std::string>{};
}

void UnifiedServerEngine::release_outside_bus() {
    if (outside_bus_ && bus_clock_ != nullptr) {
        // The time a hook is given counts from here on this machine's own clock, whatever clock the bus runs on.
        const std::uint64_t from = steady_ms();
        const std::uint64_t base = bus_clock_->now_ms();
        outside_bus_->release(base);
        for (std::uint64_t gone = 0; gone <= kReleaseBoundMs; gone = steady_ms() - from) {
            const auto jobs = shared_async_jobs();
            if (walled_runner_) (void)walled_runner_->drain_stream_chunks();
            if (jobs) (void)jobs->drain_completions();
            outside_bus_->tick(base + gone);
            if (outside_bus_->released() || !outside_runner_->running() || !jobs) break;
            jobs->wait_for_wakeup(20);
        }
        if (outside_runner_->running()) {
            std::fprintf(stderr, "nexus engine: message bus: a program had not ended when the server did\n");
        }
    }
    outside_bus_.reset();
    outside_runner_.reset();
    outside_store_.reset();
    outside_elsewhere_.clear();
}

}  // namespace nexus::app::engine
