// The outside message bus in the engine (outside_bus.h): made at open when it is turned on, ticked with the bus, and
// released before the server's jobs end.
#include "app/broker/ssh_fleet.h"
#include "app/bus/addressing.h"
#include "app/engine/engine.h"
#include "app/engine/outside_bus_runner.h"
#include "app/engine/store_health.h"
#include "app/starlark/json_lite.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <string>
#include <utility>

namespace nexus::app::engine {

namespace {

// The engine's own connection for the server's bus programs: no transport's id, and never closed while the engine is
// open (committed definitions take theirs from 1 << 62).
constexpr std::uint64_t kOutsideBusConn = std::uint64_t{1} << 61;
// The bridge's outbox: one record of the server's own store for each message.
class OutsideOutboxStore final : public bus::OutboxStore {
public:
    explicit OutsideOutboxStore(store::Store& store) : store_(store) {}
    bus::Status keys(std::vector<std::string>& out) override {
        out.clear();
        for (const auto& rec : store_.list(kKind)) out.push_back(rec.key);
        return bus::Status::Ok();
    }
    bus::Status get(const std::string& key, std::string& bytes, bool& found) override {
        store::Record rec;
        found = store_.get_into(kKind, key, rec);
        bytes.assign(reinterpret_cast<const char*>(rec.value.data()), found ? rec.value.size() : 0);
        return bus::Status::Ok();
    }
    bus::Status put(const std::string& key, const std::string& bytes) override {
        const auto* p = reinterpret_cast<const std::uint8_t*>(bytes.data());
        const store::Bytes value(p, p + bytes.size());
        return bus_status_from_store(
            store_.transact([&](store::Transaction& tx) { return tx.put(kKind, key, value); }));
    }
    bus::Status erase(const std::vector<std::string>& keys) override {
        return bus_status_from_store(store_.transact([&](store::Transaction& tx) {
            for (const std::string& key : keys) {
                if (const auto st = tx.erase(kKind, key); !st.is_ok()) return st;
            }
            return store::Status::ok();
        }));
    }

private:
    static constexpr const char* kKind = "bus_outside";
    store::Store& store_;
};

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
            const auto* snap = open_outside_tab(sid);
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
    at.mail_waits = [this](const std::string& ai) {
        // Stopped, or restarted and waiting for the person, among them: nothing of another AI's opens a turn first.
        if (std::string why = bus_->outside_mail_waits(ai); !why.empty()) return why;
        for (const std::string& sid : drivers_->session_ids()) {
            const auto* snap = open_outside_tab(sid);
            if (snap == nullptr || snap->config.ai_name != ai) continue;
            if (ai_facts_ && ai_facts_->signed_out(snap->config.account)) return ai + "'s account is signed out";
            if (!snap->credits.can_auto_send(bus_clock_->now_ms(), snap->config.harness,
                                             snap->config.account_has_fallback)) {
                return ai + "'s account is out of credits";
            }
            break;
        }
        return std::string();
    };
    at.working_dir = [this](const std::string& ai) {
        for (const std::string& sid : drivers_->session_ids()) {
            const auto* snap = open_outside_tab(sid);
            if (snap != nullptr && snap->config.ai_name == ai) return snap->config.project_dir;
        }
        return std::string();
    };
    at.applied = [this](const std::string& key) { return bus_->upstream_applied(key); };
    at.apply = [this](const bus::BridgeReceiveRequest& req) { return bus_->receive_bridge(req); };
    at.tell_undeliverable = [this](const bus::BridgeReceiveRequest& req, std::uint64_t bytes, const std::string& code) {
        return bus_->tell_undeliverable(req, bytes, code);
    };
    at.tell = [this](const std::string& ai, const std::string& subject, const std::string& body) {
        return bus_->notice(ai, subject, body);
    };
    at.report = [this](const OutsideNotice& n) { log_outside_bus(n); };
    outside_store_ = std::make_unique<OutsideOutboxStore>(*store_);
    outside_bus_ = std::make_unique<OutsideBus>(*outside_store_, *outside_runner_, std::move(at), cfg_.outside_bus);
    bus_->set_outside_names_fn([this](const std::string& ai) { return outside_names(ai); });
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

// The session, unless its tab is closed: a closed one has neither a harness nor a directory that counts any more.
const drivers::SessionSnapshot* UnifiedServerEngine::open_outside_tab(const std::string& sid) const {
    std::uint64_t id = 0;
    const char* const end = sid.data() + sid.size();
    const auto parsed = std::from_chars(sid.data(), end, id);
    if (parsed.ec == std::errc{} && parsed.ptr == end && bus_->session_archived(id)) return nullptr;
    return drivers_->session(sid);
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
    // Never a wait: core gives an ending server 1 s for its whole hand-over (core/supervisor/peer.cpp kHandoverWaitMs).
    if (outside_bus_ && bus_clock_ != nullptr) outside_bus_->release(bus_clock_->now_ms());
    outside_bus_.reset();
    outside_runner_.reset();
    outside_store_.reset();
    outside_elsewhere_.clear();
}

}  // namespace nexus::app::engine
