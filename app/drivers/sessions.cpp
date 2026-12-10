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
    o["max_subagents"] = JsonValue(static_cast<std::uint64_t>(clamp_max_subagents(s.config.max_subagents)));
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
    o["open_turn_is_peer"] = s.open_turn_is_peer;
    o["turn_answered"] = s.turn_answered;
    o["mcp_wait_active"] = s.mcp_wait_active;
    o["mcp_wait_nonce"] = s.mcp_wait_nonce;
    o["mcp_wait_tool"] = s.mcp_wait_tool;
    o["mcp_preempt_count"] = JsonValue(static_cast<std::uint64_t>(s.mcp_preempt_count));
    o["last_mcp_yield_notice"] = s.last_mcp_yield_notice;
    o["growing_text"] = s.growing_text;
    JsonValue::Array ta;
    for (const auto& ti : s.transcript) {
        JsonValue::Object to;
        const char* ks = "notice";
        switch (ti.kind) {
            case SessionSnapshot::TranscriptItem::Kind::UserPrompt: ks = "user"; break;
            case SessionSnapshot::TranscriptItem::Kind::AiText: ks = "ai"; break;
            case SessionSnapshot::TranscriptItem::Kind::Notice: ks = "notice"; break;
        }
        to["kind"] = ks;
        to["turn"] = JsonValue(ti.turn);
        to["text"] = ti.text;
        ta.emplace_back(std::move(to));
    }
    o["transcript"] = JsonValue(std::move(ta));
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
    out.config.native_bus_sender = doc.get_bool("native_bus_sender").value_or(false);
    out.config.max_subagents = clamp_max_subagents(
        static_cast<unsigned>(doc.get_u64("max_subagents").value_or(kDefaultMaxSubagents)));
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
    out.open_turn_is_peer = doc.get_bool("open_turn_is_peer").value_or(false);
    out.turn_answered = doc.get_bool("turn_answered").value_or(false);
    out.mcp_wait_active = doc.get_bool("mcp_wait_active").value_or(false);
    out.mcp_wait_nonce = doc.get_str("mcp_wait_nonce").value_or("");
    out.mcp_wait_tool = doc.get_str("mcp_wait_tool").value_or("");
    out.mcp_preempt_count = static_cast<std::uint32_t>(doc.get_u64("mcp_preempt_count").value_or(0));
    out.last_mcp_yield_notice = doc.get_str("last_mcp_yield_notice").value_or("");
    out.growing_text = doc.get_str("growing_text").value_or("");
    if (const JsonValue* ta = doc.get("transcript"); ta && ta->as_array()) {
        for (const auto& item : *ta->as_array()) {
            const auto ks = item.get_str("kind").value_or("notice");
            SessionSnapshot::TranscriptItem ti;
            if (ks == "user") ti.kind = SessionSnapshot::TranscriptItem::Kind::UserPrompt;
            else if (ks == "ai") ti.kind = SessionSnapshot::TranscriptItem::Kind::AiText;
            else ti.kind = SessionSnapshot::TranscriptItem::Kind::Notice;
            ti.turn = item.get_u64("turn").value_or(0);
            ti.text = item.get_str("text").value_or("");
            out.transcript.push_back(std::move(ti));
        }
    }
    if (const JsonValue* qa = doc.get("queue"); qa && qa->as_array()) {
        for (const auto& item : *qa->as_array()) {
            if (const auto* qs = item.as_string()) out.queue.push_back(*qs);
        }
    }
    return Status::ok();
}

// Standalone structural-only fallback redactor used when no Vault TurnRedactorFactory is installed,
// so driver transcripts, prompts, and metadata never persist raw structural secrets silently.
class StructuralTurnRedactor final : public TurnStreamRedactor {
public:
    std::string feed(std::string_view chunk) override {
        buf_.append(chunk.data(), chunk.size());
        return drain(false);
    }
    std::string finish() override { return drain(true); }

private:
    static bool is_tok_char(unsigned char c) noexcept {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
               c == '_' || c == '-' || c == '.' || c == '+' || c == '/' || c == '=';
    }

