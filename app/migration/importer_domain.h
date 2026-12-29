// Who owns the server, and whether it works for mas-bandwidth: what v2's engine will read off the imported roster
// (app/engine/engine.cpp load_nexus_roster), worked out once for the kinds that need it (the roster, the secrets).
//
// v2 lets a call on a mas-bandwidth repository or machine through only on a server whose accounts.json (or ais.json) names the
// domain, "workspace_org", and who holds it, "mas_owner", when that is the server's owner (app/broker/policy.cpp
// holds_mas_domain). v1 had neither the rule nor the keys (and v1.0.80 refuses a file with them), so a switched server would
// refuse every AI there. The import writes the two:
//   the domain   what the run was told (--workspace-org), else mas-bandwidth when a "repos" grant of v1's credentials.json names
//                one of its repositories: this server works there
//   its holder   the server's owner, for v2 takes no other. --mas-owner only confirms it: another name is refused
// The owner is "owner" of accounts.json, else of ais.json, else the login this runs as, whose --to is: as the engine has it.
#pragma once

#include "importer.h"

#include <string>
#include <vector>

namespace nexus::app::migration {

struct V2Domain {
    std::string owner;
    std::string mas_owner;               // as v2 will read it; empty: nobody holds the domain
    std::string added;                   // what goes into accounts.json after its "{", ending in a comma; empty: nothing
    std::vector<std::string> notices;
};

// Reads the three files of `v1`. Refused, before --to is made: an owner v2's engine would refuse, and an option that says
// other than v1's files or this server's owner. No roster: `out` empty.
[[nodiscard]] Status read_v2_domain(V1Source& v1, V2Domain& out);

}  // namespace nexus::app::migration
