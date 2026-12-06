#include "sessions.h"

#include "json.h"

#include <algorithm>
#include <utility>

namespace nexus::app::drivers {

namespace {

Bytes serialize_session(const SessionSnapshot& s) {
    JsonValue::Object o;
    o["global_id"] = s.global_id;
    o["session_id"] = s.config.session_id;
    o["ai_name"] = s.config.ai_name;
    o["harness"] = std::string(harness_name(s.config.harness));
    o["account"] = s.config.account;
    o["account_has_fallback"] = s.config.account_has_fallback;
    o["binary"] = s.config.binary;
    o["account_home"] = s.config.account_home;
    o["project_dir"] = s.config.project_dir;
    o["memory_dir"] = s.config.memory_dir;
    o["model"] = s.config.model;
    o["effort"] = s.config.effort;
    o["admin"] = s.config.admin;
    o["limited"] = s.config.limited;
    o["include_project_tools"] = s.config.include_project_tools;
    o["native_bus_sender"] = s.config.native_bus_sender;
    o["next_turn"] = JsonValue(s.next_turn);
    o["open_turn"] = JsonValue(s.open_turn);
    o["vendor_session_id"] = s.vendor_session_id;
    o["durable_live"] = s.durable_live;
    o["driver_down"] = s.driver_down;
    o["sign_in_held"] = s.sign_in_held;
    o["wake_pending"] = s.wake_pending;
    o["return_owed"] = JsonValue(static_cast<std::uint64_t>(s.return_owed));
    o["return_carried"] = s.return_carried;
    o["return_sent_count"] = JsonValue(static_cast<std::uint64_t>(s.return_sent_count));
    o["last_return_notice"] = s.last_return_notice;
    o["instructions_commit_sha"] = s.instructions_commit_sha;
    o["instructions_sha256"] = s.instructions_sha256;
    o["credits_out"] = s.credits.out();
    o["credits_reset_at"] = JsonValue(s.credits.reset_at());
    o["credits_account"] = s.credits.out_account();
    o["credits_last_woke"] = JsonValue(s.credits.last_woke_reset_at());
    JsonValue::Array qa;
    for (const auto& q : s.queue) qa.emplace_back(q);
    o["queue"] = JsonValue(std::move(qa));
    const std::string dump = JsonValue(std::move(o)).dump();
    return Bytes(reinterpret_cast<const std::uint8_t*>(dump.data()),
                 reinterpret_cast<const std::uint8_t*>(dump.data()) + dump.size());
}

Status deserialize_session(ByteSpan raw, SessionSnapshot& out) {
    const std::string txt(reinterpret_cast<const char*>(raw.data()), raw.size());
    JsonValue doc;
    Status ps = parse_json(txt, doc);
    if (!ps.is_ok()) return ps;
    out = SessionSnapshot{};
    out.global_id = doc.get_str("global_id").value_or("");
    out.config.session_id = doc.get_str("session_id").value_or("");
    out.config.ai_name = doc.get_str("ai_name").value_or("");
    out.config.harness = parse_harness(doc.get_str("harness").value_or("claude")).value_or(Harness::Claude);
    out.config.account = doc.get_str("account").value_or("");
    out.config.account_has_fallback = doc.get_bool("account_has_fallback").value_or(false);
    out.config.binary = doc.get_str("binary").value_or("");
    out.config.account_home = doc.get_str("account_home").value_or("");
    out.config.project_dir = doc.get_str("project_dir").value_or("");
    out.config.memory_dir = doc.get_str("memory_dir").value_or("");
    out.config.model = doc.get_str("model").value_or("");
    out.config.effort = doc.get_str("effort").value_or("");
    out.config.admin = doc.get_bool("admin").value_or(false);
    out.config.limited = doc.get_bool("limited").value_or(true);
    out.config.include_project_tools = doc.get_bool("include_project_tools").value_or(true);
    out.config.native_bus_sender = doc.get_bool("native_bus_sender").value_or(true);
    out.next_turn = doc.get_u64("next_turn").value_or(1);
    out.open_turn = doc.get_u64("open_turn").value_or(0);
    out.vendor_session_id = doc.get_str("vendor_session_id").value_or("");
    out.durable_live = doc.get_bool("durable_live").value_or(false);
    out.driver_down = doc.get_bool("driver_down").value_or(false);
    out.sign_in_held = doc.get_bool("sign_in_held").value_or(false);
    out.wake_pending = doc.get_bool("wake_pending").value_or(false);
    out.return_owed = static_cast<std::uint32_t>(doc.get_u64("return_owed").value_or(0));
    out.return_carried = doc.get_bool("return_carried").value_or(false);
    out.return_sent_count = static_cast<std::uint32_t>(doc.get_u64("return_sent_count").value_or(0));
    out.last_return_notice = doc.get_str("last_return_notice").value_or("");
    out.instructions_commit_sha = doc.get_str("instructions_commit_sha").value_or("");
    out.instructions_sha256 = doc.get_str("instructions_sha256").value_or("");
    out.credits.restore(doc.get_bool("credits_out").value_or(false),
                        doc.get_u64("credits_reset_at").value_or(0),
                        doc.get_str("credits_account").value_or(""),
                        doc.get_u64("credits_last_woke").value_or(0));
    if (const JsonValue* qa = doc.get("queue"); qa && qa->as_array()) {
        for (const auto& item : *qa->as_array()) {
            if (const auto* qs = item.as_string()) out.queue.push_back(*qs);
        }
    }
    return Status::ok();
}

} // namespace

DriverSessionManager::DriverSessionManager(store::Store& store, ProcessHost& host, std::string server_guid,
                                           std::string server_home, DriverFaultToggles faults)
    : store_(store),
      host_(host),
      server_guid_(std::move(server_guid)),
      server_home_(std::move(server_home)),
      faults_(faults) {}

Status DriverSessionManager::open(store::Store& store, ProcessHost& host, std::string server_guid,
                                  std::string server_home, std::unique_ptr<DriverSessionManager>& out,
                                  DriverFaultToggles faults) {
    if (server_guid.empty()) return Status::refused("server_guid must not be empty");
    std::unique_ptr<DriverSessionManager> mgr(
        new DriverSessionManager(store, host, std::move(server_guid), std::move(server_home), faults));
    Status rs = mgr->recover_from_store();
    if (!rs.is_ok()) return rs;
    out = std::move(mgr);
    return Status::ok();
}

Status DriverSessionManager::persist_session(const SessionSnapshot& snap) {
    return store_.transact([&](store::Transaction& tx) {
        return tx.put(std::string(kSessionKind), snap.config.session_id, serialize_session(snap),
                      store::SchemaVersion{1, 0, 1});
    });
}

Status DriverSessionManager::recover_from_store() {
    (void)updater_.load_from_store(store_);
    for (const auto& r : store_.list(std::string(kSessionKind))) {
        SessionSnapshot s;
        Status ds = deserialize_session(ByteSpan(r.value), s);
        if (!ds.is_ok()) return ds;

        bool mutated = false;
        // EndedWork / cut-turn recovery: a driver started before crash/swap with no observed exit MUST emit
        // an explicit RETURNED notice and never silently drop unconfirmed notices!
        if (s.durable_live || s.open_turn != 0) {
            s.durable_live = false;
            const bool was_open = (s.open_turn != 0);
            s.open_turn = 0;
            s.driver_alive = false;
            s.driver_down = true;
            if (!faults_.drop_turn_return_on_crash) {
                if (was_open || s.return_carried || s.return_owed == 0) {
                    ++s.return_owed;
                }
                s.last_return_notice =
                    "RETURNED: nexus-server restarted before your previous driver/turn ended; verify background work.";
            } else {
                s.return_owed = 0;
            }
            s.return_carried = false;
            mutated = true;
        }
        if (mutated) {
            Status ps = persist_session(s);
            if (!ps.is_ok()) return ps;
        }
        if (!s.config.binary.empty()) {
            updater_.use(std::string(harness_name(s.config.harness)), s.config.binary);
        }
        Runtime rt;
        rt.snap = std::move(s);
        rt.adapter = std::make_unique<HarnessAdapter>(rt.snap.config.harness);
        rt.adapter->set_image_scope(
            CodexImageScope{rt.snap.config.project_dir, rt.snap.config.account_home, rt.snap.config.keep_out});
        sessions_.emplace(rt.snap.config.session_id, std::move(rt));
    }
    return Status::ok();
}

Status DriverSessionManager::create_or_update_session(const SessionConfig& cfg) {
    if (cfg.session_id.empty() || cfg.ai_name.empty()) {
        return Status::refused("session_id and ai_name must not be empty");
    }
    auto it = sessions_.find(cfg.session_id);
    if (it == sessions_.end()) {
        Runtime rt;
        rt.snap.global_id = server_guid_ + "." + cfg.session_id;
        rt.snap.config = cfg;
        rt.adapter = std::make_unique<HarnessAdapter>(cfg.harness);
        rt.adapter->set_image_scope(CodexImageScope{cfg.project_dir, cfg.account_home, cfg.keep_out});
        Status ps = persist_session(rt.snap);
        if (!ps.is_ok()) return ps;
        if (!cfg.binary.empty()) {
            updater_.use(std::string(harness_name(cfg.harness)), cfg.binary);
        }
        sessions_.emplace(cfg.session_id, std::move(rt));
        return Status::ok();
    }
    if (it->second.snap.config.account != cfg.account) {
        it->second.snap.credits.account_changed();
    }
    it->second.snap.config = cfg;
    it->second.adapter = std::make_unique<HarnessAdapter>(cfg.harness);
    it->second.adapter->set_image_scope(CodexImageScope{cfg.project_dir, cfg.account_home, cfg.keep_out});
    if (!cfg.binary.empty()) {
        updater_.use(std::string(harness_name(cfg.harness)), cfg.binary);
    }
    return persist_session(it->second.snap);
}

const SessionSnapshot* DriverSessionManager::session(const std::string& session_id) const {
    auto it = sessions_.find(session_id);
    return it == sessions_.end() ? nullptr : &it->second.snap;
}

std::vector<std::string> DriverSessionManager::session_ids() const {
    std::vector<std::string> out;
    out.reserve(sessions_.size());
    for (const auto& [id, _] : sessions_) out.push_back(id);
    return out;
}

Status DriverSessionManager::load_instructions_and_room(const std::string& session_id,
                                                        const CommittedInstructionsRequest& req,
                                                        const GitRunner& git, const RealpathFn& realpath_fn) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;