    static bool ci_eq(std::string_view a, std::string_view b) noexcept {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            const char ca = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
            const char cb = (b[i] >= 'A' && b[i] <= 'Z') ? static_cast<char>(b[i] - 'A' + 'a') : b[i];
            if (ca != cb) return false;
        }
        return true;
    }

    static void scrub_structural(std::string& s) {
        // 1. PEM / PGP private key blocks
        std::size_t pos = 0;
        while ((pos = s.find("-----BEGIN ", pos)) != std::string::npos) {
            const std::size_t nl = s.find('\n', pos);
            const std::string_view hdr =
                (nl == std::string::npos) ? std::string_view(s).substr(pos) : std::string_view(s).substr(pos, nl - pos);
            if (hdr.find("PRIVATE KEY") != std::string_view::npos && hdr.find("-----", 11) != std::string_view::npos) {
                std::size_t end_pos = s.find("-----END ", pos + 11);
                if (end_pos != std::string::npos) {
                    const std::size_t end_dash = s.find("-----", end_pos + 9);
                    const std::size_t span_end = (end_dash != std::string::npos) ? (end_dash + 5) : s.size();
                    s.replace(pos, span_end - pos, "[REDACTED:PEM_KEY]");
                    pos += 18;
                    continue;
                }
                s.replace(pos, s.size() - pos, "[REDACTED:PEM_KEY]");
                break;
            }
            pos += 11;
        }
        // 2. Bearer tokens
        for (std::size_t i = 0; i + 7 < s.size(); ++i) {
            if (ci_eq(std::string_view(s).substr(i, 7), "bearer ")) {
                std::size_t tok_start = i + 7;
                while (tok_start < s.size() && s[tok_start] == ' ') ++tok_start;
                std::size_t tok_end = tok_start;
                while (tok_end < s.size() && is_tok_char(static_cast<unsigned char>(s[tok_end]))) ++tok_end;
                if (tok_end > tok_start + 5) {
                    s.replace(tok_start, tok_end - tok_start, "[REDACTED]");
                    i = tok_start + 10;
                }
            }
        }
        // 3. High-confidence API key / secret token prefixes
        static constexpr std::string_view kPrefixes[] = {
            "sk-ant-", "sk-proj-", "ghp_", "gho_", "ghu_", "ghs_", "github_pat_", "glpat-", "AKIA", "AGE-SECRET-KEY-",
        };
        for (std::string_view pfx : kPrefixes) {
            std::size_t p = 0;
            while ((p = s.find(pfx, p)) != std::string::npos) {
                std::size_t end = p + pfx.size();
                while (end < s.size() && is_tok_char(static_cast<unsigned char>(s[end]))) ++end;
                if (end >= p + pfx.size() + 6) {
                    s.replace(p, end - p, "[REDACTED:TOKEN]");
                    p += 16;
                } else {
                    p += pfx.size();
                }
            }
        }
    }

    static bool is_ws(char c) noexcept {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r';
    }

    static bool could_be_secret_word(std::string_view word) noexcept {
        if (word.empty()) return false;
        static constexpr std::string_view kMarkers[] = {
            "-----BEGIN", "bearer", "sk-ant-", "sk-proj-", "ghp_", "gho_", "ghu_", "ghs_",
            "github_pat_", "glpat-", "AKIA", "AGE-SECRET-KEY-",
        };
        for (std::string_view m : kMarkers) {
            const std::size_t n = std::min(word.size(), m.size());
            if (ci_eq(word.substr(0, n), m.substr(0, n))) return true;
        }
        return false;
    }

    std::string drain(bool final_flush) {
        if (buf_.empty()) return {};
        if (!final_flush) {
            // Hold while an incomplete PEM/PGP private key block is open.
            if (buf_.find("-----BEGIN ") != std::string::npos && buf_.find("-----END ") == std::string::npos &&
                buf_.size() < 65536) {
                return {};
            }
            // Hold trailing token ONLY if it could be a structural secret prefix or follows "Bearer ".
            std::size_t emit_len = buf_.size();
            std::size_t tail_start = emit_len;
            while (tail_start > 0 && !is_ws(buf_[tail_start - 1])) --tail_start;
            const std::string_view tail_word(buf_.data() + tail_start, emit_len - tail_start);
            bool hold_tail = could_be_secret_word(tail_word);
            // Check word before the whitespace preceding tail_word for "Bearer".
            std::size_t prev_end = tail_start;
            while (prev_end > 0 && is_ws(buf_[prev_end - 1])) --prev_end;
            std::size_t prev_start = prev_end;
            while (prev_start > 0 && !is_ws(buf_[prev_start - 1])) --prev_start;
            const bool after_bearer =
                (prev_end > prev_start) &&
                ci_eq(std::string_view(buf_.data() + prev_start, prev_end - prev_start), "bearer");
            if (after_bearer) {
                emit_len = prev_start;
            } else if (hold_tail) {
                emit_len = tail_start;
            }
            if (emit_len == 0) return {};
            std::string head = buf_.substr(0, emit_len);
            buf_.erase(0, emit_len);
            scrub_structural(head);
            return head;
        }
        std::string all = std::move(buf_);
        buf_.clear();
        scrub_structural(all);
        return all;
    }

    std::string buf_;
};

} // namespace

DriverSessionManager::~DriverSessionManager() {
    for (auto& kv : sessions_) flush_turn_redactor(kv.second);
}

void DriverSessionManager::set_turn_redactor_factory(TurnRedactorFactory factory) {
    for (auto& kv : sessions_) flush_turn_redactor(kv.second);
    redactor_factory_ = std::move(factory);
}

std::unique_ptr<TurnStreamRedactor> DriverSessionManager::make_turn_redactor() const {
    if (redactor_factory_) return redactor_factory_();
    return std::make_unique<StructuralTurnRedactor>();
}

std::string DriverSessionManager::scrub_text(std::string_view in) const {
    if (in.empty()) return {};
    auto r = make_turn_redactor();
    std::string out = r->feed(in);
    out += r->finish();
    return out;
}

void DriverSessionManager::flush_turn_redactor(Runtime& rt) {
    if (!rt.turn_redactor) return;
    std::string tail = rt.turn_redactor->finish();
    if (!tail.empty()) rt.snap.growing_text += tail;
    rt.turn_redactor.reset();
}

