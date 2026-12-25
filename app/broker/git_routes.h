// Which repositories a walled AI's git reaches, and how the server reaches them for it, as v1.0.80's git grant
// (policy/nexus_policy.py git_hosts, git_route and git_extra_routes; policy/rules/server/git_hosts.star;
// drivers/rpc/nexus_rpc/git_grant.py). The AI's git speaks git's own protocol to a socket of the server's; the server
// runs ssh outside the wall, on that AI's own key, and the AI's side can only pick among what the server chose.
//
//   - github.com is built in; every other host is on a closed list, git_hosts in the server profile's config.json,
//     which is read strictly: anything it does not know refuses the whole list.
//   - On a listed host an AI reaches its home (its registry row's repository) and what the list names for it.
//   - It reaches a host only by an ssh alias of its own. v1 let an AI with none use the person's login on github.com;
//     v2 does not.
//
// Pure: no file, process, clock or network. app/engine/git_gateway.h does the rest.
#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/broker/json.h"

namespace nexus::app::broker {

inline constexpr const char* kGithubHost = "github.com";

struct GitHost {
    std::string host, user, host_key;
    int port = 22;
    std::map<std::string, std::string> aliases;             // by AI: its own ssh alias for the host
    std::map<std::string, std::vector<std::string>> repos;  // by AI: "owner/name" or "owner/*"
};

// config.json's git_hosts; false with the place that is wrong. None listed is an empty list.
bool parse_git_hosts(const JsonValue& config, std::vector<GitHost>& out, std::string& why);

bool is_git_host_name(std::string_view host);

// "owner/name" from a path as git spells it (one .git and one / taken off its end); empty when it is no repository.
std::string git_repository(std::string_view path);

// A repository's configured remote, as the server holds it: its host and owner/name; or why not.
struct GitRemote {
    std::string host, repository;
};
bool read_git_remote(const std::vector<GitHost>& hosts, const std::string& remote, GitRemote& out, std::string& why);

// How one repository is reached: ssh to `user`@`host`:`port`, whose key is pinned as `host_key`, on the key `alias` names.
struct GitRoute {
    std::string host, user, host_key, alias;
    int port = 22;
    std::string repository;
};

// What an AI's own registry row says of git.
struct GitIdentityRow {
    std::string repository;    // its home's remote
    std::string github_alias;  // its own ssh alias for github.com
    std::string git_name, git_email;
};

// `asked` is what the AI's git named: "owner/repo" on github.com, "@host/owner/repo" elsewhere. False with the words its
// git is told: they are the server's own, and never repeat what was asked.
bool route_git_request(const std::vector<GitHost>& hosts, const std::string& ai, const GitIdentityRow& row,
                       std::string_view asked, GitRoute& out, std::string& why);

// The ssh for one connection, less its key and known_hosts, which the run adds (git_gateway.cpp): `service` is one of
// git's two. Empty for another.
std::vector<std::string> git_ssh_argv(const GitRoute& route, std::string_view service, const std::string& key_file,
                                      const std::string& known_hosts);

// One of git's error packets, on which git says "remote error" and ends.
std::string git_error_packet(std::string_view why);

// git's settings (GIT_CONFIG_* pairs, in order) that send every spelling of the reached hosts' URLs through `helper`, a
// program run as `helper <grant> <service> <repository>`.
std::vector<std::pair<std::string, std::string>> git_url_settings(const std::vector<GitHost>& hosts, const std::string& ai,
                                                                  const std::string& helper, const std::string& grant);

// An AI's git name and address (policy/ai_identity.py git_identity): its row's, else its own name with a capital and
// <name>@robotgamedevelopers.ai. False with what is wrong with the row's.
bool git_identity(const std::string& ai, const GitIdentityRow& row, std::string& name, std::string& email, std::string& why);

}  // namespace nexus::app::broker