    CommittedInstructionsResult res;
    Status rs = read_committed_instructions(req, res, git, realpath_fn);
    if (!rs.is_ok()) return rs;

    std::string memory_md;
    if (!rt.snap.config.memory_dir.empty() && !server_home_.empty()) {
        Status ms = read_memory_markdown(rt.snap.config.memory_dir, server_home_, rt.snap.config.keep_out, memory_md);
        if (!ms.is_ok()) return ms;
    }

    rt.startup_context = compose_startup_context(rt.snap.config.harness, res.prompt_text, memory_md,
                                                 rt.snap.config.project_dir,
                                                 rt.snap.config.include_project_tools,
                                                 rt.snap.config.native_bus_sender);
    rt.snap.instructions_commit_sha = res.commit_sha;
    rt.snap.instructions_sha256 = res.sha256_hex;
    rt.snap.loaded_from_dirty_tree = false;

    if (rt.snap.config.harness == Harness::Antigravity && !rt.snap.config.account_home.empty()) {
        AntigravityRoomConfig room;
        room.home_dir = rt.snap.config.account_home;
        room.project_dir = rt.snap.config.project_dir;
        room.instructions = rt.startup_context;
        room.include_project_tools = rt.snap.config.include_project_tools;
        Status ws = write_antigravity_room(room);
        if (!ws.is_ok()) return ws;
    }
    return persist_session(rt.snap);
}