DriverSessionManager::DriverSessionManager(store::Store& store, ProcessHost& host, std::string server_guid,
                                           std::string server_home, DriverFaultToggles faults)
    : store_(store),
      host_(host),
      server_guid_(std::move(server_guid)),
      server_home_(std::move(server_home)),
      faults_(faults) {}

Status DriverSessionManager::open(store::Store& store, ProcessHost& host, std::string server_guid,
                                  std::string server_home, std::unique_ptr<DriverSessionManager>& out,
                                  DriverFaultToggles faults, std::uint64_t now_ms) {
    if (server_guid.empty()) return Status::refused("server_guid must not be empty");
    std::unique_ptr<DriverSessionManager> mgr(
        new DriverSessionManager(store, host, std::move(server_guid), std::move(server_home), faults));
    Status rs = mgr->recover_from_store(nullptr, now_ms);
    if (!rs.is_ok()) return rs;
    out = std::move(mgr);
    return Status::ok();
}

Status DriverSessionManager::open_for_swap(store::Store& store, ProcessHost& host, std::string server_guid,
                                           std::string server_home,
                                           const std::map<std::string, HandoverProcessState>& live_handovers,
                                           std::unique_ptr<DriverSessionManager>& out,
                                           DriverFaultToggles faults, std::uint64_t now_ms) {
    if (server_guid.empty()) return Status::refused("server_guid must not be empty");
    std::unique_ptr<DriverSessionManager> mgr(
        new DriverSessionManager(store, host, std::move(server_guid), std::move(server_home), faults));
    Status rs = mgr->recover_from_store(&live_handovers, now_ms);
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

void DriverSessionManager::configure_adapter_context(Runtime& rt) {
    if (!rt.adapter) return;
    rt.adapter->set_image_scope(
        CodexImageScope{rt.snap.config.project_dir, rt.snap.config.account_home, rt.snap.config.keep_out});
    rt.adapter->set_ignore_manage_subagents_kill(faults_.ignore_manage_subagents_kill);
    rt.adapter->set_unbounded_queue_steers(faults_.unbounded_queue_steers);
    AgentParentContext ctx;
    ctx.model = rt.snap.config.model;
    ctx.effort = rt.snap.config.effort;
    if (rt.snap.config.harness == Harness::Antigravity && !rt.snap.config.account_home.empty()) {
        ctx.brain_dir = rt.snap.config.account_home + "/.gemini/antigravity-cli/brain";
    }
    rt.adapter->set_agent_parent_context(std::move(ctx));
}

bool DriverSessionManager::apply_credits_book_if_idle(SessionSnapshot& s, std::uint64_t now_ms) {
    if (s.config.account.empty() || s.credits.out() ||
        account_has_fallback_credits(s.config.harness, s.config.account_has_fallback)) {
        return false;
    }
    if (s.open_turn != 0 || s.child_count != 0) return false;
    const std::uint64_t book_reset = CreditsBook::until(store_, s.config.account, now_ms / 1000ULL);
    if (book_reset == 0) return false;
    s.credits.limit_reported(book_reset, s.config.account);
    s.credits.exhausted();
    return true;
}

Status DriverSessionManager::recover_from_store(
    const std::map<std::string, HandoverProcessState>* live_handovers, std::uint64_t now_ms) {
    (void)updater_.load_from_store(store_);
    for (const auto& r : store_.list(std::string(kSessionKind))) {
        SessionSnapshot s;
        Status ds = deserialize_session(ByteSpan(r.value), s);
        if (!ds.is_ok()) return ds;

        std::unique_ptr<ProcessHandle> adopted_proc;
        if (live_handovers != nullptr) {
            auto hit = live_handovers->find(s.config.session_id);
            if (hit != live_handovers->end()) {
                if (host_.adopt(hit->second, adopted_proc).is_ok() && adopted_proc != nullptr) {
                    s.driver_alive = true;
                    s.durable_live = true;
                    s.driver_down = false;
                } else {
                    adopted_proc.reset();
                }
            }
        }

        bool mutated = false;
        // EndedWork / cut-turn recovery: an un-adopted driver started before crash with no observed exit MUST emit
        // an explicit RETURNED notice and never silently drop unconfirmed notices!
        if (!adopted_proc && (s.durable_live || s.open_turn != 0)) {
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
        if (apply_credits_book_if_idle(s, now_ms)) {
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
        rt.proc = std::move(adopted_proc);
        rt.adapter = std::make_unique<HarnessAdapter>(rt.snap.config.harness);
        configure_adapter_context(rt);
        sessions_.emplace(rt.snap.config.session_id, std::move(rt));
    }
    return Status::ok();
}

Status DriverSessionManager::detach_session_for_handover(const std::string& session_id, HandoverProcessState& out) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (!rt.proc || !rt.snap.driver_alive) return Status::refused("session driver is not running");
    Status ds = rt.proc->detach_for_handover(out);
    if (!ds.is_ok()) return ds;
    rt.proc.reset();
    return persist_session(rt.snap);
}

Status DriverSessionManager::reattach_held_driver(const std::string& session_id, const HandoverProcessState& state,
                                                    std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    std::unique_ptr<ProcessHandle> adopted;
    Status as = host_.adopt(state, adopted);
    if (!as.is_ok()) return as;
    rt.proc = std::move(adopted);
    rt.snap.driver_alive = true;
    rt.snap.durable_live = true;
    rt.snap.driver_down = false;
    (void)apply_credits_book_if_idle(rt.snap, now_ms);
    return persist_session(rt.snap);
}

std::int64_t DriverSessionManager::driver_pid(const std::string& session_id) const {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end() || !it->second.proc) return -1;
    return it->second.proc->pid();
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
        configure_adapter_context(rt);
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
    if (it->second.snap.config.harness != cfg.harness || !it->second.adapter) {
        it->second.adapter = std::make_unique<HarnessAdapter>(cfg.harness);
    }
    it->second.snap.config = cfg;
    configure_adapter_context(it->second);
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
    } else if (rt.snap.config.harness == Harness::Muse && !rt.snap.config.account_home.empty()) {
        Status ws = write_muse_room(rt.snap.config.account_home, rt.snap.config.include_project_tools);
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
    lopts.max_subagents = rt.snap.config.max_subagents;
    lopts.wall.admin = rt.snap.config.admin;
    lopts.wall.limited = rt.snap.config.limited;
    lopts.wall.cwd = rt.snap.config.project_dir;
    lopts.wall.memory_dir = rt.snap.config.memory_dir;
    lopts.wall.read_dirs = rt.snap.config.read_dirs;
    lopts.wall.keep_out = rt.snap.config.keep_out;
    lopts.wall.deny_write = rt.snap.config.deny_write;

    if (rt.snap.config.harness == Harness::Muse && !rt.snap.config.account_home.empty()) {
        Status mws = write_muse_room(rt.snap.config.account_home, rt.snap.config.include_project_tools);
        if (!mws.is_ok()) return mws;
        if (!rt.snap.vendor_session_id.empty()) {
            (void)settle_muse_session_subagents(rt.snap.config.account_home, rt.snap.vendor_session_id);
        }
    }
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
                                                std::uint64_t now_ms, std::uint64_t* turn_out,
                                                bool is_peer) {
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
    rt.snap.open_turn_is_peer = is_peer;
    rt.snap.open_turn_is_wake = is_wake;
    rt.snap.turn_errored = false;
    rt.snap.turn_answered = false;
    flush_turn_redactor(rt);
    rt.turn_redactor = make_turn_redactor();
    rt.snap.growing_continuing = false;
    rt.snap.pending_steers.clear();
    rt.snap.in_flight_steers.clear();
    rt.snap.delivered_steers.clear();
    rt.snap.refused_steers.clear();
    rt.snap.concurrent_steer_sent = false;
    rt.snap.mcp_wait_active = false;
    rt.snap.mcp_wait_nonce.clear();
    rt.snap.mcp_wait_tool.clear();
    const std::uint64_t p0_req_id = (rt.snap.config.harness == Harness::Mock) ? 0ULL : rt.next_req_id++;
    rt.adapter->set_ignore_manage_subagents_kill(faults_.ignore_manage_subagents_kill);
    rt.adapter->set_unbounded_queue_steers(faults_.unbounded_queue_steers);
    rt.adapter->begin_turn_context(p0_req_id, full_prompt, is_wake, is_peer, now_ms);
    if (!is_wake && !prompt.empty()) {
        rt.snap.transcript.push_back(
            SessionSnapshot::TranscriptItem{SessionSnapshot::TranscriptItem::Kind::UserPrompt, turn, scrub_text(prompt)});
    }
    if (is_wake) rt.snap.wake_pending = false;

    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) return ps;

    std::string line;
    if (rt.snap.config.harness == Harness::Mock) {
        line = proto::encode_server_message(proto::Send{turn, full_prompt, is_wake, false, is_peer});
    } else {
        line = rt.adapter->encode_turn_start(p0_req_id, turn, rt.snap.vendor_session_id,
                                             full_prompt, rt.snap.config.model, rt.snap.config.effort);
    }
    Status ws = rt.proc->write_line(line);
    if (!ws.is_ok()) return ws;

    if (turn_out) *turn_out = turn;
    return Status::ok();
}

