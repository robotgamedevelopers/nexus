// LibFuzzer + standalone deterministic regression target for Engine Layer A4 (app/users/).
// Fuzzes parse_helper_argv, slug/owner/group validators, env filter, sudoers generator,
// plan_roster, and SeatCapabilityGate.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "users.h"

using namespace nexus::app::users;

namespace {

void fuzz_one(const std::uint8_t* data, std::size_t size) {
    if (size > 4096) return;
    const std::string raw(reinterpret_cast<const char*>(data), size);

    std::vector<std::string> toks;
    std::size_t pos = 0;
    while (pos < raw.size() && toks.size() < 16) {
        std::size_t nl = raw.find('\n', pos);
        if (nl == std::string::npos) {
            toks.push_back(raw.substr(pos));
            break;
        }
        toks.push_back(raw.substr(pos, nl - pos));
        pos = nl + 1;
    }

    const ParsedHelperCall hc = parse_helper_argv(toks, {"owner-one"});
    if (hc.ok) {
        // Invariant: any accepted helper call has valid slug and no NUL bytes.
        if (!is_valid_unix_slug(hc.slug, {"owner-one"}) || hc.slug.find('\0') != std::string::npos) __builtin_trap();
    }

    std::string why;
    (void)is_valid_owner_login(raw, &why);
    (void)is_valid_unix_slug(raw, {"owner-one", "owner-two"}, &why);
    (void)is_privileged_group(raw);

    std::vector<std::string> dropped;
    const auto env_kept = allowed_launch_env(toks, &dropped);
    (void)env_kept;

    if (toks.size() >= 2) {
        std::vector<std::string> ulist(toks.begin() + 2, toks.end());
        (void)sudoers_text(toks[0], toks[1], ulist);
    }

    SeatSpec s0;
    s0.ai_name = toks.size() > 0 ? toks[0] : "rowan";
    s0.owner_user = "glenn";
    s0.owner_uid = 501;
    s0.owner_home = "/Users/person";
    s0.home_dir = "/Volumes/nova/ai/rowan";
    s0.tmp_dir = "/Volumes/nova/tmp/rowan";

    SeatSpec s1;
    s1.ai_name = toks.size() > 1 ? toks[1] : "emma";
    s1.unix_slug = toks.size() > 2 ? toks[2] : "emma";
    s1.owner_user = "glenn";
    s1.owner_uid = 501;
    s1.owner_home = "/Users/person";
    s1.home_dir = toks.size() > 3 ? toks[3] : "/Volumes/nova/ai/emma";
    s1.tmp_dir = "/Volumes/nova/tmp/emma";
    if (toks.size() > 4) s1.extra_groups.push_back(toks[4]);

    const RosterPlan rp = plan_roster({s0, s1});
    if (rp.ok()) {
        SeatCapabilityGate gate;
        std::vector<CapabilityGrant> grants;
        if (toks.size() > 5) grants.push_back({s1.ai_name, toks[5]});
        if (gate.configure(rp, grants).ok) {
            (void)gate.granted(raw, "admin");
            if (gate.granted(s1.ai_name, "admin")) __builtin_trap();
        }
    }
}

}  // namespace

#if defined(NEXUS_LIBFUZZER)
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    fuzz_one(data, size);
    return 0;
}
#else
#include "check.h"
int main() {
    static const char* const kSeeds[] = {
        "/usr/local/bin/nexus\nserver\nai-launch\nemma",
        "/usr/local/bin/nexus\nuser-add\nroot",
        "glenn\n/Users/Shared/nexus-glenn\nemma\nstella",
        "rowan\nemma\nemma\n/Volumes/nova/ai/emma\nstaff\nbus.send",
        "rowan\nemma\n-flag\n/Users/person/sub\nwheel\nadmin",
    };
    for (const char* s : kSeeds) {
        fuzz_one(reinterpret_cast<const std::uint8_t*>(s), std::char_traits<char>::length(s));
    }
    const std::uint8_t nul_seed[] = {'/', 'b', 'i', 'n', '\0', '\n', 'u', 's', 'e', 'r', '-', 'a', 'd', 'd', '\n', 'e'};
    fuzz_one(nul_seed, sizeof(nul_seed));
    CHECK(true);
    return wall_check::finish("app_users_fuzz_smoke");
}
#endif