Status DriverSessionManager::test_load_dirty_instructions(const std::string& session_id,
                                                          std::string_view dirty_text) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    if (!faults_.allow_dirty_instructions) {
        return Status::refused("refused reading dirty uncommitted working-tree instructions without HEAD^{commit}");
    }
    it->second.startup_context = std::string(dirty_text);
    it->second.snap.loaded_from_dirty_tree = true;
    return Status::ok();
}

Status DriverSessionManager::start_driver(const std::string& session_id, std::vector<int> preserve_fds) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (rt.snap.driver_alive && rt.proc != nullptr) return Status::ok();

    HarnessLaunchOptions lopts;
    lopts.harness = rt.snap.config.harness;
    lopts.binary = rt.snap.config.binary;
    lopts.account_home = rt.snap.config.account_home;
    lopts.resume_session = rt.snap.vendor_session_id;
    lopts.model = rt.snap.config.model;
    lopts.effort = rt.snap.config.effort;
    lopts.include_project_tools = rt.snap.config.include_project_tools;
    lopts.wall.admin = rt.snap.config.admin;
    lopts.wall.limited = rt.snap.config.limited;
    lopts.wall.cwd = rt.snap.config.project_dir;
    lopts.wall.memory_dir = rt.snap.config.memory_dir;
    lopts.wall.read_dirs = rt.snap.config.read_dirs;
    lopts.wall.keep_out = rt.snap.config.keep_out;
    lopts.wall.deny_write = rt.snap.config.deny_write;

    HarnessLaunchSpec spec;
    Status ls = build_launch_spec(lopts, spec);
    if (!ls.is_ok()) return ls;

    // EndedWork.tla StartDriver: commit durable_live BEFORE spawning the child process!
    rt.snap.durable_live = true;
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) return ps;

    std::unique_ptr<ProcessHandle> proc;
    Status sp = host_.spawn(spec, preserve_fds, proc);
    if (!sp.is_ok()) {
        rt.snap.durable_live = false;
        (void)persist_session(rt.snap);
        return sp;
    }

    rt.proc = std::move(proc);
    rt.snap.driver_alive = true;
    rt.snap.driver_down = false;

    if (rt.snap.config.harness != Harness::Mock) {
        const std::string init_msg = rt.adapter->encode_initialize(rt.next_req_id++, rt.startup_context);
        if (!init_msg.empty()) (void)rt.proc->write_line(init_msg);
        const std::string open_msg = rt.adapter->encode_session_open(
            rt.next_req_id++, rt.snap.config.project_dir, rt.snap.vendor_session_id,
            rt.snap.config.include_project_tools, rt.snap.config.model, rt.snap.config.effort);
        if (!open_msg.empty()) (void)rt.proc->write_line(open_msg);
    }
    return Status::ok();
}

