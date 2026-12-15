#include "users.h"

#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::users;
namespace wall = nexus::app::wall;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                               \
    do {                                                                          \
        ++g_checks;                                                               \
        if (!(expr)) {                                                            \
            ++g_failed;                                                           \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);          \
        }                                                                         \
    } while (0)

void test_sudoers_and_env_injection_resistance() {
    // Sudoers injection via spaces, commas, colons, backslashes, quotes, '=', '..', NUL, newlines
    CHECK(sudoers_text("glenn", "/opt/nexus, ALL", {"emma"}).empty());
    CHECK(sudoers_text("glenn", "/opt/nexus foo", {"emma"}).empty());
    CHECK(sudoers_text("glenn", "/opt/nexus:evil", {"emma"}).empty());
    CHECK(sudoers_text("glenn", "/opt/nexus\\nALL", {"emma"}).empty());
    CHECK(sudoers_text("glenn", "/opt/nexus=ALL", {"emma"}).empty());
    CHECK(sudoers_text("glenn", "/opt/nexus\nALL", {"emma"}).empty());
    CHECK(sudoers_text("glenn", std::string("/opt/nexus\0,ALL", 15), {"emma"}).empty());
    CHECK(sudoers_text("glenn", "/opt/../etc", {"emma"}).empty());
    CHECK(sudoers_text("glenn", "relative/path", {"emma"}).empty());
    CHECK(sudoers_text("glenn", "/opt/nexus", {}).empty());
    CHECK(sudoers_text("glenn", "/opt/nexus", {"glenn"}).empty());
    CHECK(sudoers_text("glenn", "/opt/nexus", {"root"}).empty());

    // Valid sudoers succeeds cleanly
    const std::string ok_sudo = sudoers_text("glenn", "/opt/nexus-runtime", {"emma", "aurora"});
    CHECK(!ok_sudo.empty());
    CHECK(ok_sudo.find("Cmnd_Alias NEXUS_AI_LAUNCH =") != std::string::npos);
    CHECK(ok_sudo.find("glenn ALL = (emma) NOPASSWD:") != std::string::npos);

    // allowed_launch_env drops dangerous vars AND NUL-injected allowlisted vars
    std::vector<std::string> dropped;
    const std::vector<std::string> raw_env = {
        "TERM=xterm-256color",
        "LD_PRELOAD=/tmp/evil.so",
        "DYLD_INSERT_LIBRARIES=/tmp/evil.dylib",
        "SSH_AUTH_SOCK=/tmp/agent.sock",
        "BASH_ENV=/tmp/pwn.sh",
        std::string("TERM=xterm\0LD_PRELOAD=/evil.so", 30),
        "=emptykey",
        "NOEQUALS",
    };
    const auto kept = allowed_launch_env(raw_env, &dropped);
    CHECK(kept.size() == 1u && kept[0] == "TERM=xterm-256color");
    CHECK(dropped.size() >= 5u);
}

void test_slug_uid_group_and_helper_argv() {
    std::string why;
    CHECK(is_valid_unix_slug("emma", {"glenn"}, &why));
    CHECK(is_valid_unix_slug("ai_1-test", {"glenn"}, &why));
    CHECK(!is_valid_unix_slug("", {}, &why));
    CHECK(!is_valid_unix_slug("1emma", {}, &why));
    CHECK(!is_valid_unix_slug("-emma", {}, &why));
    CHECK(!is_valid_unix_slug("Emma", {}, &why));
    CHECK(!is_valid_unix_slug(std::string(32u, 'a'), {}, &why));
    CHECK(!is_valid_unix_slug(std::string("em\0ma", 5), {}, &why));
    CHECK(!is_valid_unix_slug("root", {}, &why));
    CHECK(!is_valid_unix_slug("glenn", {"glenn"}, &why));

    CHECK(!is_safe_unpriv_uid(0u, 501u));
    CHECK(!is_safe_unpriv_uid(399u, 501u));
    CHECK(!is_safe_unpriv_uid(501u, 501u));
    CHECK(!is_safe_unpriv_uid(std::numeric_limits<std::uint32_t>::max(), 501u));
    CHECK(!is_safe_unpriv_uid(0xFFFFFFFEu, 501u));
    CHECK(!is_safe_unpriv_uid(65534u, 501u));
    CHECK(is_safe_unpriv_uid(451u, 501u));

    CHECK(is_privileged_group("wheel"));
    CHECK(is_privileged_group("sudo"));
    CHECK(is_privileged_group("admin"));
    CHECK(is_privileged_group("root"));
    CHECK(!is_privileged_group(kSharedGroup));

    // Helper argv parsing edges
    CHECK(!parse_helper_argv({}).ok);
    CHECK(!parse_helper_argv({"nexus"}).ok);
    CHECK(!parse_helper_argv({"nexus", "server", "run-as", "emma"}).ok);
    CHECK(!parse_helper_argv({"nexus", "server", "ai-launch", "-emma"}).ok);
    CHECK(!parse_helper_argv({"nexus", "server", "ai-launch", std::string("em\0ma", 5)}).ok);
    CHECK(!parse_helper_argv({"nexus", "server", "ai-launch", "emma", "--extra"}).ok);
    const auto p_add = parse_helper_argv({"/opt/nexus/bin/nexus", "server", kEnsureVerb, "emma"});
    CHECK(p_add.ok && p_add.verb == HelperVerb::user_add && p_add.slug == "emma");
    const auto p_launch = parse_helper_argv({"/opt/nexus/bin/nexus", "server", kLaunchVerb, "emma"});
    CHECK(p_launch.ok && p_launch.verb == HelperVerb::ai_launch && p_launch.slug == "emma");
}

