// Row 1.19 (v1 b74f35a7e, b5f7bab6c, 1f4d53edf): the fleet machines with no shell login for an AI other than the admin,
// ported from v1.0.80's drivers/rpc/test_pq_login.py (test_hosts_without_an_ai_shell_are_refused_and_darwin_is_not_the_old_key,
// test_hetzner_1_takes_the_ai_s_own_login, test_the_policy_module_names_the_same_hosts) and asked through the broker's
// own nexus_ssh, with a recording runner: no process, no socket, no clock.
#include "app/broker/ai_login.h"
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/policy.h"
#include "tests/check.h"

#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

using namespace nexus::app::broker;

namespace {

class RecordingProcessRunner final : public ProcessRunner {
public:
    std::vector<CommandSpec> specs;
    CommandOutput next_output;
    CommandOutput run(const CommandSpec& spec, int, std::string_view) override {
        specs.push_back(spec);
        return next_output;
    }
};

std::string answer(McpServer& srv, const CallerContext& caller, int id, const std::string& args, bool& is_error) {
    const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                            ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_ssh\",\"arguments\":" + args + "}}";
    JsonValue doc;
    std::string why;
    is_error = false;
    if (!parse_json(srv.handle_json(caller, rpc), doc, why)) return "";
    const JsonValue* res = doc.find("result");
    if (res == nullptr) return "";
    res->get_bool("isError", is_error);
    const JsonValue* content = res->find("content");
    if (content == nullptr || !content->is_array() || content->array_val.empty()) return "";
    std::string text;
    content->array_val[0].get_string("text", text);
    return text;
}

// v1's lists, word for word (test_the_policy_module_names_the_same_hosts).
void test_lists_are_v1s() {
    std::printf("  [ai_login] test_lists_are_v1s\n");
    const std::set<std::string_view> never(kAiLoginsNever.begin(), kAiLoginsNever.end());
    const std::set<std::string_view> admin_only(kAiLoginsAdminOnly.begin(), kAiLoginsAdminOnly.end());
    CHECK(never == std::set<std::string_view>({"crash", "uptime", "git-mas", "git-robot", "web", "mail"}));
    CHECK(admin_only == std::set<std::string_view>({"captain", "captain-ci"}));
    CHECK(never.count("hetzner-1") == 0);  // restored for AI logins on 2026-12-20 (1f4d53edf)
}

// The rule itself: v1's table of refused hosts and the words each gets; any letter case and a trailing dot are the
// same machine; a Darwin machine by its os; every other machine is allowed.
void test_refusal_words() {
    std::printf("  [ai_login] test_refusal_words\n");
    const std::map<std::string, std::string> refused = {
        {"crash", "crash has no AI shell login."},           {"uptime", "uptime has no AI shell login."},
        {"git-mas", "git-mas has no AI shell login."},       {"git-robot", "git-robot has no AI shell login."},
        {"web", "web has no AI shell login."},               {"mail", "mail has no AI shell login."},
        {"captain", "captain takes only the admin AI's login."},
        {"captain-ci", "captain-ci takes only the admin AI's login."},
    };
    for (const auto& [host, words] : refused) {
        const auto why = ai_shell_login_refusal(host, "linux");
        CHECK(why.has_value() && *why == words);
    }
    CHECK(ai_shell_login_refusal("Crash.", "") == std::optional<std::string>("Crash. has no AI shell login."));
    CHECK(ai_shell_login_refusal("CAPTAIN-CI", "linux").has_value());
    CHECK(ai_shell_login_refusal("mini-m5", "darwin") ==
          std::optional<std::string>("mini-m5 is not on a post-quantum login yet."));
    CHECK(ai_shell_login_refusal("macbook", "Darwin").has_value());
    for (const char* host : {"hetzner-1", "amd-1", "vision", "hulk", "crash-2", "webs", "captainx"}) {
        CHECK(!ai_shell_login_refusal(host, "linux").has_value());
        CHECK(!ai_shell_login_refusal(host, "").has_value());
    }
}

BrokerDirectory fleet() {
    BrokerDirectory d;
    d.owner = "glenn";
    d.known_hosts_path = "/var/nexus/known_hosts";
    d.broker_agent_socket = "/var/nexus/agent.sock";
    for (const char* host : {"crash", "uptime", "git-mas", "git-robot", "web", "mail", "captain", "captain-ci",
                             "hetzner-1", "amd-1"}) {
        d.ssh_hosts[host] = SshHostEntry{host, std::string(host) + ".fleet.test", "", "", AccessDomain::robotgamedevelopers};
        d.ssh_host_os[host] = "linux";
    }
    d.ssh_hosts["mini-m5"] = SshHostEntry{"mini-m5", "mini-m5.fleet.test", "", "", AccessDomain::robotgamedevelopers};
    d.ssh_host_os["mini-m5"] = "darwin";
    return d;
}

// Through nexus_ssh: a non-admin AI's run, wait and copy on a machine with no AI shell login is refused with v1's
// words and runs nothing; hetzner-1 and amd-1 take its own login; the admin, and the admin's own child, keep every
// machine (v1's admin path asks no list).
void test_nexus_ssh_refuses_before_any_ssh() {
    std::printf("  [ai_login] test_nexus_ssh_refuses_before_any_ssh\n");
    RecordingProcessRunner runner;
    runner.next_output.exit_code = 0;
    runner.next_output.stdout_text = "ok\n";
    BrokerConfig cfg;
    cfg.directory = fleet();
    cfg.process_runner = &runner;
    cfg.inherited_env = {"PATH=/usr/bin"};
    McpServer srv(std::move(cfg));

    CallerContext stella{"stella", "glenn", "robotgamedevelopers", false, "s-stella", false, {}, {}, ""};
    bool is_error = false;
    int id = 1;
    const std::map<std::string, std::string> refused = {
        {"crash", "crash has no AI shell login."},
        {"web", "web has no AI shell login."},
        {"captain", "captain takes only the admin AI's login."},
        {"captain-ci", "captain-ci takes only the admin AI's login."},
        {"mini-m5", "mini-m5 is not on a post-quantum login yet."},
    };
    for (const auto& [host, words] : refused) {
        const std::string text =
            answer(srv, stella, id++, R"({"action":"run","host":")" + host + R"(","command":"uptime"})", is_error);
        CHECK(is_error);
        CHECK(text.find(words) != std::string::npos);
        const std::string waited =
            answer(srv, stella, id++, R"({"action":"wait","host":")" + host + R"(","job":"job-1"})", is_error);
        CHECK(is_error && waited.find(words) != std::string::npos);
    }
    CHECK(runner.specs.empty());

    for (const char* host : {"hetzner-1", "amd-1"}) {
        const std::string text = answer(
            srv, stella, id++, std::string(R"({"action":"run","host":")") + host + R"(","command":"uptime"})", is_error);
        CHECK(!is_error);
        CHECK(text.find("no AI shell login") == std::string::npos);
    }
    CHECK(runner.specs.size() == 2);

    CallerContext admin{"rowan", "glenn", "robotgamedevelopers", true, "s-rowan", false, {}, {}, ""};
    CallerContext admin_child{"rowan", "glenn", "robotgamedevelopers", true, "s-rowan-child", true, {}, {}, ""};
    for (const CallerContext* who : {&admin, &admin_child}) {
        for (const char* host : {"crash", "captain", "mini-m5"}) {
            answer(srv, *who, id++, std::string(R"({"action":"run","host":")") + host + R"(","command":"uptime"})",
                   is_error);
            CHECK(!is_error);
        }
    }
    CHECK(runner.specs.size() == 8);
}

// The policy alone, as the broker's evaluator answers it: the copy actions are asked too; a deploy login is not.
void test_policy_asks_every_action_but_login() {
    std::printf("  [ai_login] test_policy_asks_every_action_but_login\n");
    const DefaultPolicyEvaluator policy(fleet());
    CallerContext stella{"stella", "glenn", "robotgamedevelopers", false, "s-stella", false, {}, {}, ""};
    for (const char* action : {"run", "wait", "copy_to", "copy_from"}) {
        const PolicyDecision dec = policy.evaluate(PolicyQuery{stella, "nexus_ssh", action, "crash", false, {}});
        CHECK(!dec.allowed && dec.reason == "crash has no AI shell login.");
    }
    const PolicyDecision login = policy.evaluate(PolicyQuery{stella, "nexus_ssh", "login", "crash", false, {}});
    CHECK(login.reason.find("no AI shell login") == std::string::npos);
    const PolicyDecision ok = policy.evaluate(PolicyQuery{stella, "nexus_ssh", "run", "hetzner-1", false, {}});
    CHECK(ok.allowed);
}

}  // namespace

int main() {
    test_lists_are_v1s();
    test_refusal_words();
    test_nexus_ssh_refuses_before_any_ssh();
    test_policy_asks_every_action_but_login();
    return check::finish("app_broker_ai_login_test");
}