Status DriverSessionManager::submit_prompt(const std::string& session_id, std::string prompt,
                                           std::uint64_t* turn_out, bool is_peer) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;

    if (rt.snap.open_turn != 0 && !faults_.allow_overlapping_turns) {
        rt.snap.queue.push_back(scrub_text(prompt));
        if (turn_out) *turn_out = 0;
        return persist_session(rt.snap);
    }
    return open_turn_internal(rt, std::move(prompt), false, 0, turn_out, is_peer);
}

Status DriverSessionManager::begin_mcp_wait(const std::string& session_id, std::string call_id,
                                            std::string tool_name) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    rt.snap.mcp_wait_active = true;
    rt.snap.mcp_wait_nonce = std::move(call_id);
    rt.snap.mcp_wait_tool = scrub_text(tool_name);
    rt.adapter->set_tools_used(true);
    return persist_session(rt.snap);
}

Status DriverSessionManager::finish_mcp_wait(const std::string& session_id, std::string_view call_id) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (call_id.empty() || rt.snap.mcp_wait_nonce == call_id) {
        rt.snap.mcp_wait_active = false;
        rt.snap.mcp_wait_nonce.clear();
        rt.snap.mcp_wait_tool.clear();
    }
    return persist_session(rt.snap);
}

void DriverSessionManager::sync_steer_tracking(Runtime& rt) {
    rt.snap.in_flight_steers.assign(rt.adapter->in_flight_steers().begin(), rt.adapter->in_flight_steers().end());
    rt.snap.delivered_steers = rt.adapter->delivered_steers();
    rt.snap.refused_steers.assign(rt.adapter->refused_steers().begin(), rt.adapter->refused_steers().end());
    rt.snap.concurrent_steer_sent = rt.adapter->concurrent_steer_sent();
}

