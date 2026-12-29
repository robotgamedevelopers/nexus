// What the running server tells nexus_health and nexus_version of itself (row 1.7): the facts of the caller's own
// session, the bus's own answer and the versions this program was built as. The words are app/broker/status_tools.cpp's
// (v1.0.80: drivers/claude/src/health.ts healthText, src/server/server.cpp formatVersionReply). A fact this server
// does not have is left out or said to be unknown; none is made up.
#include "app/broker/bus_duty_host.h"
#include "app/engine/bus_wake_sink.h"
#include "app/engine/engine.h"
#include "app/engine/house_pass.h"
#include "app/sync/prompt_outbox.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>

#ifndef NEXUS_ENGINE_VERSION_STR
#define NEXUS_ENGINE_VERSION_STR ""
#endif
#ifndef NEXUS_ENGINE_COMMIT_STR
#define NEXUS_ENGINE_COMMIT_STR ""
#endif

namespace nexus::app::engine {

std::string_view engine_version() { return NEXUS_ENGINE_VERSION_STR; }

namespace {

broker::SessionMeterSnapshot meter_of(const drivers::SessionMeter& in) {
    broker::SessionMeterSnapshot out;
    if (in.context_used) out.context_used = static_cast<std::int64_t>(*in.context_used);
    if (in.context_window) out.context_window = static_cast<std::int64_t>(*in.context_window);
    if (in.tokens) {
        out.has_tokens = true;
        out.tokens_in = in.tokens->input;
        out.tokens_out = in.tokens->output;
        out.cached_read = in.tokens->cached_read.value_or(0);
        out.cached_write = in.tokens->cached_write.value_or(0);
    }
    if (in.cost_usd) out.cost_usd = *in.cost_usd;
    for (const drivers::MeterQuota& q : in.quota) {
        broker::SessionMeterSnapshot::QuotaRow row;
        row.minutes = static_cast<int>(q.minutes);
        row.model = q.model;
        row.used_percent = q.used_percent;
        out.quota.push_back(std::move(row));
    }
    return out;
}

// `asked-every <days>` in the server home's config (v1.0.80 src/server/home.cpp:268-275; the file is where
// server_dashboards.h reads it). Not a whole number of at most three digits: named on stderr, and never asked.
std::uint64_t asked_every_days(const std::string& path) {
    std::ifstream in(path);
    std::string line, days;
    while (std::getline(in, line)) {
        std::istringstream words(line);
        std::string key, value, more;
        if (words >> key && key == "asked-every") {
            words >> value;
            days = words >> more ? value + " " + more : value;
        }
    }
    if (days.empty()) return 0;
    if (days.size() <= 3 && days.find_first_not_of("0123456789") == std::string::npos) return std::stoull(days);
    std::fprintf(stderr, "nexus engine: %s: asked-every %s is not a whole number of days (0 for never)\n", path.c_str(),
                 days.c_str());
    return 0;
}

}  // namespace

std::vector<bus::HeldByDriver> UnifiedServerEngine::held_by_driver(std::uint64_t id) const {
    const auto* snap = drivers_ ? drivers_->session(std::to_string(id)) : nullptr;
    return snap != nullptr ? held_mail(*snap) : std::vector<bus::HeldByDriver>{};
}

void UnifiedServerEngine::fill_caller_from_server(broker::CallerContext& caller) const {
    broker::HealthSnapshot& health = caller.health;
    // The session the call came from, as its connection names it, and only when it is this AI's.
    const drivers::SessionSnapshot* snap = drivers_ ? drivers_->session(caller.session_id) : nullptr;
    if (snap != nullptr && snap->config.ai_name != caller.ai_name) snap = nullptr;
    if (snap == nullptr) {
        health.capacity = "Sub-agents: not known (this call names no session of yours).";
    } else {
        health.harness = std::string(drivers::harness_name(snap->config.harness));
        // v1 drivers/claude/src/driver.ts:887-891: the agents by their labels, the background programs counted.
        for (std::size_t i = 0; i < snap->child_labels.size(); ++i) {
            if (i < snap->child_programs.size() && snap->child_programs[i] != 0) ++health.background_programs;
            else health.subagent_labels.push_back(snap->child_labels[i]);
        }
        if (snap->child_count > snap->child_labels.size()) {
            health.background_programs += snap->child_count - snap->child_labels.size();
        }
        health.subagent_limit = snap->config.harness == drivers::Harness::Antigravity
                                    ? static_cast<std::int64_t>(-1)
                                    : static_cast<std::int64_t>(snap->config.max_subagents);
        if (snap->meter.has_value()) health.meter = meter_of(*snap->meter);
        if (const auto* batch = drivers_->grok_batch_runner(caller.session_id)) health.batch = batch->state().health_line();
    }
    // The bus's line is its own answer to `pending`, as in v1 (health.ts: the pending query). A child has no mail.
    if (bus_ && bus_clock_) {
        broker::PeerBusQuery query;
        query.action = "pending";
        const broker::DutyAnswer said = broker::BusDutyHost(*bus_, *bus_clock_, {}, {}, [this](std::uint64_t id) { return held_by_driver(id); })
                                            .peer_query(caller, query);
        health.bus_kind = broker::HealthSnapshot::BusKind::query;
        health.bus_error = !said.ok;
        health.bus_text = said.text;
    }

    broker::VersionSnapshot& versions = caller.versions;
    versions.app_version = NEXUS_ENGINE_VERSION_STR;
    versions.build = cfg_.build_id;
    versions.commit = NEXUS_ENGINE_COMMIT_STR;
    // Each window by what it told. One of a build before it could tell is no v1 of before 1.0.27, v1's words for none.
    if (server_sync_) {
        for (auto& client : server_sync_->connected_clients()) {
            versions.clients.push_back(broker::VersionClient{
                std::move(client.id), client.app_version.empty() ? "version not reported" : std::move(client.app_version)});
        }
    }
}

void UnifiedServerEngine::fill_ledger(const std::string& ai, std::uint64_t session, broker::LedgerView& view) const {
    if (job_sweeps_) view.owned = job_sweeps_->lines(ai);
    else if (stored_owned_work_) view.owned = broker::owned_lines(stored_owned_work_->list(ai));
    if (!drivers_) return;
    std::map<std::uint64_t, const drivers::SessionSnapshot*> mine;  // oldest first
    for (const std::string& sid : drivers_->session_ids()) {
        const auto* s = drivers_->session(sid);
        std::uint64_t id = 0;
        const auto read = std::from_chars(sid.data(), sid.data() + sid.size(), id);
        if (s == nullptr || s->closed || s->config.ai_name != ai || read.ec != std::errc{} || read.ptr != sid.data() + sid.size()) continue;
        mine[id] = s;
    }
    for (const auto& [id, s] : mine) {
        view.person_queued += static_cast<std::size_t>(
            std::count_if(s->queue.begin(), s->queue.end(), [](const auto& p) { return !p.is_peer && !p.is_wake; }));
        if (id == session) continue;
        std::string line = "your conversation " + std::to_string(id);
        if (s->open_turn != 0 || s->child_count != 0) {
            line += " is working";
            if (s->child_count != 0) line += " (" + std::to_string(s->child_count) + " sub-agents or background programs)";
            view.working.push_back(std::move(line));
            continue;
        }
        if (s->next_turn <= 1) continue;  // it never had a turn
        if (const std::string name = sync::read_session_name(*store_, std::to_string(id)); !name.empty()) line += " (\"" + name + "\")";
        line += ": ";
        if (s->credits.out()) {
            const std::uint64_t reset = s->credits.reset_at();
            line += "out of credits" + (reset != 0 ? ", until " + bus::utc_time(reset * 1000) : std::string());
        } else {
            line += s->driver_down ? "stopped, its driver down" : "idle, no turn open";
        }
        if (const std::size_t waits = s->queue.size(); waits != 0) {
            line += "; " + std::to_string(waits) + (waits == 1 ? " prompt waits" : " prompts wait") + " for its next turn";
        }
        view.others.push_back(line + ". nexus started nothing there for you");
    }
}

// The lines each session's return summaries named (v1 src/sync/hub.cpp toldKey): a record a session, a line each. An older
// build does not read it.
constexpr const char* kToldRunningKind = "bus.told_running";

void UnifiedServerEngine::open_return_summary() {
    bus_->set_return_facts_fn([this](const std::string& ai, std::uint64_t session, bus::ReturnFacts& facts) {
        fill_ledger(ai, session, facts.view);
        facts.mail = broker::ledger_mail([this](std::uint64_t id) { return held_by_driver(id); }, engine_now_ms());
        const auto* snap = drivers_ ? drivers_->session(std::to_string(session)) : nullptr;
        if (snap != nullptr) facts.account = snap->config.account;
    });
    std::map<std::uint64_t, std::set<std::string>> told;
    for (const auto& record : store_->list(kToldRunningKind)) {
        std::uint64_t session = 0;
        const char* end = record.key.data() + record.key.size();
        if (const auto r = std::from_chars(record.key.data(), end, session); r.ec != std::errc{} || r.ptr != end) continue;
        std::istringstream lines(std::string(record.value.begin(), record.value.end()));
        for (std::string line; std::getline(lines, line);) told[session].insert(line);
    }
    bus_->set_told_running(std::move(told), [this](std::uint64_t session, const std::set<std::string>& lines) {
        std::string text;
        for (const std::string& line : lines) text += line + "\n";
        const auto kept = store_->transact([&](store::Transaction& tx) {
            return tx.put(kToldRunningKind, std::to_string(session), store::Bytes(text.begin(), text.end()));
        });
        if (!kept.is_ok()) {
            std::fprintf(stderr, "nexus engine: what a return summary named is not kept, and is named again: %s\n", kept.message().c_str());
        }
    });
}

void UnifiedServerEngine::configure_house(broker::BrokerConfig& config) const {
    // v1.0.80 src/server/server.cpp:812-838: the files in <server dir>/house, the source in the running build.
    config.clock_ms = [clock = bus_clock_]() { return clock != nullptr ? clock->now_ms() : 0ULL; };
    if (!cfg_.state_dir.empty()) config.house_dir = cfg_.state_dir + "/house";
    config.asked_every_days = asked_every_days(cfg_.state_dir + "/config");
    config.house_running = house::readSource(cfg_.app_dir, cfg_.build_id);
    config.source_dir = config.house_running.dir;
    config.source_build = config.house_running.build;
    config.source_version = config.house_running.version;
}

// Each minute (v1 kHousePassMs), what the house owes goes out: house_pass.h.
std::size_t UnifiedServerEngine::pass_house(std::uint64_t now_ms) {
    constexpr std::uint64_t kHousePassMs = 60'000;
    if (!broker_ || !bus_ || now_ms < next_house_pass_ms_) return 0;
    next_house_pass_ms_ = now_ms + kHousePassMs;
    broker::HouseTools& house = broker_->house();
    return send_house_messages(house.pass(now_ms, roster_ais_), *bus_, [&](const house::Message& m) {
        std::string why;
        if (!house.delivered(m, now_ms, &why)) {
            std::fprintf(stderr, "nexus engine: house: %s went to %s, not recorded (%s); the next pass records it\n",
                         m.id.c_str(), m.to.c_str(), why.c_str());
        }
    }, house_refused_);
}

// v1.0.80 src/server/drivers.cpp:2869-2875: a turn done well, or ended by the harness's own failure. A stop, a limit
// and a sign-in say nothing of the build. A turn whose end and the next one's start came in one poll is passed over:
// what the snapshot says is then the new turn's.
void UnifiedServerEngine::tell_house_turn_ended(const drivers::SessionSnapshot& snap) {
    if (!broker_) return;
    static const std::set<std::string_view> kHarnessFailed = {"driver_turn_failed", "protocol", "driver_exit",
                                                              "driver_crash"};
    const bool failed = snap.last_turn_errored && kHarnessFailed.count(snap.last_error_code) != 0;
    if (failed) broker_->house().turn_ended(snap.config.ai_name, false);
    else if (!snap.last_turn_errored && snap.turn_answered) broker_->house().turn_ended(snap.config.ai_name, true);
}

}  // namespace nexus::app::engine
