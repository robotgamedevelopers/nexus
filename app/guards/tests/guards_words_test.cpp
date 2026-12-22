// The guards' refusals in their own words: each decision (app/guards) through scripts/policy/admin_guards.star, checked
// against v1.0.80's own expectation of the sentence (v1_cases.h `says`, and v1's tests "a refusal names the rule and
// shows a compliant command" and "the 2026-12-18 pkill is refused, naming the drivers it would have ended"). Unit: the
// Starlark file is read from the source tree; no clock, process or network.
#include <fstream>
#include <iterator>
#include <regex>
#include <string>
#include <vector>

#include "broker/json.h"
#include "check.h"
#include "nexus_kill.h"
#include "ssh_identity.h"
#include "starlark.h"
#include "v1_cases.h"

namespace {

using nexus::starlark::CapabilityHost;
using nexus::starlark::ModuleSource;
using nexus::starlark::StarlarkHost;

const char* const kModule = "admin_guards.star";

/** What a Starlark function said, as text; the call's error when it failed. */
std::string say(const StarlarkHost& host, const char* fn, const std::string& arg_json) {
    const auto res = host.call(kModule, fn, "[" + arg_json + "]");
    if (!res.ok) return "<call failed: " + res.error + ">";
    nexus::app::broker::JsonValue v;
    std::string why;
    if (!nexus::app::broker::parse_json(res.result_json, v, why) || !v.is_string()) return "<not text: " + res.result_json + ">";
    return v.string_val;
}

bool has(const std::string& text, const std::string& ecma) { return std::regex_search(text, std::regex(ecma)); }

std::optional<nexus::guards::SshRefusal> ssh_refusal(const std::string& command) {
    return nexus::guards::ssh_identity_refusal(command, guards_cases::kCwd, guards_cases::kHome,
                                               []() { return nexus::guards::default_ssh_allow(); });
}

void test_v1_expectations_of_the_words(const StarlarkHost& host) {
    for (const auto& c : guards_cases::ssh_cases()) {
        if (c.says == nullptr) continue;
        const auto r = ssh_refusal(c.command);
        CHECK_DETAIL(r.has_value(), c.command);
        if (!r) continue;
        const std::string words = say(host, "ssh_identity_words", nexus::guards::to_json(*r));
        CHECK_DETAIL(has(words, c.says), std::string("/") + c.says + "/ in: " + words);
    }
}

void test_a_refusal_names_the_rule_and_shows_a_compliant_command(const StarlarkHost& host) {
    const auto r = ssh_refusal("ssh -v -F /dev/null root@192.0.2.142");
    CHECK(r.has_value());
    if (!r) return;
    const std::string why = say(host, "ssh_identity_words", nexus::guards::to_json(*r));
    CHECK_DETAIL(why.rfind("nexus refuses `ssh -v -F /dev/null root@192.0.2.142`: it names no key (-i)", 0) == 0, why);
    CHECK_DETAIL(has(why, "never offers the person's own SSH keys"), why);
    CHECK_DETAIL(why.find("`ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes …`") != std::string::npos, why);
    CHECK_DETAIL(has(why, R"(Keys allowed under ~/\.ssh: rowan-pq, rowan, fleet-recovery, nexus-git-mas/\*)"), why);
    CHECK_DETAIL(has(why, R"(\(~/\.nexus/server/ssh-identities\.json\)\.$)"), why);
}

void test_every_reason_has_words(const StarlarkHost& host) {
    // Each code the decision can give (ssh_identity.cpp): the sentence never falls back to naming the code itself.
    for (const char* code : {"agent_flag", "agent_option", "jump_flag", "jump_option", "program_flag", "reads_ssh_config",
                             "reads_config", "no_key", "key_variable", "key_person", "key_not_allowed", "no_identities_only",
                             "text_unset", "text_not_ssh", "git_ssh_program", "git_no_command", "rsync_default",
                             "program_unset", "argument_unset", "too_deep"}) {
        nexus::guards::SshRefusal r{{nexus::guards::Frame{{"cmd"}, {nexus::guards::Step{code, {}}}}}, {"rowan-pq"}};
        const std::string words = say(host, "ssh_identity_words", nexus::guards::to_json(r));
        CHECK_DETAIL(words.rfind("nexus refuses `cmd`: ", 0) == 0 && words.find(std::string("`cmd`: ") + code + ".") ==
                                                                          std::string::npos,
                     words);
    }
    // The ProxyCommand's own refusal, whole, inside its ssh's.
    const auto r = ssh_refusal("ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes -o \"ProxyCommand=ssh -W %h:%p j\" root@h");
    CHECK(r.has_value());
    if (r) {
        const std::string words = say(host, "ssh_identity_words", nexus::guards::to_json(*r));
        CHECK_DETAIL(words.rfind("nexus refuses `ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes -o ProxyCommand=ssh "
                                 "-W %h:%p j root@h`: its ProxyCommand: nexus refuses `ssh -W %h:%p j`: it reads "
                                 "~/.ssh/config (no -F /dev/null)",
                                 0) == 0,
                     words);
    }
}

void test_the_night_pkill_in_words(const StarlarkHost& host) {
    const auto r = nexus::guards::nexus_kill_refusal(
        std::string("pkill -f \"git clone -q --no-checkout git@git-mas\" ; pkill -f \"") + guards_cases::kHost + "\" ; sleep 1",
        guards_cases::proc_table, guards_cases::kServer, guards_cases::kHarness);
    CHECK(r.has_value());
    if (!r) return;
    const std::string why = say(host, "kill_words", nexus::guards::to_json(*r));
    CHECK_DETAIL(has(why, R"(nexus refuses `pkill -f git-mas\.tail0\.ts\.net`)"), why);
    CHECK_DETAIL(has(why, "2 of nexus's own processes"), why);
    CHECK_DETAIL(has(why, "50105"), why);
    CHECK_DETAIL(has(why, "pgrep -fl"), why);
}

void test_kill_past_the_nesting_bound_in_words(const StarlarkHost& host) {
    const nexus::guards::KillRefusal r{{"echo $(pkill x)"}, {}, true};
    const std::string why = say(host, "kill_words", nexus::guards::to_json(r));
    CHECK_DETAIL(why == "nexus refuses `echo $(pkill x)`: it nests commands deeper than nexus reads, so whether it ends "
                        "nexus's own processes cannot be proven.",
                 why);
}

void test_could_not_check(const StarlarkHost& host) {
    std::vector<std::string> list;
    std::string cause;
    CHECK(!nexus::guards::parse_ssh_allow("not json", list, cause));
    const std::string why = say(host, "unchecked_words", nexus::guards::json_quote(cause));
    CHECK_DETAIL(has(why, "could not check this call"), why);
    CHECK_DETAIL(has(why, R"(ssh-identities\.json is not \{"allow")"), why);
}

}  // namespace

int main() {
    std::ifstream in(NEXUS_ADMIN_GUARDS_STAR, std::ios::binary);
    const std::string src((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK_DETAIL(!src.empty(), NEXUS_ADMIN_GUARDS_STAR);
    CapabilityHost cap;
    StarlarkHost host(cap);
    const auto loaded = host.load_modules({ModuleSource{kModule, src}});
    CHECK_DETAIL(loaded.ok, loaded.error);
    if (loaded.ok) {
        test_v1_expectations_of_the_words(host);
        test_a_refusal_names_the_rule_and_shows_a_compliant_command(host);
        test_every_reason_has_words(host);
        test_the_night_pkill_in_words(host);
        test_could_not_check(host);
        test_kill_past_the_nesting_bound_in_words(host);
    }
    return guards_check::finish("app_guards_words_test");
}