Status DriverSessionManager::open_turn_internal(Runtime& rt, std::string prompt, bool is_wake,
                                                std::uint64_t now_ms, std::uint64_t* turn_out) {
    (void)now_ms;
    if (rt.snap.open_turn != 0 && !faults_.allow_overlapping_turns) {
        return Status::conflict("OneTurn invariant: session already has open turn " +
                                std::to_string(rt.snap.open_turn));
    }
    if (rt.snap.driver_down || rt.snap.sign_in_held) {
        return Status::refused("cannot open turn while driver is down or held for sign-in");
    }
    if (!rt.snap.driver_alive || rt.proc == nullptr) {
        Status ss = start_driver(rt.snap.config.session_id);
        if (!ss.is_ok()) return ss;
    }

    std::string full_prompt;
    if (rt.snap.return_owed > 0) {
        const std::string repeat = rt.snap.return_sent_count > 0 ? " (possibly repeated)" : "";
        full_prompt += "[" + rt.snap.last_return_notice + repeat + "]\n\n";
        rt.snap.return_carried = true;
        ++rt.snap.return_sent_count;
    }
    full_prompt += prompt;

    const std::uint64_t turn = rt.snap.next_turn++;
    rt.snap.open_turn = turn;
    if (is_wake) rt.snap.wake_pending = false;

    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) return ps;

    std::string line;
    if (rt.snap.config.harness == Harness::Mock) {
        line = proto::encode_server_message(proto::Send{turn, full_prompt, is_wake, false});
    } else {
        line = rt.adapter->encode_turn_start(rt.next_req_id++, turn, rt.snap.vendor_session_id,
                                             full_prompt, rt.snap.config.model, rt.snap.config.effort);
    }
    Status ws = rt.proc->write_line(line);
    if (!ws.is_ok()) return ws;

    if (turn_out) *turn_out = turn;
    return Status::ok();
}

