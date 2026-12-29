// Row 1.12: what nexus_github's `gh api` may ask, for every AI and the admin alike: v1.0.80's closed lists
// (drivers/rpc/nexus_rpc/broker_tools.py API_READS, API_WRITES, GRAPHQL_MUTATIONS). A repository's pull requests, issues,
// code, releases, Actions runs and checks, and the writes that work needs; never its keys, hooks, collaborators,
// invitations, secrets, variables, settings or branch protection, and never its deletion.
//
// v2 also says which owners a call reaches, since one owner's repositories are kept from most callers (policy.cpp): a
// GraphQL document names each repository it reads, and walks only down from it (no viewer's or user's repositories, no
// organisation, search or node by id). A mutation names its object by an id, which says no repository; an AI learns ids
// only from what it may read.
#pragma once

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::broker {

// The path of a gh api endpoint (no query), split: false for one that is not plainly a path on GitHub's API.
bool github_api_parts(std::string_view endpoint, std::vector<std::string>& parts);
// "" when `method` on the path is offered, else the refusal.
std::string github_api_offered(const std::string& method, const std::vector<std::string>& parts);

struct GraphqlReach {
    bool writes = false;
    std::vector<std::string> repositories;  // owner/name, as the document or its variables give them
};
// "" when the document is offered, with what it reaches; `variables`: the call's other fields.
std::string github_graphql_offered(const std::string& document, const std::map<std::string, std::string>& variables,
                                   GraphqlReach& reach);

}  // namespace nexus::app::broker