Status DriverSessionManager::push_pending_steers(Runtime& rt, std::uint64_t now_ms) {
    if (rt.snap.open_turn == 0 || !rt.proc) return Status::ok();
    const bool mcp_busy = rt.snap.mcp_wait_active || rt.adapter->has_active_mcp_call();
    if (rt.adapter->queues_steers() && !faults_.unbounded_queue_steers && mcp_busy) {
        rt.adapter->set_has_pending_steers(!rt.snap.pending_steers.empty());
        sync_steer_tracking(rt);
        return Status::ok();
    }
    while (!rt.snap.pending_steers.empty() && rt.adapter->can_dispatch_queued_steer(now_ms)) {
        SessionSnapshot::PendingSteer ps = std::move(rt.snap.pending_steers.front());
        rt.snap.pending_steers.pop_front();
        rt.adapter->set_has_pending_steers(!rt.snap.pending_steers.empty());
        rt.adapter->on_steer_dispatched(ps.steer_id, ps.person);

        std::string line;
        if (rt.snap.config.harness == Harness::Mock) {
            line = proto::encode_server_message(
                proto::Steer{rt.snap.open_turn, ps.steer_id, ps.text, false, ps.person});
        } else {
            line = rt.adapter->encode_steer(rt.next_req_id++, rt.snap.open_turn, ps.steer_id,
                                            rt.snap.vendor_session_id, ps.text);
        }
        Status ws = rt.proc->write_line(line);
        if (!ws.is_ok()) return ws;
        if (rt.adapter->queues_steers() && !faults_.unbounded_queue_steers) {
            break; // Strictly one session/prompt steer at a time on Antigravity!
        }
    }
    rt.adapter->set_has_pending_steers(!rt.snap.pending_steers.empty());
    sync_steer_tracking(rt);
    return Status::ok();
}