Status DriverSessionManager::submit_prompt(const std::string& session_id, std::string prompt,
                                           std::uint64_t* turn_out) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;

    if (rt.snap.open_turn != 0 && !faults_.allow_overlapping_turns) {
        // Strict OneTurn: enqueue instead of overlapping two turns!
        rt.snap.queue.push_back(std::move(prompt));
        if (turn_out) *turn_out = 0;
        return persist_session(rt.snap);
    }
    return open_turn_internal(rt, std::move(prompt), false, 0, turn_out);
}

Status DriverSessionManager::steer_open_turn(const std::string& session_id, std::string text) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (rt.snap.open_turn == 0 || !rt.proc) {
        return Status::refused("no open turn to steer");
    }
    const std::string line = rt.adapter->encode_steer(rt.next_req_id++, rt.snap.open_turn, rt.next_steer_id++,
                                                      rt.snap.vendor_session_id, text);
    return rt.proc->write_line(line);
}

Status DriverSessionManager::stop_open_turn(const std::string& session_id) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (rt.snap.open_turn == 0 || !rt.proc) return Status::ok();
    const std::string line = rt.adapter->encode_stop(rt.next_req_id++, rt.snap.open_turn, rt.snap.vendor_session_id);
    return rt.proc->write_line(line);
}

Status DriverSessionManager::send_automated_wake(const std::string& session_id, std::string prompt,
                                                 std::uint64_t now_ms, std::uint64_t* turn_out) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;

    if (!faults_.wake_while_throttled &&
        !rt.snap.credits.can_auto_send(now_ms, rt.snap.config.harness, rt.snap.config.account_has_fallback)) {
        rt.snap.wake_pending = true;
        (void)persist_session(rt.snap);
        return Status::refused("OutOfCredits hold active before reset_at; refusing automated wake");
    }
    if (rt.snap.open_turn != 0) {
        rt.snap.wake_pending = true;
        return persist_session(rt.snap);
    }
    if (!faults_.wake_while_throttled || rt.snap.credits.can_auto_send(now_ms, rt.snap.config.harness, rt.snap.config.account_has_fallback)) {
        rt.snap.credits.answered();
    } else {
        // Faulty wake test mode: still clear credits_out on open so TLA trace matches LiftCreditHold.
        rt.snap.credits.answered();
    }
    rt.snap.driver_down = false;
    return open_turn_internal(rt, std::move(prompt), true, now_ms, turn_out);
}

void DriverSessionManager::update_meter_from_usage(Runtime& rt, const proto::Usage& u,
                                                   std::optional<double> cost) {
    if (!rt.snap.meter.has_value()) rt.snap.meter = SessionMeter{};
    auto& m = *rt.snap.meter;
    if (u.context_used) m.context_used = u.context_used;
    if (u.context_window) m.context_window = u.context_window;
    if (u.input || u.output || u.cache_read || u.cache_write) {
        if (!m.tokens) m.tokens = MeterTokens{};
        if (u.input) m.tokens->input = *u.input;
        if (u.output) m.tokens->output = *u.output;
        if (u.cache_read) m.tokens->cached_read = *u.cache_read;
        if (u.cache_write) m.tokens->cached_write = *u.cache_write;
    }
    if (cost) m.cost_usd = cost;
}

