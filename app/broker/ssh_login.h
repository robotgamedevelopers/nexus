// nexus application, layer A7: nexus_ssh action login, an AI's own forced-command deploy logins.
//
// v1.0.80 (c7c0f4807): drivers/rpc/nexus_rpc/broker_tools.py LOGIN_* and login_files .. feed_stdin, _login;
// policy/nexus_policy.py ssh_logins and ssh_login_flags; docs/policy.md "Deploy logins". A deploy login is an account
// whose every authorized_keys line forces a gate that runs only its own verbs. The AI sends one line of plain words,
// which reaches the gate exactly as written, on the AI's own key, and the call waits for the gate's answer:
//   - the routes are a closed list from configuration (BrokerDirectory::ssh_logins), never from a call;
//   - a caller uses only the enabled entries that list it by the name its connection carries (own_ssh_logins); the
//     admin AI, which v1 runs unwalled with its own ssh, has none;
//   - the key and known_hosts derive from the AI's name and the server login's home alone (ssh_login_files), and at
//     the call each is a regular file of this login's own with no link in its path, the key readable by it alone;
//   - ssh reads no configuration and uses nothing of the person's (ssh_login_argv); a host that is this machine, and
//     root, nova and the server's own login, are never a deploy login;
//   - no default deadline: only the AI's own timeoutSeconds stops it; stdin, when given, is a file in the AI's own
//     places read once through its held root (confined_read_bytes), at most kSshLoginStdinMost bytes.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

// v1 LOGIN_COMMAND_MOST, LOGIN_STDIN_MOST and LIMIT (the most of a reply's output), the bounds v1.0.80 has.
inline constexpr std::size_t kSshLoginCommandMost = 1024;
inline constexpr std::uint64_t kSshLoginStdinMost = 512ull * 1024ull * 1024ull;
inline constexpr std::size_t kSshLoginReplyMost = 131072;
// v1 nexus_policy.py MAX_SOURCE, the most a profile's file holds.
inline constexpr std::uint64_t kSshLoginConfigMost = 65536;

// config.json's ssh_logins (v1 nexus_policy.ssh_logins), read strictly: an unknown field, a malformed value or a
// reserved user (root, nova, server_login) refuses every entry, and why names the place. config is the profile's
// whole object; no ssh_logins is no entries. Entries come out sorted by name.
bool parse_ssh_logins(const JsonValue& config, std::string_view server_login, std::vector<SshLoginEntry>& out,
                      std::string& why);

// The list in the server profile's config.json at `path`: none for a file that is not there. A file that is not this
// login's own, is no JSON object or holds a malformed list gives none either, and `why` says so for the server's log
// (v1 ssh_login_flags: no AI is told, none has a route).
std::vector<SshLoginEntry> read_ssh_logins(const std::string& path, std::string_view server_login, std::string& why);

// The entries `caller` may use: enabled, listing its name. None for the admin AI or a caller with no valid name.
std::vector<SshLoginEntry> own_ssh_logins(const std::vector<SshLoginEntry>& entries, const CallerContext& caller);

// <home>/.ssh/nexus-git-mas/<ai> and <home>/.ssh/known_hosts (v1 login_files).
struct SshLoginFiles {
    std::string key, known_hosts;
};
SshLoginFiles ssh_login_files(const std::string& home, const std::string& ai);

// The one command line (v1 login_command): words one space apart, at most kSshLoginCommandMost characters, each a
// bare long flag (--staging) or a letter or digit followed by letters, digits and ._:/@=+,- ; no '..' path segment.
bool ssh_login_command_ok(std::string_view command, std::string& why);

// The entry a call names among `mine` (v1 login_route): host is its name or its host, login its user.
bool ssh_login_route(const std::string& host, const std::string& login, const std::vector<SshLoginEntry>& mine,
                     SshLoginEntry& out, std::string& why);

// Empty when the key and known_hosts are regular files of this login's own with no link anywhere in their paths and
// the key readable by this login alone (v1 check_files); else why not.
std::string ssh_login_check_files(const SshLoginFiles& files);

// ssh's argv (v1 login_argv): no configuration file, the one key, no agent, no forwarding, no sent environment, the
// login's known_hosts and pinned key name, its user, host and port, then the one command.
std::vector<std::string> ssh_login_argv(const SshLoginEntry& route, const SshLoginFiles& files,
                                        const std::string& command);

// Whether a connection to `host` reaches this machine (v1 reaches_here): one of its names, or an address that is
// loopback, unspecified, link-local or this machine's own. Resolves the name: the default of
// BrokerDirectory::ssh_login_host_is_here, never called by the unit tests.
bool ssh_login_reaches_here(const std::string& host);

// The login's home and login name the kernel gives this process's uid (never HOME); empty when it has none.
std::string ssh_login_server_home();
std::string ssh_login_server_login();

// The known_hosts copy in a planned run's scratch directory.
inline constexpr const char* kLoginKnownHostsFile = "known_hosts";

// action login as the broker's own walled run (plan_ssh and finish_ssh hand it here): the arguments, policy, route,
// command and files are checked now; the host's name lookup, known_hosts and the file for standard input wait for the
// runner's worker (BrokerRunPlan::before_run). The wall grants the scratch directory and the login's one port; the
// AI's deploy key is the run's key file (BrokerRunPlan::login_key_name).
BrokerRunPlan plan_ssh_login(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                             const BrokerDirectory& dir);
BrokerInfraResult finish_ssh_login(const BrokerRunPlan& plan, const CommandOutput& out);

// The same call with a synchronous runner (a broker with no walled runner: its tests and its own program).
BrokerInfraResult handle_ssh_login(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                   const BrokerDirectory& dir, ProcessRunner& runner);

}  // namespace nexus::app::broker