Status DriverSessionManager::steer_open_turn(const std::string& session_id, std::string text, bool person,
                                             std::string* yield_notice_out, std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (rt.snap.open_turn == 0 || !rt.proc) {
        return Status::refused("no open turn to steer");
    }
    rt.snap.last_steer_sent_cancel = false;
    const bool mcp_busy = rt.snap.mcp_wait_active || rt.adapter->has_active_mcp_call();
    if (person && harness_queues(rt.snap.config.harness) && mcp_busy) {
        const std::string tool = !rt.snap.mcp_wait_tool.empty()
                                     ? rt.snap.mcp_wait_tool
                                     : (rt.adapter->has_active_mcp_call() ? rt.adapter->active_mcp_title() : "mcp");
        std::string notice = std::string("PREEMPTED: live user steer arrived") +
                             (rt.snap.open_turn_is_peer ? " during peer turn" : "") +
                             "; yielding blocked MCP tool wait (" + tool + ") without cancelling turn/subagents.";
        if (!rt.snap.mcp_wait_nonce.empty()) {
            const std::string bus_yield =
                proto::encode_server_message(proto::BusResult{rt.snap.mcp_wait_nonce, "", notice});
            Status bs = rt.proc->write_line(bus_yield);
            if (!bs.is_ok()) return bs;
        }
        rt.snap.mcp_wait_active = false;
        rt.snap.mcp_wait_nonce.clear();
        rt.snap.mcp_wait_tool.clear();
        rt.adapter->note_mcp_preempted();
        ++rt.snap.mcp_preempt_count;
        notice = scrub_text(notice);
        rt.snap.last_mcp_yield_notice = notice;
        if (yield_notice_out) *yield_notice_out = std::move(notice);

        if (faults_.send_cancel_on_person_preempt) {
            rt.snap.last_steer_sent_cancel = true;
            const std::string stop_line =
                rt.adapter->encode_stop(rt.next_req_id++, rt.snap.open_turn, rt.snap.vendor_session_id);
            (void)rt.proc->write_line(stop_line);
            rt.snap.child_count = 0;
            rt.snap.child_labels.clear();
            rt.snap.child_models.clear();
            rt.snap.child_efforts.clear();
        }
    }

    const std::uint64_t sid = rt.next_steer_id++;
    rt.snap.pending_steers.push_back(SessionSnapshot::PendingSteer{sid, std::move(text), person});
    rt.adapter->set_has_pending_steers(true);
    Status ds = push_pending_steers(rt, now_ms);
    if (!ds.is_ok()) return ds;
    return persist_session(rt.snap);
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

std::vector<std::string> DriverSessionManager::clear_account_credits(std::string_view account,
                                                                     std::uint64_t now_ms) {
    std::vector<std::string> woke;
    if (account.empty()) return woke;
    (void)CreditsBook::record_back(store_, std::string(account));
    std::vector<std::string> wake_ids;
    for (auto& [sid, sib] : sessions_) {
        if (sib.snap.config.account != account) continue;
        const bool was_held = sib.snap.credits.out() || sib.snap.credits.wait_until() != 0;
        if (was_held) {
            sib.snap.credits.answered();
            if (!sib.snap.sign_in_held) sib.snap.driver_down = false;
            (void)persist_session(sib.snap);
            if (sib.snap.wake_pending && sib.snap.open_turn == 0 && !sib.snap.driver_down && !sib.snap.sign_in_held) {
                wake_ids.push_back(sid);
            }
        }
    }
    for (const auto& sid : wake_ids) {
        if (send_automated_wake(sid, "Automated wake: account credits restored.", now_ms).is_ok()) {
            woke.push_back(sid);
        }
    }
    return woke;
}

void DriverSessionManager::mark_turn_answered(Runtime& rt, std::uint64_t now_ms, bool force) {
    if (!force && rt.snap.turn_answered && !rt.snap.credits.out() && rt.snap.credits.wait_until() == 0) {
        return;
    }
    rt.snap.turn_answered = true;
    rt.snap.credits.answered();
    if (!rt.snap.config.account.empty()) {
        (void)clear_account_credits(rt.snap.config.account, now_ms);
    }
}

void DriverSessionManager::seal_growing_internal(Runtime& rt, bool cut) {
    if (!cut) flush_turn_redactor(rt);
    const auto is_ascii_space = [](char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r';
    };
    if (!rt.snap.growing_continuing && !rt.snap.growing_text.empty() &&
        std::all_of(rt.snap.growing_text.begin(), rt.snap.growing_text.end(), is_ascii_space)) {
        rt.snap.growing_text.clear();
        std::vector<proto::DriverMessage> unused;
        (void)rt.adapter->seal_text_block(rt.snap.open_turn, unused);
        return;
    }
    if (!rt.snap.growing_text.empty()) {
        rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
            SessionSnapshot::TranscriptItem::Kind::AiText, rt.snap.open_turn, std::move(rt.snap.growing_text)});
        rt.snap.growing_text.clear();
        rt.snap.growing_continuing = cut;
    } else if (!cut) {
        rt.snap.growing_continuing = false;
    }
    std::vector<proto::DriverMessage> unused;
    (void)rt.adapter->seal_text_block(rt.snap.open_turn, unused);
}