Status DriverSessionManager::apply_driver_message(Runtime& rt, const proto::DriverMessage& msg,
                                                  std::uint64_t now_ms) {
    if (const auto* h = std::get_if<proto::Hello>(&msg)) {
        rt.snap.features = h->features;
        return Status::ok();
    }
    if (const auto* ses = std::get_if<proto::Session>(&msg)) {
        rt.snap.vendor_session_id = ses->id;
        return persist_session(rt.snap);
    }
    if (const auto* ca = std::get_if<proto::ChildAgents>(&msg)) {
        // Strictly separate from open_turn: child_count can be > 0 while open_turn == 0!
        const std::uint32_t prev_count = rt.snap.child_count;
        rt.snap.child_count = ca->count;
        rt.snap.child_labels = ca->labels;
        if (prev_count > 0 && ca->count == 0 && rt.snap.open_turn == 0) {
            rt.snap.wake_pending = true;
        }
        return Status::ok();
    }
    if (const auto* q = std::get_if<proto::Quota>(&msg)) {
        if (!rt.snap.meter.has_value()) rt.snap.meter = SessionMeter{};
        bool found = false;
        for (auto& eq : rt.snap.meter->quota) {
            if (eq.minutes == q->minutes && eq.model == q->model) {
                eq.used_percent = static_cast<double>(q->used_percent);
                found = true;
                break;
            }
        }
        if (!found) {
            rt.snap.meter->quota.push_back(MeterQuota{q->minutes, static_cast<double>(q->used_percent), q->model});
        }
        if (q->has_fallback_credits) rt.snap.config.account_has_fallback = true;
        if (q->used_percent >= 100 && !account_has_fallback_credits(rt.snap.config.harness,
                                                                    rt.snap.config.account_has_fallback)) {
            rt.snap.credits.limit_reported(q->resets_at, rt.snap.config.account);
            rt.snap.credits.exhausted();
            if (q->resets_at && !rt.snap.config.account.empty()) {
                (void)CreditsBook::record_out(store_, rt.snap.config.account, *q->resets_at);
            }
        }
        return Status::ok();
    }
    if (const auto* us = std::get_if<proto::Usage>(&msg)) {
        update_meter_from_usage(rt, *us, std::nullopt);
        return Status::ok();
    }
    if (const auto* mu = std::get_if<proto::MeterUpdate>(&msg)) {
        if (!rt.snap.meter.has_value()) rt.snap.meter = SessionMeter{};
        if (mu->usage) update_meter_from_usage(rt, *mu->usage, mu->cost_usd);
        if (mu->context_used) rt.snap.meter->context_used = mu->context_used;
        if (mu->context_window) rt.snap.meter->context_window = mu->context_window;
        if (mu->cost_usd) rt.snap.meter->cost_usd = mu->cost_usd;
        if (!mu->quota.empty()) {
            rt.snap.meter->quota.clear();
            for (const auto& qi : mu->quota) {
                rt.snap.meter->quota.push_back(MeterQuota{qi.minutes, static_cast<double>(qi.used_percent), qi.model});
            }
        }
        return Status::ok();
    }
    if (const auto* er = std::get_if<proto::Error>(&msg)) {
        if (er->code == proto::ErrorCode::NoCredential) {
            rt.snap.sign_in_held = true;
            rt.snap.driver_down = true;
        } else if (er->code == proto::ErrorCode::UsageLimit) {
            const bool fallback = account_has_fallback_credits(rt.snap.config.harness,
                                                               rt.snap.config.account_has_fallback);
            rt.snap.wake_pending = true;
            if (!fallback) {
                rt.snap.credits.limit_reported(er->resets_at, rt.snap.config.account);
                rt.snap.credits.exhausted();
                if (er->resets_at && !rt.snap.config.account.empty()) {
                    (void)CreditsBook::record_out(store_, rt.snap.config.account, *er->resets_at);
                }
                rt.snap.driver_down = true;
            }
        } else if (er->code == proto::ErrorCode::RateLimit) {
            rt.snap.credits.throttled(er->resets_at);
        }
        rt.snap.open_turn = 0;
        rt.snap.return_carried = false; // Turn did not confirm!
        return persist_session(rt.snap);
    }
    if (const auto* wk = std::get_if<proto::Wake>(&msg)) {
        if (rt.snap.credits.can_auto_send(now_ms, rt.snap.config.harness, rt.snap.config.account_has_fallback)) {
            if (rt.snap.open_turn == 0 && !rt.snap.driver_down) {
                return open_turn_internal(rt, wk->prompt, true, now_ms, nullptr);
            }
        }
        rt.snap.wake_pending = true;
        return persist_session(rt.snap);
    }
    if (const auto* dn = std::get_if<proto::Done>(&msg)) {
        if (dn->usage || dn->session_cost_usd) {
            update_meter_from_usage(rt, dn->usage.value_or(proto::Usage{}), dn->session_cost_usd);
        }
        rt.snap.open_turn = 0;
        if (dn->outcome == proto::Outcome::Ok) {
            rt.snap.credits.answered();
            if (!rt.snap.config.account.empty()) (void)CreditsBook::record_back(store_, rt.snap.config.account);
            if (rt.snap.return_carried) {
                // Confirm step of EndedWork.tla: ONLY clear RETURNED on confirmed completion!
                rt.snap.return_owed = 0;
                rt.snap.return_carried = false;
                rt.snap.return_sent_count = 0;
                rt.snap.last_return_notice.clear();
            }
        } else {
            rt.snap.return_carried = false; // Must re-deliver if still owed.
            if (dn->outcome == proto::Outcome::Error) rt.snap.driver_down = true;
        }
        Status ps = persist_session(rt.snap);
        if (!ps.is_ok()) return ps;

        // Pop next queued prompt now that turn has closed cleanly.
        if (!rt.snap.queue.empty() && !rt.snap.driver_down &&
            rt.snap.credits.can_auto_send(now_ms, rt.snap.config.harness, rt.snap.config.account_has_fallback)) {
            std::string next_p = std::move(rt.snap.queue.front());
            rt.snap.queue.pop_front();
            return open_turn_internal(rt, std::move(next_p), false, now_ms, nullptr);
        }
        return Status::ok();
    }
    return Status::ok();
}

