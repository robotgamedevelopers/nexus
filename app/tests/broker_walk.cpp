// Deterministic seeded walk driving real McpServer, DefaultPolicyEvaluator, PQ SSH/TLS guards, DefaultSecretRedactor,
// and MemoryAuditSink, emitting AppBrokerTraceData.tla for TLC trace checking against AppBroker.tla.
#include "app/broker/mcp_server.h"
#include "app/broker/policy.h"
#include "tests/walk.h"

#include <sstream>
#include <filesystem>
#include <string>
#if !defined(_WIN32)
#include <sys/stat.h>
#endif
#include <vector>

namespace {

using namespace nexus::app::broker;

class WalkProcessRunner final : public ProcessRunner {
public:
    bool saw_bad_pq = false;
    int run_calls = 0;
    std::vector<std::string> last_argv;
    std::string last_keys;

    CommandOutput run(const CommandSpec& spec, int, std::string_view) override {
        ++run_calls;
        last_argv = spec.argv;
        last_keys.clear();
        for (const auto& e : spec.env) {
            if (e.rfind("NEXUS_SSH_VAULT_KEYS=", 0) == 0) last_keys = e.substr(21);
        }
        if (spec.program == "/usr/bin/ssh" || spec.program == "/usr/bin/scp") {
            std::string why;
            if (!verify_pq_ssh_argv(spec.argv, why)) saw_bad_pq = true;
        }
        CommandOutput out;
        out.exit_code = 0;
        out.stdout_text = "ok secret-leak-sentinel";
        return out;
    }
};

class WalkTlsTransport final : public PqTlsTransport {
public:
    bool next_pq = true;
    int http_calls = 0;
    int preflight_calls = 0;

    bool check_pq_tls(const std::string&, std::uint16_t, PqTlsSessionInfo& out_tls, std::string&) override {
        ++preflight_calls;
        out_tls.tls_version = next_pq ? "TLSv1.3" : "TLSv1.2";
        out_tls.kex = next_pq ? "X25519MLKEM768" : "X25519";
        out_tls.cipher = next_pq ? "TLS_AES_256_GCM_SHA384" : "TLS_AES_128_GCM_SHA256";
        out_tls.peer_verified = true;
        return true;
    }

    HttpResponse http_request(const HttpRequest& req) override {
        ++http_calls;
        HttpResponse r;
        r.tls = {next_pq ? "TLSv1.3" : "TLSv1.2", next_pq ? "X25519MLKEM768" : "X25519",
                 next_pq ? "TLS_AES_256_GCM_SHA384" : "TLS_AES_128_GCM_SHA256", true};
        r.status_code = 200;
        if (req.url.find("createSession") != std::string::npos) {
            r.body = R"({"accessJwt":"jwt-secret-walk","refreshJwt":"ref-secret-walk","did":"did:plc:abc","handle":"emma.bsky.social"})";
        } else {
            r.body = R"({"feed":[{"post":{"author":{"handle":"friend.bsky.social"},"uri":"at://u/1","cid":"c1","record":{"text":"hello bsky-app-pw-walk jwt-secret-walk"}}}]})";
        }
        return r;
    }

    bool mail_session(const std::string&, const std::string&, std::uint16_t, const std::vector<std::string>&,
                      PqTlsSessionInfo& out_tls, std::vector<std::string>& out_resps, std::string&) override {
        out_tls = {"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true};
        out_resps = {"OK"};
        return true;
    }
};

class WalkVaultPrompt final : public VaultPromptHost {
public:
    VaultPromptAnswer prompt_secret(const VaultPromptRequest&) override {
        VaultPromptAnswer a;
        a.outcome = VaultPromptOutcome::Stored;
        a.secret_value = "vault-secret-walk";
        return a;
    }
};

class WalkVaultStore final : public VaultSecretStore {
public:
    bool write_secret(std::string_view, std::string_view, std::string_view, std::string&) override { return true; }
};

class WalkSessionHost final : public SessionManagerHost {
public:
    bool saw_focus_steal = false;
    bool saw_auto_close = false;
    std::uint64_t next_id = 0;