Status DriverSessionManager::apply_driver_message(Runtime& rt, const proto::DriverMessage& msg,
                                                  std::uint64_t now_ms) {
    if (const auto* h = std::get_if<proto::Hello>(&msg)) {
        rt.snap.features = h->features;
        return Status::ok();
    }
    if (const auto* tx = std::get_if<proto::Text>(&msg)) {
        if (rt.snap.open_turn != 0 && !tx->delta.empty() && !rt.snap.turn_errored) {
            mark_turn_answered(rt, now_ms);
        }
        if (!rt.turn_redactor) rt.turn_redactor = make_turn_redactor();
        const std::string scrubbed = rt.turn_redactor->feed(tx->delta);
        if (!scrubbed.empty()) rt.snap.growing_text += scrubbed;
        return Status::ok();
    }
    if (std::get_if<proto::TextEnd>(&msg) != nullptr) {
        seal_growing_internal(rt);
        return Status::ok();
    }
    if (const auto* tl = std::get_if<proto::Tool>(&msg)) {
        if (rt.snap.open_turn != 0 && !rt.snap.turn_errored) {
            mark_turn_answered(rt, now_ms);
        }
        if (harness_queues(rt.snap.config.harness) &&
            (rt.adapter->has_active_mcp_call() || tl->name.rfind("mcp_", 0) == 0 ||
             tl->name.rfind("nexus_", 0) == 0)) {
            rt.snap.mcp_wait_active = true;
            rt.snap.mcp_wait_tool = scrub_text(tl->name);
        }
        return Status::ok();
    }
    if (const auto* bq = std::get_if<proto::BusQuery>(&msg)) {
        rt.adapter->set_tools_used(true);
        if (rt.snap.open_turn != 0) {
            rt.snap.mcp_wait_active = true;
            rt.snap.mcp_wait_nonce = bq->nonce;
            rt.snap.mcp_wait_tool = scrub_text("nexus_bus_status:" + bq->action);
        }
        return Status::ok();
    }
    if (const auto* bd = std::get_if<proto::BusSend>(&msg)) {
        rt.adapter->set_tools_used(true);
        if (rt.snap.open_turn != 0) {
            rt.snap.mcp_wait_active = true;
            rt.snap.mcp_wait_nonce = bd->nonce;
            rt.snap.mcp_wait_tool = "nexus_bus_send";
        }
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
        rt.snap.child_models = ca->models;
        rt.snap.child_efforts = ca->efforts;
        if (rt.snap.open_turn != 0 && ca->count > 0 && !rt.snap.turn_errored) {
            mark_turn_answered(rt, now_ms);
        }
        if (ca->wake_required && prev_count > 0 && ca->count == 0 && rt.snap.open_turn == 0) {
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
        if (q->has_fallback_credits) {
            rt.snap.config.account_has_fallback = true;
        }
        const bool avail_verdict = (q->used_percent < 100) ||
                                   account_has_fallback_credits(rt.snap.config.harness,
                                                                rt.snap.config.account_has_fallback);
        if (avail_verdict) {
            if (!rt.snap.config.account.empty()) {
                (void)clear_account_credits(rt.snap.config.account, now_ms);
            } else if (rt.snap.credits.out()) {
                rt.snap.credits.answered();
                if (!rt.snap.sign_in_held) rt.snap.driver_down = false;
            }
        }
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
        rt.snap.turn_errored = true;
        rt.snap.turn_answered = false;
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
        seal_growing_internal(rt, false);
        rt.adapter->set_turn_active(false);
        rt.snap.open_turn = 0;
        rt.snap.open_turn_is_peer = false;
        rt.snap.open_turn_is_wake = false;
        rt.snap.turn_errored = false;
        rt.snap.turn_answered = false;
        rt.snap.growing_continuing = false;
        rt.snap.pending_steers.clear();
        rt.snap.in_flight_steers.clear();
        rt.snap.mcp_wait_active = false;
        rt.snap.mcp_wait_nonce.clear();
        rt.snap.mcp_wait_tool.clear();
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
        seal_growing_internal(rt, false);
        sync_steer_tracking(rt);
        rt.adapter->set_turn_active(false);
        rt.snap.open_turn = 0;
        rt.snap.open_turn_is_peer = false;
        rt.snap.open_turn_is_wake = false;
        rt.snap.turn_errored = false;
        rt.snap.turn_answered = false;
        rt.snap.growing_continuing = false;
        rt.snap.pending_steers.clear();
        rt.snap.in_flight_steers.clear();
        rt.snap.mcp_wait_active = false;
        rt.snap.mcp_wait_nonce.clear();
        rt.snap.mcp_wait_tool.clear();
        if (dn->outcome == proto::Outcome::Ok && !rt.snap.turn_errored) {
            mark_turn_answered(rt, now_ms, true);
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
        Status fs = rt.adapter->feed_vendor_line(ln, rt.snap.open_turn, evs, now_ms);
        if (!fs.is_ok()) return fs;
        for (const auto& ev : evs) {
            Status as = apply_driver_message(rt, ev, now_ms);
            if (!as.is_ok()) return as;
        }
        if (rt.snap.open_turn != 0) {
            Status ps = push_pending_steers(rt, now_ms);
            if (!ps.is_ok()) return ps;
        }
    }
    if (rt.snap.open_turn != 0) {
        rt.adapter->advance_clock(now_ms);
        Status ps = push_pending_steers(rt, now_ms);
        if (!ps.is_ok()) return ps;
    } else {
        sync_steer_tracking(rt);
    }

    const ProcessExit ex = rt.proc->poll_exit();
    if (ex.exited || eof) {
        const bool had_open = (rt.snap.open_turn != 0);
        const bool had_children = (rt.snap.child_count > 0);
        rt.proc.reset();
        reset_dead_driver(rt);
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

void DriverSessionManager::reset_dead_driver(Runtime& rt) {
    seal_growing_internal(rt, false);
    rt.snap.driver_alive = false;
    rt.snap.durable_live = false;
    rt.snap.open_turn = 0;
    rt.snap.open_turn_is_peer = false;
    rt.snap.open_turn_is_wake = false;
    rt.snap.growing_continuing = false;
    rt.snap.pending_steers.clear();
    rt.snap.in_flight_steers.clear();
    rt.snap.mcp_wait_active = false;
    rt.snap.mcp_wait_nonce.clear();
    rt.snap.mcp_wait_tool.clear();
    rt.snap.child_count = 0;
    rt.snap.child_labels.clear();
    rt.snap.child_models.clear();
    rt.snap.child_efforts.clear();
    rt.adapter = std::make_unique<HarnessAdapter>(rt.snap.config.harness);
    configure_adapter_context(rt);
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
    reset_dead_driver(rt);
    rt.snap.driver_down = true;
    rt.snap.return_carried = false;
    if (had_work && !faults_.drop_turn_return_on_crash) {
        if (had_open || rt.snap.return_owed == 0) ++rt.snap.return_owed;
        rt.snap.last_return_notice = scrub_text("RETURNED: " + reason + ".");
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

Status DriverSessionManager::apply_antigravity_quota_json(const std::string& session_id,
                                                            std::string_view quota_json, std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    std::vector<proto::Quota> rows;
    Status ps = parse_antigravity_quota_json(quota_json, now_ms, rows);
    if (!ps.is_ok()) return ps;
    for (const auto& q : rows) {
        Status as = apply_driver_message(it->second, q, now_ms);
        if (!as.is_ok()) return as;
    }
    return persist_session(it->second.snap);
}

std::string DriverSessionManager::usage_report(const std::string& session_id) const {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return "**Usage**\nNo subscription bound";
    const auto& s = it->second.snap;
    const bool active = !s.config.account.empty() || !s.config.account_home.empty() || s.meter.has_value();
    return format_usage_report(s.config.harness, s.meter, s.config.account_has_fallback, active);
}

Status DriverSessionManager::seal_growing_text(const std::string& session_id) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    seal_growing_internal(it->second, it->second.snap.open_turn != 0);
    return persist_session(it->second.snap);
}

Status DriverSessionManager::append_mid_turn_notice(const std::string& session_id, std::string notice_text) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    if (!faults_.allow_unsealed_notice_order) {
        // R243 invariant: always seal any non-empty streaming `growing` block BEFORE appending notice!
        seal_growing_internal(rt, rt.snap.open_turn != 0);
    }
    rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
        SessionSnapshot::TranscriptItem::Kind::Notice, rt.snap.open_turn, scrub_text(notice_text)});
    return persist_session(rt.snap);
}

Status DriverSessionManager::submit_user_command(const std::string& session_id, std::string command_text,
                                                 std::string* notice_out) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    std::string notice;
    if (command_text == "/usage" || command_text.rfind("/usage ", 0) == 0) {
        notice = usage_report(session_id);
    } else if (command_text == "/model" || command_text.rfind("/model ", 0) == 0) {
        if (command_text.size() > 7) {
            rt.snap.config.model = scrub_text(command_text.substr(7));
            if (rt.adapter) rt.adapter->set_parent_model_effort(rt.snap.config.model, rt.snap.config.effort);
            notice = "Model set to `" + rt.snap.config.model + "`";
        } else {
            notice = "**Models**\n- `" +
                     (rt.snap.config.model.empty() ? std::string("default") : rt.snap.config.model) +
                     "` **(current)**";
        }
    } else if (command_text == "/info" || command_text.rfind("/info ", 0) == 0) {
        notice = "**Session info**\n- **AI:** " + rt.snap.config.ai_name + "\n- **Harness:** " +
                 std::string(harness_name(rt.snap.config.harness));
    } else {
        notice = "Executed `" + command_text + "`";
    }
    notice = scrub_text(notice);
    Status as = append_mid_turn_notice(session_id, notice);
    if (!as.is_ok()) return as;
    if (notice_out) *notice_out = std::move(notice);
    return Status::ok();
}

Status DriverSessionManager::feed_raw_chunk(const std::string& session_id, proto::LineReader& reader,
                                            std::string_view chunk, std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    std::vector<proto::DriverMessage> evs;
    evs.reserve(4);
    return reader.scan(chunk, [&](std::string_view line) {
        evs.clear();
        Status fs = rt.adapter->feed_vendor_line(line, rt.snap.open_turn, evs, now_ms);
        if (!fs.is_ok()) return fs;
        for (const auto& ev : evs) {
            Status as = apply_driver_message(rt, ev, now_ms);
            if (!as.is_ok()) return as;
        }
        if (rt.snap.open_turn != 0) {
            Status ps = push_pending_steers(rt, now_ms);
            if (!ps.is_ok()) return ps;
        }
        return Status::ok();
    });
}

Status DriverSessionManager::apply_catalog(const std::string& session_id, const HarnessCatalog& cat) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    if (it->second.adapter) it->second.adapter->apply_catalog_for_agents(cat);
    return Status::ok();
}

