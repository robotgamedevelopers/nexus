// An AI never offers the person's own SSH keys: v1.0.80's rule (drivers/claude/src/ssh-identity.ts, change 4a7f49823),
// ported to v2 with v1's cases as its tests (app/guards/tests/guards_test.cpp).
//
// The admin AI runs with no process wall, as the person's own login, whose ~/.ssh holds the person's own keys. A shell
// command that runs ssh, scp, sftp, rsync over ssh, or git over ssh is refused unless every ssh it starts proves which
// key it offers:
//   - `-F /dev/null`: no config file (a Host block's IdentityFile is offered beside -i even with IdentitiesOnly);
//   - `-i <key>` (or `-o IdentityFile=<key>`), each key an allowed one: never a file named id_*, anywhere, and under
//     ~/.ssh only the keys on the allow list (default_ssh_allow(), or the server's own list, parse_ssh_allow());
//   - `-o IdentitiesOnly=yes`: no other key, from the agent or ssh's defaults;
//   - no agent forwarding (-A, ForwardAgent) and no jump host (-J, ProxyJump).
// git that reaches a repository over ssh, or a remote by name, must carry such an ssh in GIT_SSH_COMMAND or
// `-c core.sshCommand=`; rsync to host:path in -e/--rsh or RSYNC_RSH. A command whose ssh argv cannot be read from its
// text (a variable the line does not set) is refused when it reads as an ssh.
//
// This file decides; it says nothing in words. A refusal is a chain of reason codes with their values, which
// scripts/policy/admin_guards.star turns into the sentence the AI reads (every word the person sees is Starlark).
// The decision is pure: no file is read, no program run, no clock; the allow list and realpath are arguments.
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "shell_words.h"

namespace nexus::guards {

/** One reason, by code, with the values its words name (scripts/policy/admin_guards.star REASONS). */
struct Step {
    std::string code;
    std::vector<std::pair<std::string, std::string>> fields;
};

/**
 * One refused command: the words shown and why, outermost reason first. A chain whose last step is `proxy_command`
 * goes on in the next frame: the ProxyCommand's own refusal, whole.
 */
struct Frame {
    std::vector<std::string> shown;
    std::vector<Step> chain;
};

struct SshRefusal {
    std::vector<Frame> frames;       // frames[0] is the command refused; each further frame is a ProxyCommand's
    std::vector<std::string> allow;  // the allow list the refusal names
};

/**
 * The keys under ~/.ssh an AI may name, relative to ~/.ssh, `*` within one path segment: v1.0.80's kDefaultSshAllow
 * (the admin's own, the fleet's recovery key, the localhost key, and every per-AI key nexus issues). id_* is refused
 * whatever the list says.
 */
const std::vector<std::string>& default_ssh_allow();

/**
 * The server's own allow list, replacing the default: the text of {"allow": ["rowan-pq", "nexus-git-mas/<ai>", ...]}.
 * False, with why the code `allow_list_shape`, for text that is not that (v1: a file that does not read is an error,
 * and the call is refused).
 * Each entry is a non-empty path under ~/.ssh: not absolute, no `..` segment.
 */
bool parse_ssh_allow(const std::string& json_text, std::vector<std::string>& out, std::string& why);

/**
 * Why a shell command run in `cwd` is refused because an ssh in it could offer the person's own keys, or nothing.
 * `allow` is called only for a command that names ssh, scp, sftp, rsync or git, or has a variable (v1's laziness: the
 * list is configuration and may not read). `realpath` says where a key path really lands (a link to id_* is refused).
 */
std::optional<SshRefusal> ssh_identity_refusal(const std::string& command, const std::string& cwd,
                                               const std::string& home,
                                               const std::function<std::vector<std::string>()>& allow,
                                               const RealPath& realpath = spelled_realpath());

/** v1's hooks read a shell's command only: tools named Bash or Monitor, or with shell or exec in the name. */
bool is_shell_tool(const std::string& tool_name);

/** The refusal as JSON for scripts/policy/admin_guards.star ssh_identity_words(): {"frames": [...], "allow": [...]}. */
std::string to_json(const SshRefusal& refusal);

/** A JSON string literal, quoted and escaped. */
std::string json_quote(const std::string& s);

}  // namespace nexus::guards