void test_roster_uid_exhaustion_and_capability_gate_rollback() {
    auto make_spec = [](const std::string& name, bool admin) {
        SeatSpec s;
        s.ai_name = name;
        s.unix_slug = admin ? "" : name;
        s.owner_user = "glenn";
        s.owner_uid = 501u;
        s.owner_group = "staff";
        s.owner_home = "/Users/glenn";
        s.home_dir = admin ? "/Users/glenn" : ("/var/nexus/" + name);
        s.tmp_dir = "/tmp/nexus-" + name;
        s.explicit_admin = admin;
        s.os = wall::TargetOS::macos;
        return s;
    };

    // Valid 2-seat roster (first = admin, second = non-admin AI)
    const RosterPlan good = plan_roster({make_spec("rowan", true), make_spec("emma", false)});
    CHECK(good.ok() && good.seats.size() == 2u);
    CHECK(good.seats[0].role == wall::SeatRole::admin);
    CHECK(good.seats[1].role == wall::SeatRole::ai && good.seats[1].uid >= kHiddenUidMin && good.seats[1].uid <= kHiddenUidMax);

    // Exhaust macOS hidden UID pool (451..499 = 49 UIDs): 50th non-admin AI must be cleanly refused!
    std::vector<std::uint32_t> all_hidden;
    for (std::uint32_t u = kHiddenUidMin; u <= kHiddenUidMax; ++u) all_hidden.push_back(u);
    const RosterPlan exhausted = plan_roster({make_spec("rowan", true), make_spec("emma", false)}, all_hidden);
    CHECK(!exhausted.ok());

    // Duplicate AI name refused
    const RosterPlan dup = plan_roster({make_spec("rowan", true), make_spec("emma", false), make_spec("emma", false)});
    CHECK(!dup.ok());

    // SeatCapabilityGate: configure valid state, then attempt invalid escalation -> must fail & preserve prior state!
    SeatCapabilityGate gate;
    std::vector<Refusal> refs;
    CHECK(gate.configure(good, {{"rowan", "jobs.unwalled"}, {"emma", "bus.send"}}, &refs).ok);
    CHECK(refs.empty());
    CHECK(gate.granted("rowan", "jobs.unwalled"));
    CHECK(gate.granted("emma", "bus.send"));
    CHECK(!gate.granted("emma", "jobs.unwalled"));

    // Non-admin escalation + unknown principal + NUL principal refused without clobbering gate!
    const Status bad_st = gate.configure(
        good,
        {{"emma", "jobs.unwalled"}, {"ghost", "bus.send"}, {std::string("em\0ma", 5), "bus.send"}},
        &refs);
    CHECK(!bad_st.ok);
    CHECK(refs.size() == 3u);
    // Prior valid grants remain intact!
    CHECK(gate.granted("rowan", "jobs.unwalled"));
    CHECK(gate.granted("emma", "bus.send"));
}

}  // namespace

int main() {
    test_sudoers_and_env_injection_resistance();
    test_slug_uid_group_and_helper_argv();
    test_roster_uid_exhaustion_and_capability_gate_rollback();
    if (g_failed != 0) {
        std::fprintf(stderr, "app_users_adversarial_test: %d/%d FAILED\n", g_failed, g_checks);
        return 1;
    }
    std::printf("app_users_adversarial_test: %d/%d passed\n", g_checks, g_checks);
    return 0;
}