SessionActivity DriverSessionManager::session_activity(const std::string& session_id, std::uint64_t now_ms) const {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return SessionActivity::Down;
    const SessionSnapshot& s = it->second.snap;
    if (s.child_count > 0) return SessionActivity::Working;
    if (s.open_turn != 0) return SessionActivity::Busy;
    const bool fallback = account_has_fallback_credits(s.config.harness, s.config.account_has_fallback);
    const bool credits_out = s.credits.out() && !fallback;
    // v1.0.44 (453d6804): passive wakes held behind Out of credits MUST NOT report Busy!
    if (!credits_out && !s.driver_down && !s.sign_in_held && !s.turn_errored) {
        if ((s.wake_pending || !s.queue.empty()) &&
            s.credits.can_auto_send(now_ms, s.config.harness, s.config.account_has_fallback)) {
            return SessionActivity::Busy;
        }
    }
    if (s.driver_down || s.sign_in_held || s.turn_errored || credits_out) return SessionActivity::Down;
    return SessionActivity::Idle;
}

SessionActivity DriverSessionManager::shown_activity(const std::string& session_id, std::uint64_t now_ms) const {
    const SessionActivity a = session_activity(session_id, now_ms);
    auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return a;
    const SessionSnapshot& s = it->second.snap;
    if (!s.credits.out() || account_has_fallback_credits(s.config.harness, s.config.account_has_fallback)) {
        return a;
    }
    const bool broken = s.sign_in_held || s.turn_errored || s.return_owed > 0;
    return (a == SessionActivity::Down && !broken) ? SessionActivity::Idle : a;
}

bool DriverSessionManager::all_turns_quiet(Harness harness) const {
    for (const auto& [_, rt] : sessions_) {
        if (rt.snap.config.harness == harness && rt.snap.open_turn != 0) return false;
    }
    return true;
}

} // namespace nexus::app::drivers