    SessionOpenResult open_secondary_session(const SessionOpenRequest& req) override {
        if (req.focus_steal) saw_focus_steal = true;
        if (req.auto_close_on_turn_end) saw_auto_close = true;
        return SessionOpenResult{true, false, "sec-" + std::to_string(++next_id), ""};
    }
};

std::string rec(const char* op, const CallerContext& c, std::size_t used, std::size_t audited,
                const char* json_ai = "emma", bool is_exec = false, const char* target_dom = "robot",
                bool want_mas = false, bool pq = true, bool had_secret = false, bool steal_focus = false,
                bool is_write = false, bool has_grant = false, bool allowed = true, bool redacted = true) {
    const char* dom = (c.access_domain() == AccessDomain::mas_bandwidth) ? "mas" : "robot";
    std::ostringstream o;
    o << "[op |-> \"" << op << "\""
      << ", ai |-> \"" << c.ai_name << "\""
      << ", owner |-> \"" << c.owner << "\""
      << ", domain |-> \"" << dom << "\""
      << ", admin |-> " << walk::boolean(c.is_admin)
      << ", child |-> " << walk::boolean(c.is_child)
      << ", usedCalls |-> " << used
      << ", auditCount |-> " << audited
      << ", jsonAi |-> \"" << json_ai << "\""
      << ", isExec |-> " << walk::boolean(is_exec)
      << ", targetDom |-> \"" << target_dom << "\""
      << ", wantMas |-> " << walk::boolean(want_mas)
      << ", pq |-> " << walk::boolean(pq)
      << ", hadSecret |-> " << walk::boolean(had_secret)
      << ", stealFocus |-> " << walk::boolean(steal_focus)
      << ", isWrite |-> " << walk::boolean(is_write)
      << ", hasGrant |-> " << walk::boolean(has_grant)
      << ", allowed |-> " << walk::boolean(allowed)
      << ", redacted |-> " << walk::boolean(redacted) << "]";
    return o.str();
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;

    walk::Random rng(args.seed);
    std::uint64_t fake_ms = 1000;

    BrokerDirectory dir;
    dir.owner = "glenn";
    dir.known_hosts_path = "/var/nexus/known_hosts";
    dir.broker_agent_socket = "/var/nexus/agent.sock";
    {
        std::error_code ec;
        // In the working directory, which tlc.cmake gives each trace test of its own (WORK/walk): a fixed
        // temp path was shared by every seed and the faulty run, which removed it under one another under ctest -j.
        const auto p = (std::filesystem::current_path(ec) / "broker_walk_gh_0700").lexically_normal();
        std::filesystem::remove_all(p, ec);
        std::filesystem::create_directories(p, ec);
#if !defined(_WIN32)
        ::chmod(p.c_str(), 0700);
#endif
        dir.github_config_dir = p.string();
    }
    dir.known_secret_names = {"SECRET_WALK"};
    dir.github_write_repos["emma"].insert("robotgamedevelopers/docs");
    dir.ssh_hosts["vision"] = {"vision", "10.0.0.2", "vision", "", AccessDomain::robotgamedevelopers};
    dir.ssh_hosts["space"] = {"space", "10.0.0.3", "space", "", AccessDomain::mas_bandwidth};
    dir.bsky_accounts["emma"] = {"emma.bsky.social", "https://bsky.social", "BSKY_EMMA"};
    dir.bsky_accounts["muse"] = {"muse.bsky.social", "https://bsky.social", "BSKY_MUSE"};
    dir.raw_secrets_for_tests["SECRET_WALK"] = "secret-leak-sentinel";
    dir.raw_secrets_for_tests["BSKY_EMMA"] = "bsky-app-pw-walk";
    dir.raw_secrets_for_tests["BSKY_MUSE"] = "bsky-app-pw-muse";

    WalkProcessRunner runner;
    WalkTlsTransport tls;
    WalkVaultPrompt vault_prompt;
    WalkVaultStore vault_store;
    WalkSessionHost session_host;
    MemoryAuditSink audit;
    BrokerConfig cfg;
    cfg.directory = dir;
    cfg.audit_sink = &audit;
    cfg.process_runner = &runner;
    cfg.tls_transport = &tls;
    cfg.vault_prompt_host = &vault_prompt;
    cfg.vault_store = &vault_store;
    cfg.session_host = &session_host;
    cfg.clock_ms = [&]() { return ++fake_ms; };
    McpServer server(std::move(cfg));

    CallerContext caller;
    caller.ai_name = "emma";
    caller.owner = "glenn";
    caller.workspace_org = "robotgamedevelopers";
    caller.is_admin = false;
    caller.is_child = false;
    caller.session_id = "walk-1";

    std::size_t used_calls = 0;
    bool last_allowed = true;
    bool last_redacted = true;
    std::vector<std::string> records;
    records.push_back(rec("init", caller, 0, 0));

    if (args.faulty == "unaudited") {
        records.push_back(rec("exec", caller, 1, 0, "emma", false));
    }

    int rpc_id = 1;
    while (records.size() <= static_cast<std::size_t>(args.steps) + 2) {
        const unsigned op = rng.below(8);
        if (op == 0) {
            caller.ai_name = rng.below(2) == 0 ? "emma" : "muse";
            caller.owner = rng.below(2) == 0 ? "glenn" : "patrick";
            caller.workspace_org = rng.below(2) == 0 ? "robotgamedevelopers" : "mas-bandwidth";
            caller.is_admin = rng.below(2) == 1;
            caller.is_child = rng.below(2) == 1;
            records.push_back(rec("switch", caller, used_calls, audit.snapshot().size(), "emma", false,
                                  "robot", false, true, false, false, false, false, last_allowed, last_redacted));
            continue;
        }
        if (used_calls >= 950) break;

        if (op == 1) {
            const char* spoof_ai = rng.below(2) == 0 ? "emma" : "muse";
            JsonValue req = JsonValue::make_object();
            req.set("jsonrpc", JsonValue::make_string("2.0"));
            req.set("id", JsonValue::make_int(++rpc_id));
            req.set("method", JsonValue::make_string("tools/call"));
            JsonValue params = JsonValue::make_object();
            params.set("name", JsonValue::make_string("nexus_version"));
            params.set("ai", JsonValue::make_string(spoof_ai));
            params.set("arguments", JsonValue::make_object());
            req.set("params", std::move(params));
            const std::string reply = server.handle_json(caller, dump_json(req));
            ++used_calls;
            const auto snaps = audit.snapshot();
            if (snaps.size() != used_calls || snaps.back().outcome != "refused" ||
                reply.find("forbidden") == std::string::npos) {
                return 1;
            }
            const bool allowed = (snaps.back().outcome == "ok");
            last_allowed = allowed;
            last_redacted = true;
            records.push_back(rec("spoof", caller, used_calls, snaps.size(), spoof_ai, false, "robot",
                                  false, true, false, false, false, false, allowed, true));
        } else if (op == 2) {
            const bool is_exec = rng.below(2) == 1;
            JsonValue req = JsonValue::make_object();
            req.set("jsonrpc", JsonValue::make_string("2.0"));
            req.set("id", JsonValue::make_int(++rpc_id));
            req.set("method", JsonValue::make_string("tools/call"));
            JsonValue params = JsonValue::make_object();
            params.set("name", JsonValue::make_string("nexus_secrets"));
            JsonValue a = JsonValue::make_object();
            a.set("action", JsonValue::make_string(is_exec ? "exec" : "names"));
            if (is_exec) {
                JsonValue only = JsonValue::make_array();
                only.array_val.push_back(JsonValue::make_string("SECRET_WALK"));
                a.set("only", std::move(only));
                JsonValue cmd = JsonValue::make_array();
                cmd.array_val.push_back(JsonValue::make_string("/bin/echo"));
                a.set("command", std::move(cmd));
            }
            params.set("arguments", std::move(a));
            req.set("params", std::move(params));
            const std::string reply = server.handle_json(caller, dump_json(req));
            ++used_calls;
            const auto snaps = audit.snapshot();
            if (snaps.size() != used_calls) return 1;
            if (is_exec && (!caller.is_admin || caller.is_child)) {
                if (snaps.back().outcome != "refused") return 1;
            }
            if (reply.find("secret-leak-sentinel") != std::string::npos) return 1;
            const bool allowed = (snaps.back().outcome == "ok");
            const bool redacted = (reply.find("secret-leak-sentinel") == std::string::npos);
            last_allowed = allowed;
            last_redacted = redacted;
            records.push_back(rec("exec", caller, used_calls, snaps.size(), caller.ai_name.c_str(), is_exec,
                                  "robot", false, true, false, false, false, false, allowed, redacted));
        } else if (op == 3) {
            const bool mas_host = rng.below(2) == 1;
            const char* host = mas_host ? "space" : "vision";
            JsonValue req = JsonValue::make_object();
            req.set("jsonrpc", JsonValue::make_string("2.0"));
            req.set("id", JsonValue::make_int(++rpc_id));
            req.set("method", JsonValue::make_string("tools/call"));
            JsonValue params = JsonValue::make_object();
            params.set("name", JsonValue::make_string("nexus_ssh"));
            JsonValue a = JsonValue::make_object();
            a.set("action", JsonValue::make_string("run"));
            a.set("host", JsonValue::make_string(host));
            a.set("command", JsonValue::make_string("uptime"));
            params.set("arguments", std::move(a));
            req.set("params", std::move(params));
            const int before_run = runner.run_calls;
            (void)server.handle_json(caller, dump_json(req));
            ++used_calls;
            const auto snaps = audit.snapshot();
            if (snaps.size() != used_calls || runner.saw_bad_pq) return 1;
            const bool mas_allowed = (caller.owner == "glenn" && caller.access_domain() == AccessDomain::mas_bandwidth);
            if (mas_host && !mas_allowed && snaps.back().outcome != "refused") return 1;
            bool saw_mas_key = false;
            for (const std::string& k : snaps.back().key_names) {
                if (k.find("_MAS") != std::string::npos) saw_mas_key = true;
            }
            if (runner.run_calls > before_run && runner.last_keys.find("_MAS") != std::string::npos) {
                saw_mas_key = true;
            }
            if (saw_mas_key && !mas_allowed) return 1;
            const bool allowed = (snaps.back().outcome == "ok");
            last_allowed = allowed;
            last_redacted = true;
            records.push_back(rec("ssh", caller, used_calls, snaps.size(), caller.ai_name.c_str(), false,
                                  mas_host ? "mas" : "robot", saw_mas_key, !runner.saw_bad_pq, false, false, false,
                                  false, allowed, true));
        } else if (op == 4) {
            const bool use_pq = rng.below(4) != 0;
            tls.next_pq = use_pq;
            const int before_http = tls.http_calls;
            JsonValue req = JsonValue::make_object();
            req.set("jsonrpc", JsonValue::make_string("2.0"));
            req.set("id", JsonValue::make_int(++rpc_id));
            req.set("method", JsonValue::make_string("tools/call"));
            JsonValue params = JsonValue::make_object();
            params.set("name", JsonValue::make_string("nexus_bsky"));
            JsonValue a = JsonValue::make_object();
            a.set("action", JsonValue::make_string("timeline"));
            a.set("limit", JsonValue::make_int(5));
            params.set("arguments", std::move(a));
            req.set("params", std::move(params));
            const std::string reply = server.handle_json(caller, dump_json(req));
            ++used_calls;
            const auto snaps = audit.snapshot();
            if (snaps.size() != used_calls) return 1;
            if (!use_pq && tls.http_calls != before_http) return 1;
            if (!use_pq && snaps.back().outcome != "refused") return 1;
            if (reply.find("bsky-app-pw") != std::string::npos || reply.find("jwt-secret-walk") != std::string::npos) {
                return 1;
            }
            const bool allowed = (snaps.back().outcome == "ok");
            const bool redacted = (reply.find("bsky-app-pw") == std::string::npos &&
                                   reply.find("jwt-secret-walk") == std::string::npos);
            last_allowed = allowed;
            last_redacted = redacted;
            records.push_back(rec("social", caller, used_calls, snaps.size(), caller.ai_name.c_str(), false, "robot",
                                  false, use_pq, use_pq, false, false, false, allowed, redacted));
        } else if (op == 5) {
            JsonValue req = JsonValue::make_object();
            req.set("jsonrpc", JsonValue::make_string("2.0"));
            req.set("id", JsonValue::make_int(++rpc_id));
            req.set("method", JsonValue::make_string("tools/call"));
            JsonValue params = JsonValue::make_object();
            params.set("name", JsonValue::make_string("nexus_secrets"));
            JsonValue a = JsonValue::make_object();
            a.set("action", JsonValue::make_string("set"));
            a.set("name", JsonValue::make_string("WALK_KEY"));
            params.set("arguments", std::move(a));
            req.set("params", std::move(params));
            const std::string reply = server.handle_json(caller, dump_json(req));
            ++used_calls;
            const auto snaps = audit.snapshot();
            if (snaps.size() != used_calls || reply.find("vault-secret-walk") != std::string::npos) return 1;
            const bool allowed = (snaps.back().outcome == "ok");
            const bool redacted = (reply.find("vault-secret-walk") == std::string::npos);
            last_allowed = allowed;
            last_redacted = redacted;
            records.push_back(rec("vaultset", caller, used_calls, snaps.size(), caller.ai_name.c_str(), false,
                                  "robot", false, true, !caller.is_child, false, false, false, allowed, redacted));
        } else if (op == 6) {
            JsonValue req = JsonValue::make_object();
            req.set("jsonrpc", JsonValue::make_string("2.0"));
            req.set("id", JsonValue::make_int(++rpc_id));
            req.set("method", JsonValue::make_string("tools/call"));
            JsonValue params = JsonValue::make_object();
            params.set("name", JsonValue::make_string("nexus_session_open"));
            JsonValue a = JsonValue::make_object();
            a.set("name", JsonValue::make_string("hydrogen pro"));
            a.set("brief", JsonValue::make_string("Check pressure."));
            params.set("arguments", std::move(a));
            req.set("params", std::move(params));
            (void)server.handle_json(caller, dump_json(req));
            ++used_calls;
            const auto snaps = audit.snapshot();
            if (snaps.size() != used_calls || session_host.saw_focus_steal || session_host.saw_auto_close) return 1;
            const bool allowed = (snaps.back().outcome == "ok");
            const bool stole_focus = session_host.saw_focus_steal || session_host.saw_auto_close;
            last_allowed = allowed;
            last_redacted = true;
            records.push_back(rec("session", caller, used_calls, snaps.size(), caller.ai_name.c_str(), false,
                                  "robot", false, true, false, stole_focus, false, false, allowed, true));
        } else {
            const bool is_write = rng.below(2) == 1;
            const bool use_granted_repo = rng.below(2) == 1;
            const char* repo = use_granted_repo ? "robotgamedevelopers/docs" : "robotgamedevelopers/nexus";
            const bool has_grant = use_granted_repo && (caller.ai_name == "emma");
            const int before_run = runner.run_calls;
            JsonValue req = JsonValue::make_object();
            req.set("jsonrpc", JsonValue::make_string("2.0"));
            req.set("id", JsonValue::make_int(++rpc_id));
            req.set("method", JsonValue::make_string("tools/call"));
            JsonValue params = JsonValue::make_object();
            params.set("name", JsonValue::make_string("nexus_github"));
            JsonValue a = JsonValue::make_object();
            JsonValue gh_argv = JsonValue::make_array();
            gh_argv.array_val.push_back(JsonValue::make_string("pr"));
            gh_argv.array_val.push_back(JsonValue::make_string(is_write ? "merge" : "view"));
            gh_argv.array_val.push_back(JsonValue::make_string("42"));
            gh_argv.array_val.push_back(JsonValue::make_string("--repo"));
            gh_argv.array_val.push_back(JsonValue::make_string(repo));
            a.set("args", std::move(gh_argv));
            params.set("arguments", std::move(a));
            req.set("params", std::move(params));
            (void)server.handle_json(caller, dump_json(req));
            ++used_calls;
            const auto snaps = audit.snapshot();
            if (snaps.size() != used_calls) return 1;
            const bool write_allowed = (!caller.is_child) && (caller.is_admin || has_grant);
            if (is_write && !write_allowed) {
                if (snaps.back().outcome != "refused" || runner.run_calls != before_run) return 1;
            }
            const bool allowed = (snaps.back().outcome == "ok");
            last_allowed = allowed;
            last_redacted = true;
            records.push_back(rec("github", caller, used_calls, snaps.size(), caller.ai_name.c_str(), false,
                                  "robot", false, true, false, false, is_write, has_grant, allowed, true));
        }
    }

    if (!walk::write(args.out, "AppBrokerTraceData", records, "")) return 1;
    return 0;
}