Status DriverSessionManager::poll_session(const std::string& session_id, int timeout_ms, std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (!rt.proc) return Status::ok();

    std::vector<std::string> lines;
    bool eof = false;
    Status rs = rt.proc->read_lines(timeout_ms, lines, eof);
    if (!rs.is_ok()) return rs;

    for (const auto& ln : lines) {
        std::vector<proto::DriverMessage> evs;
        Status fs = rt.adapter->feed_vendor_line(ln, rt.snap.open_turn, evs);
        if (!fs.is_ok()) return fs;
        for (const auto& ev : evs) {
            Status as = apply_driver_message(rt, ev, now_ms);
            if (!as.is_ok()) return as;
        }
    }

    const ProcessExit ex = rt.proc->poll_exit();
    if (ex.exited || eof) {
        const bool had_open = (rt.snap.open_turn != 0);
        const bool had_children = (rt.snap.child_count > 0);
        rt.proc.reset();
        rt.snap.driver_alive = false;
        rt.snap.durable_live = false;
        rt.snap.open_turn = 0;
        rt.snap.child_count = 0;
        rt.snap.child_labels.clear();
        if ((had_open || had_children) && !faults_.drop_turn_return_on_crash) {
            ++rt.snap.return_owed;
            rt.snap.last_return_notice = "RETURNED: driver exited while turn/background work was open.";
            rt.snap.driver_down = true;
        } else if (faults_.drop_turn_return_on_crash) {
            rt.snap.return_owed = 0;
            rt.snap.driver_down = true;
        }
        rt.snap.return_carried = false;
        return persist_session(rt.snap);
    }
    return Status::ok();
}

Status DriverSessionManager::handle_driver_crash(const std::string& session_id, std::string reason) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (rt.proc) {
        (void)rt.proc->terminate(true);
        rt.proc.reset();
    }
    const bool had_open = (rt.snap.open_turn != 0);
    const bool had_work = had_open || rt.snap.child_count > 0 || rt.snap.durable_live;
    rt.snap.driver_alive = false;
    rt.snap.durable_live = false;
    rt.snap.open_turn = 0;
    rt.snap.child_count = 0;
    rt.snap.child_labels.clear();
    rt.snap.driver_down = true;
    rt.snap.return_carried = false;
    if (had_work && !faults_.drop_turn_return_on_crash) {
        if (had_open || rt.snap.return_owed == 0) ++rt.snap.return_owed;
        rt.snap.last_return_notice = "RETURNED: " + reason + ".";
    } else if (faults_.drop_turn_return_on_crash) {
        rt.snap.return_owed = 0;
    }
    return persist_session(rt.snap);
}

Status DriverSessionManager::admin_start(const std::string& session_id, bool requester_is_admin,
                                         std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;

    if (!faults_.allow_admin_start_zero_quota) {
        AdminStartCheckInput chk;
        chk.is_requester_admin = requester_is_admin;
        chk.driver_down = rt.snap.driver_down;
        chk.sign_in_held = rt.snap.sign_in_held;
        chk.credits_out = rt.snap.credits.holds(now_ms, account_has_fallback_credits(
                                                            rt.snap.config.harness,
                                                            rt.snap.config.account_has_fallback)) ||
                          rt.snap.credits.out();
        chk.reset_at_s = rt.snap.credits.reset_at();
        chk.harness = rt.snap.config.harness;
        chk.account_has_fallback = rt.snap.config.account_has_fallback;
        chk.model = rt.snap.config.model;
        if (rt.snap.meter.has_value()) chk.quota = rt.snap.meter->quota;

        Status cs = can_admin_start(chk);
        if (!cs.is_ok()) return cs;
    }

    rt.snap.driver_down = false;
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) return ps;

    if (!rt.snap.queue.empty()) {
        std::string next_p = std::move(rt.snap.queue.front());
        rt.snap.queue.pop_front();
        return open_turn_internal(rt, std::move(next_p), false, now_ms, nullptr);
    }
    return Status::ok();
}

std::vector<std::string> DriverSessionManager::check_reset_auto_wakes(std::uint64_t now_ms) {
    std::vector<std::string> woke;
    const std::uint64_t now_s = now_ms / 1000ULL;
    std::vector<std::string> expired_accounts;
    (void)CreditsBook::expire(store_, now_s, &expired_accounts);

    for (auto& [sid, rt] : sessions_) {
        if (rt.snap.credits.check_reset_auto_wake(now_ms, rt.snap.config.harness,
                                                  rt.snap.config.account_has_fallback)) {
            rt.snap.driver_down = false;
            if (rt.snap.wake_pending && rt.snap.open_turn == 0 && !rt.snap.sign_in_held) {
                Status ws = open_turn_internal(rt, "Credits have reset; resuming queued/pending work.",
                                               true, now_ms, nullptr);
                if (ws.is_ok()) woke.push_back(sid);
            } else {
                (void)persist_session(rt.snap);
                woke.push_back(sid);
            }
        }
    }
    return woke;
}

std::string DriverSessionManager::health_report(const std::string& session_id,
                                                const std::vector<std::pair<std::string, std::string>>& drops,
                                                const HealthBusStatus& bus, std::string_view capacity) const {
    auto it = sessions_.find(session_id);
    const std::optional<SessionMeter> meter = (it == sessions_.end()) ? std::nullopt : it->second.snap.meter;
    return health_text(drops, bus, capacity, meter);
}

bool DriverSessionManager::all_turns_quiet(Harness harness) const {
    for (const auto& [_, rt] : sessions_) {
        if (rt.snap.config.harness == harness && rt.snap.open_turn != 0) return false;
    }
    return true;
}

} // namespace nexus::app::drivers
