// The admin AI's two shell guards decide as v1.0.80 does: every case of v1's own tests (v1_cases.h), and each shell
// form a text reader gets wrong (quoting, env and command prefixes, subshells, substitutions, xargs,
// git -c core.sshCommand, kill fed by pgrep, pkill -f, killall). Pure: no file, process, clock or network; the allow
// list, realpath and the process table are arguments.
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "check.h"
#include "judge.h"
#include "nexus_kill.h"
#include "shell_words.h"
#include "ssh_identity.h"
#include "v1_cases.h"

using nexus::guards::KillRefusal;
using nexus::guards::ProcRow;
using nexus::guards::SshRefusal;

namespace {

std::optional<SshRefusal> ssh_refusal(const std::string& command,
                                      const std::vector<std::string>& allow = nexus::guards::default_ssh_allow(),
                                      const nexus::guards::RealPath& realpath = nexus::guards::spelled_realpath()) {
    return nexus::guards::ssh_identity_refusal(command, guards_cases::kCwd, guards_cases::kHome,
                                               [&]() { return allow; }, realpath);
}

std::string chain_of(const std::optional<SshRefusal>& r) {
    if (!r || r->frames.empty()) return "";
    std::string out;
    for (const auto& s : r->frames[0].chain) out += (out.empty() ? "" : "/") + s.code;
    return out;
}

std::string field(const std::optional<SshRefusal>& r, size_t frame, const std::string& code, const std::string& key) {
    if (!r || frame >= r->frames.size()) return "<no frame>";
    for (const auto& s : r->frames[frame].chain) {
        if (s.code != code) continue;
        for (const auto& [k, v] : s.fields) {
            if (k == key) return v;
        }
    }
    return "<no field>";
}

std::string words(const std::vector<std::string>& w) {
    std::string out;
    for (const auto& x : w) out += (out.empty() ? "" : " ") + x;
    return out;
}

void expect(const std::string& command, bool refused, const std::string& chain) {
    const auto r = ssh_refusal(command);
    const bool ok = r.has_value() == refused && (!refused || chain.empty() || chain_of(r) == chain);
    CHECK_DETAIL(ok, std::string(refused ? "should be refused (" + chain + ")" : "should go") + ": " + command +
                         "\n    got: " + (r ? chain_of(r) + " on `" + words(r->frames[0].shown) + "`" : "let through"));
}

void test_v1_ssh_cases() {
    for (const auto& c : guards_cases::ssh_cases()) expect(c.command, c.refused, c.chain);
}

void test_shell_forms() {
    // Quoting: a quoted program or option is the same word unquoted; a backslash is the character it escapes.
    expect("'ssh' root@h true", true, "reads_ssh_config");
    expect("\"ssh\" -F '/dev/null' -i \"$HOME/.ssh/rowan-pq\" -o 'IdentitiesOnly=yes' root@h true", false, "");
    // The names are looked for with quotes and backslashes taken out.
    expect("ss\\h root@h true", true, "reads_ssh_config");
    expect("s'sh' root@h true", true, "reads_ssh_config");
    expect("g\"it\" push", true, "git_no_command");
    expect("ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@h 'ssh -A other'", false, "");
    // env VAR=... and the prefixes that run the next word.
    expect("env GIT_SSH_COMMAND=\"ssh -i ~/.ssh/id_ed25519\" git fetch origin", true, "git_and/text/reads_ssh_config");
    expect("env -i ssh root@h", true, "reads_ssh_config");
    expect("FOO=1 BAR=2 ssh root@h", true, "reads_ssh_config");
    expect("command ssh root@h true", true, "reads_ssh_config");
    expect("exec ssh root@h", true, "reads_ssh_config");
    expect("nohup ssh root@h &", true, "reads_ssh_config");
    expect("caffeinate -i ssh root@h", true, "reads_ssh_config");
    expect("command -v ssh && command -V scp", false, "");
    // A subshell, a group, a substitution in any spelling.
    expect("(ssh root@h true)", true, "reads_ssh_config");
    expect("{ ssh root@h true; }", true, "reads_ssh_config");
    expect("x=$(ssh root@h true)", true, "reads_ssh_config");
    expect("x=\"$(cat /tmp/a; ssh root@h true)\"", true, "reads_ssh_config");
    expect("if true; then ssh root@h; fi", true, "reads_ssh_config");
    expect("while read h; do ssh root@$h true; done < hosts", true, "reads_ssh_config");
    expect("sh -c 'cd /tmp && ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@h true'", false, "");
    expect("zsh -c 'S=\"ssh root@h\"; $S true'", true, "reads_ssh_config");
    // xargs.
    expect("echo root@h | xargs -I{} ssh {} true", true, "reads_ssh_config");
    expect("echo root@h | xargs -I {} ssh {} true", true, "reads_ssh_config");
    // git -c core.sshCommand=..., the config key in any case.
    expect("git -c core.sshCommand=\"ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes\" push origin HEAD", false, "");
    expect("git -c core.SSHCommand=\"ssh root@x\" push origin HEAD", true, "git_and/text/reads_ssh_config");
    expect("git -c core.sshCommand=\"plink -i k\" fetch origin", true, "git_and/text_not_ssh");
    expect("GIT_SSH=/usr/local/bin/myssh git fetch origin", true, "git_ssh_program");
    expect("git archive --remote=git@host:x.git HEAD", true, "git_no_command");
    expect("git -C /tmp/r fetch ../local.git", false, "");
    // ssh's other ways to reach another key.
    expect("ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes -o ProxyJump=j root@h", true, "jump_option");
    expect("scp -S /tmp/myssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes a h:b", true, "program_flag");
    expect("autossh -M 0 root@h", true, "reads_ssh_config");
    expect("sftp -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@h", false, "");
    expect("rsync -e 'ssh -F /dev/null -i $KEY -o IdentitiesOnly=yes' a h:b", true, "text_unset");
    expect("RSYNC_RSH=\"ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes\" rsync a h:b", false, "");
    expect("export RSYNC_RSH=\"ssh -i ~/.ssh/rowan\"; rsync a h:b", true, "text/reads_ssh_config");
    expect("export GIT_SSH_COMMAND=\"" GUARDS_GIT_SSH "\"; unset GIT_SSH_COMMAND; git fetch origin", true, "git_no_command");
}

void test_proxy_command_refusal_is_whole_inside() {
    const auto r = ssh_refusal("ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes -o \"ProxyCommand=ssh -W %h:%p jump\" root@h");
    CHECK(r.has_value());
    CHECK(r && r->frames.size() == 2);
    CHECK(chain_of(r) == "proxy_command");
    CHECK(r && r->frames.size() == 2 && r->frames[1].chain.size() == 1 && r->frames[1].chain[0].code == "reads_ssh_config");
    CHECK(r && r->frames.size() == 2 && words(r->frames[1].shown) == "ssh -W %h:%p jump");
    CHECK(!ssh_refusal("ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes -o \"ProxyCommand=ssh -F /dev/null -i "
                       "~/.ssh/rowan -o IdentitiesOnly=yes -W %h:%p jump\" root@h")
               .has_value());
}

void test_reasons_carry_their_values() {
    CHECK(field(ssh_refusal("ssh -F /dev/null -i ~/.ssh/id_ed25519 -o IdentitiesOnly=yes root@host"), 0, "key_person", "key") ==
          "~/.ssh/id_ed25519");
    CHECK(field(ssh_refusal("ssh -F ~/.ssh/config -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@host"), 0, "reads_config",
                "file") == "~/.ssh/config");
    CHECK(field(ssh_refusal("$SSH root@host true"), 0, "program_unset", "program") == "$SSH");
    CHECK(field(ssh_refusal("GIT_SSH_COMMAND=\"$S\" git fetch origin"), 0, "text_unset", "names") == "$S");
    CHECK(field(ssh_refusal("git fetch origin"), 0, "git_no_command", "where") == "remote");
    CHECK(field(ssh_refusal("git clone git@h:o/r.git"), 0, "git_no_command", "where") == "ssh");
    // The words shown are the argv as the guard read it: variables the line set, expanded.
    const auto r = ssh_refusal("S=(ssh -F /dev/null -o BatchMode=yes); \"${S[@]}\" root@amd-3 true");
    CHECK(r && words(r->frames[0].shown) == "ssh -F /dev/null -o BatchMode=yes root@amd-3 true");
    CHECK(r && r->allow == nexus::guards::default_ssh_allow());
}

void test_allow_list_is_configuration() {
    const std::vector<std::string> narrow{"nexus-ai-login/*"};
    CHECK(ssh_refusal("ssh -F /dev/null -i ~/.ssh/rowan -o IdentitiesOnly=yes root@h", narrow).has_value());
    CHECK(!ssh_refusal("ssh -F /dev/null -i ~/.ssh/nexus-ai-login/rowan-pq -o IdentitiesOnly=yes root@h", narrow).has_value());
    CHECK(ssh_refusal("ssh -F /dev/null -i ~/.ssh/id_ed25519 -o IdentitiesOnly=yes root@h", {"*"}).has_value());
    CHECK(!ssh_refusal("ssh -F /dev/null -i ~/.ssh/person-pq -o IdentitiesOnly=yes root@h", {"*"}).has_value());
    // `*` stays within one path segment.
    CHECK(ssh_refusal("ssh -F /dev/null -i ~/.ssh/a/b -o IdentitiesOnly=yes root@h", {"*"}).has_value());
    // A .pub names its key.
    CHECK(!ssh_refusal("ssh -F /dev/null -i ~/.ssh/rowan.pub -o IdentitiesOnly=yes root@h").has_value());

    std::vector<std::string> list;
    std::string why;
    CHECK(nexus::guards::parse_ssh_allow(R"({"allow": ["rowan-pq", "nexus-git-mas/*"]})", list, why));
    CHECK((list == std::vector<std::string>{"rowan-pq", "nexus-git-mas/*"}));
    for (const char* bad : {R"({"allow": ["../id_rsa"]})", R"({"allow": ["a/../b"]})", R"({"allow": ["/etc/k"]})",
                            R"({"allow": [""]})", R"({"allow": [1]})", R"({"allow": "rowan"})", R"(["rowan"])", "not json",
                            ""}) {
        why.clear();
        CHECK_DETAIL(!nexus::guards::parse_ssh_allow(bad, list, why) && why == "allow_list_shape", bad);
    }
    CHECK((list == std::vector<std::string>{"rowan-pq", "nexus-git-mas/*"}));  // a refused list leaves the last one
}

void test_allow_list_read_only_when_ssh_is_possible() {
    int reads = 0;
    const auto counted = [&]() {
        ++reads;
        return nexus::guards::default_ssh_allow();
    };
    CHECK(!nexus::guards::ssh_identity_refusal("ls -la && make -j8", guards_cases::kCwd, guards_cases::kHome, counted));
    CHECK(reads == 0);
    CHECK(nexus::guards::ssh_identity_refusal("ssh root@h", guards_cases::kCwd, guards_cases::kHome, counted).has_value());
    CHECK(reads == 1);
}

void test_link_to_person_key_refused_where_it_lands() {
    const nexus::guards::RealPath realpath = [](const std::string& p) -> std::optional<std::string> {
        if (p == "/Users/p/.ssh/rowan") return std::string("/Users/p/.ssh/id_ed25519");
        return p;
    };
    const auto r = ssh_refusal("ssh -F /dev/null -i ~/.ssh/rowan -o IdentitiesOnly=yes root@h",
                               nexus::guards::default_ssh_allow(), realpath);
    CHECK(chain_of(r) == "key_person");
    // A home that is itself a link: the key under the linked ~/.ssh is judged by the list.
    const nexus::guards::RealPath linked_home = [](const std::string& p) -> std::optional<std::string> {
        if (p == "/Users/p") return std::string("/Volumes/d/p");
        if (p.rfind("/Users/p/", 0) == 0) return "/Volumes/d/p/" + p.substr(9);
        return p;
    };
    CHECK(chain_of(ssh_refusal("ssh -F /dev/null -i ~/.ssh/person-pq -o IdentitiesOnly=yes root@h",
                               nexus::guards::default_ssh_allow(), linked_home)) == "key_not_allowed");
    CHECK(!ssh_refusal("ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@h", nexus::guards::default_ssh_allow(),
                       linked_home)
               .has_value());
    // A path not on disk lands where it is spelled.
    const nexus::guards::RealPath absent = [](const std::string&) -> std::optional<std::string> { return std::nullopt; };
    CHECK(chain_of(ssh_refusal("ssh -F /dev/null -i ~/.ssh/id_x -o IdentitiesOnly=yes root@h", nexus::guards::default_ssh_allow(),
                               absent)) == "key_person");
}

void test_tokenizer_and_paths() {
    using nexus::guards::simple_commands;
    const auto s = simple_commands("a 'b c' \"d;e\" f\\ g; h|i&&j (k) $(l)");
    CHECK(s.size() == 7);
    CHECK(s.size() == 7 && words(s[0].words) == "a b c d;e f g");
    CHECK(s.size() == 7 && s[6].words.size() == 1 && s[6].words[0] == "l");
    // A here-document's body is dropped; the command after it is read.
    const auto h = simple_commands("cat <<-  \"END\"\n\tssh root@h\n\tEND\nls");
    CHECK(h.size() == 2 && h[0].words[0] == "cat" && h[1].words[0] == "ls");
    CHECK(simple_commands("cat <<EOF\nno end").size() == 1);
    CHECK(simple_commands("a <<< b").size() == 1);
    CHECK(nexus::guards::resolve_posix("/a/b", "../c/./d//") == "/a/c/d");
    CHECK(nexus::guards::resolve_posix("/a", "../../..") == "/");
    CHECK(nexus::guards::basename_posix("/a/b/") == "b");
    CHECK(nexus::guards::landing("~/x", "/", "/home/p", nexus::guards::spelled_realpath()) == "/home/p/x");
    CHECK(nexus::guards::landing("${HOME}/x", "/", "/home/p", nexus::guards::spelled_realpath()) == "/home/p/x");
    CHECK(nexus::guards::landing("~x", "/w", "/home/p", nexus::guards::spelled_realpath()) == "/w/~x");
    CHECK(nexus::guards::landing("/System/Volumes/Data/Users/p", "/", "/Users/p", nexus::guards::spelled_realpath()) ==
          "/Users/p");
    CHECK(nexus::guards::is_shell_tool("Bash") && nexus::guards::is_shell_tool("Monitor") &&
          nexus::guards::is_shell_tool("mcp__x__project_shell") && nexus::guards::is_shell_tool("exec_command"));
    CHECK(!nexus::guards::is_shell_tool("Read"));
    CHECK(!nexus::guards::is_shell_tool("Write"));
    CHECK(!nexus::guards::is_shell_tool("BashOutput"));
}

// ---- The kill rule ------------------------------------------------------------------------------------------------

std::optional<KillRefusal> kill_refusal(const std::string& command) {
    return nexus::guards::nexus_kill_refusal(command, guards_cases::proc_table, guards_cases::kServer, guards_cases::kHarness);
}

void test_nexus_own_processes() {
    const auto own = nexus::guards::nexus_own_pids(guards_cases::proc_table(), guards_cases::kServer, guards_cases::kHarness);
    for (const std::int64_t pid : {guards_cases::kServer, std::int64_t{50105}, std::int64_t{36590}, std::int64_t{94240},
                                   std::int64_t{61544}, guards_cases::kDriver, guards_cases::kHarness}) {
        CHECK_DETAIL(own.count(pid) == 1, std::to_string(pid) + " is nexus's");
    }
    for (const std::int64_t pid : {1, 76248, 23000, 2781, 1620, 9000}) {
        CHECK_DETAIL(own.count(pid) == 0, std::to_string(pid) + " is not nexus's");
    }
    // A cycle in a table read while processes come and go ends the walk.
    std::vector<ProcRow> loop{{10, 11, "a", "a"}, {11, 10, "b", "b"}, {12, 10, "c", "c"}};
    CHECK((nexus::guards::nexus_own_pids(loop, 10, 99) == std::set<std::int64_t>{10, 11, 12}));
}

void test_the_night_pkill_is_refused() {
    const auto r = kill_refusal(std::string("pkill -f \"git clone -q --no-checkout git@git-mas\" ; pkill -f \"") +
                                guards_cases::kHost + "\" ; sleep 1");
    CHECK(r.has_value());
    CHECK(r && words(r->shown) == std::string("pkill -f ") + guards_cases::kHost);
    CHECK(r && r->hits.size() == 2 && r->hits[0].pid == 50105 && r->hits[1].pid == 94240);
}

void test_own_processes_only_go() {
    for (const char* command : {"pkill -f \"git clone -q --no-checkout git@git-mas\"",
                                "pkill git",          // by name: ssh, git, zsh are the AI's own here
                                "kill 2781 1620", "kill -9 -- 2781",
                                "pkill python",       // the name is Python: pkill matches case
                                "ssh vision pkill -f nexus_rpc",  // another machine's
                                "echo pkill -f nexus_rpc; git status", "pkill -x Pyth", "kill -l", "kill -s TERM 2781",
                                "kill %1"}) {
        CHECK_DETAIL(!kill_refusal(command).has_value(), command);
    }
    CHECK(!kill_refusal(std::string("pgrep -fl \"") + guards_cases::kHost + "\"").has_value());  // a list alone kills nothing
}

void test_every_way_to_name_a_driver_is_refused() {
    const std::string host = guards_cases::kHost;
    for (const std::string& command : std::vector<std::string>{
             "pkill -f nexus_rpc.driver", "pkill Python", "pkill -i python", "pkill -x Python", "pkill -TERM -f codex-space",
             "sudo pkill -9 -f nova-bus", "killall Python", "killall -m \"^Pyth\"", "killall nexus-server",
             "kill -TERM 50105", "kill -- -94240", "kill -TERM -1", "kill $(pgrep -f " + host + ")",
             "pgrep -f \"" + host + "\" | xargs kill",
             "pkill claude",  // the admin's own harness
             // The forms a reader gets wrong: env and command prefixes, a subshell, -9 with a substitution, killall -r.
             "kill -9 $(pgrep -f nexus_rpc)", "kill -9 `pgrep -f nexus_rpc`", "env FOO=1 pkill -f nexus_rpc",
             "command pkill -f nova-bus", "(pkill -f nova-bus)", "timeout 5 pkill -f codex-space",
             "nohup killall -I PYTHON &", "killall -r '^nexus'", "pkill --full nexus_rpc", "pkill -s 0 -f nova-bus",
             "kill -s KILL 61544", "xargs kill < /tmp/pids; pgrep -f nova-bus", "pkill -f -- nexus-server",
             "pkill -f 'nexus_rpc[.]driver'", "pkill -f '[[:alpha:]]+_rpc'",
             // A kill fed by a pgrep in backquotes or in a quoted substitution, or itself inside one.
             "kill -9 `pgrep -f nexus_rpc`", "kill \"$(pgrep -f nova-bus)\"", "echo `pkill -f nova-bus`",
             "x=\"$(killall Python)\""}) {
        CHECK_DETAIL(kill_refusal(command).has_value(), "refused: " + command);
    }
}

void test_table_read_only_for_a_kill() {
    int reads = 0;
    const auto counted = [&]() {
        ++reads;
        return guards_cases::proc_table();
    };
    CHECK(!nexus::guards::nexus_kill_refusal("git status && ls", counted, guards_cases::kServer, guards_cases::kHarness));
    CHECK(reads == 0);
    CHECK(nexus::guards::nexus_kill_refusal("pkill Python", counted, guards_cases::kServer, guards_cases::kHarness).has_value());
    CHECK(reads == 1);
}

void test_pattern_that_does_not_compile_is_text() {
    // An unbalanced bracket is no expression: taken as text, it matches the command line that has it.
    std::vector<ProcRow> table = guards_cases::proc_table();
    table.push_back({777, guards_cases::kServer, "x", "x --flag=[oops"});
    const auto r = nexus::guards::nexus_kill_refusal("pkill -f '[oops'", [&]() { return table; }, guards_cases::kServer,
                                                     guards_cases::kHarness);
    CHECK(r && r->hits.size() == 1 && r->hits[0].pid == 777);
}

/** A line nested past what the guard reads is refused whole, as in v1. */
void test_nesting_past_the_bound_is_refused() {
    // Each eval reads its words as a line of its own, one level deeper.
    std::string deep = "ls $X";
    for (int i = 0; i < 70; ++i) deep = "eval " + deep;
    const auto r = ssh_refusal(deep);
    CHECK(r && r->frames.size() == 1 && r->frames[0].chain.size() == 1 && r->frames[0].chain[0].code == "too_deep");
    std::string shallow = "ls $X";
    for (int i = 0; i < 20; ++i) shallow = "eval " + shallow;
    CHECK(!ssh_refusal(shallow).has_value());
}

/** A word with the shell's specials escaped, so the tokenizer gives it back as written. */
std::string escaped(const std::string& t) {
    std::string out;
    for (const char c : t) {
        if (std::string(" ()\\'\"`;&|<>$#\n\t").find(c) != std::string::npos) out += '\\';
        out += c;
    }
    return out;
}

/** `levels` command substitutions, each inside the last, around `inner`: echo $(echo $(... inner)). */
std::string nested(const std::string& inner, int levels) {
    std::string t = inner;
    for (int i = 0; i < levels; ++i) t = "echo $\\(" + escaped(t) + "\\)";
    return t;
}

/** The cold reader's cases (2026-12-22), each refused. */
void test_cold_reader_cases() {
    // A pid spelled with leading zeros is the pid: -0000000000000000001 is kill -1, the server's pid padded.
    CHECK(kill_refusal("kill -9 -- -0000000000000000001").has_value());
    CHECK(kill_refusal("kill -TERM 0000000000000076322").has_value());
    CHECK(kill_refusal("kill -TERM 00000000000000000000000000000076322").has_value());
    CHECK(!kill_refusal("kill 0000000000000002781").has_value());  // the AI's own git, padded, still goes
    // A line continuation is dropped, as the shell drops it: a -F or -A after it is read.
    expect("ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes \\\n-F ~/.ssh/config root@h", true, "reads_config");
    expect("ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes \\\n-A root@h", true, "agent_flag");
    expect("ssh -F /dev/null -i ~/.ssh/rowan-pq -o \"IdentitiesOnly=y\\\nes\" root@h", false, "");
    expect("ssh -F /dev/null -i ~/.ssh/rowan-pq \\\n  -o IdentitiesOnly=yes root@h", false, "");
    // A here-document starts only where the shell starts one: not in a comment, a here-string or arithmetic.
    expect("true # <<X\nssh root@h\nX", true, "reads_ssh_config");
    expect("cat <<<x\nssh root@h\nx", true, "reads_ssh_config");
    expect("echo $((1<<X))\nssh root@h\nX", true, "reads_ssh_config");
    expect("((n = 1 << X))\nssh root@h\nX", true, "reads_ssh_config");
    expect("cat <<X\nssh root@h\nX\nls", false, "");  // a real one is still text
    // A comment's words are still read: an interactive zsh has comments off, and a backquote may close past a #.
    expect("echo hi # ; ssh root@h", true, "reads_ssh_config");
    expect("zsh -f -i -c 'true # ; ssh root@h'", true, "reads_ssh_config");
    expect("echo `true #`; ssh root@h", true, "reads_ssh_config");
    CHECK(kill_refusal("true # ; pkill -f nova-bus").has_value());
    expect("echo a#b; ssh root@h", true, "reads_ssh_config");  // # inside a word is no comment
    CHECK(kill_refusal("true # <<X\npkill -f nova-bus\nX").has_value());
    CHECK(kill_refusal("echo $((1<<X))\npkill -f nova-bus\nX").has_value());
    // The one-line fixes of the reader's list: bash -lc, sudo -s, `command -v` only as the command, ssh's % tokens,
    // an option's value is not the command (sudo -u u), a literal pid beside a pgrep.
    expect("bash -lc 'ssh root@h true'", true, "reads_ssh_config");
    expect("zsh -ec 'ssh root@h true'", true, "reads_ssh_config");
    expect("sudo -s ssh root@h", true, "reads_ssh_config");
    expect("ssh root@h command -v x", true, "reads_ssh_config");
    expect("ssh -F /dev/null -i %d/.ssh/rowan-pq -o IdentitiesOnly=yes root@h", true, "key_variable");
    CHECK(kill_refusal("sudo -u nova pkill -f nova-bus").has_value());
    CHECK(kill_refusal("sudo -s pkill -f nova-bus").has_value());
    CHECK(kill_refusal("kill 2781 $(pgrep -f nexus_rpc)").has_value());
    CHECK(kill_refusal("pgrep -f nexus_rpc | xargs kill 2781").has_value());
    // The kill guard refuses past the nesting bound on its own, reading no table.
    const std::string deep = nested("pkill -f nova-bus", 3);
    CHECK(kill_refusal(deep).has_value() && !kill_refusal(deep)->too_deep);  // read, and refused for its hits
    int reads = 0;
    const auto counted = [&]() {
        ++reads;
        return guards_cases::proc_table();
    };
    const auto bounded = nexus::guards::nexus_kill_refusal(deep, counted, guards_cases::kServer, guards_cases::kHarness, 2);
    CHECK(bounded.has_value() && bounded->too_deep && bounded->hits.empty() && reads == 0);
    CHECK(!nexus::guards::nexus_kill_refusal(nested("echo ok", 1), counted, guards_cases::kServer, guards_cases::kHarness, 2));
}

/** The delta read's cases (2026-12-22, second read), each refused. */
void test_delta_reader_cases() {
    const std::string ok_ssh = "ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes";
    // 1. An escaped quote does not close a double-quoted string, and $'...' is a quote whose \' does not close it.
    expect("git commit -m \"say \\\"hi\\\"\"; ssh root@h", true, "reads_ssh_config");
    CHECK(kill_refusal("echo \"\\\"\" ; pkill -f nova-bus #\"").has_value());
    expect("echo $'\\'' ; ssh root@h #'", true, "reads_ssh_config");
    CHECK(kill_refusal("echo $'\\'' ; pkill -f nova-bus #'").has_value());
    expect("$'\\x73sh' root@h", true, "reads_ssh_config");      // $'...' escapes spell the program
    expect("$'\\163\\163h' root@h", true, "reads_ssh_config");
    expect("$\"ssh\" root@h", true, "reads_ssh_config");        // $"..." is the text it quotes
    expect("git commit -m \"a \\\"b\\\" c\" && " + ok_ssh + " root@h", false, "");
    expect("echo $'it\\'s' && " + ok_ssh + " root@h", false, "");
    {
        const auto w = nexus::guards::simple_commands("x \"a\\\"b\\\\\" $'c\\'d\\n' \"\\$e\"");
        CHECK(w.size() == 1 && w[0].words.size() == 4);
        CHECK(w.size() == 1 && w[0].words.size() == 4 && w[0].words[1] == "a\"b\\" && w[0].words[2] == "c'd\n" &&
              w[0].words[3] == "\\$e");
    }
    // 2. The kill guard reads past keywords and assignments, as the ssh guard does (one function for both).
    for (const char* command : {"for i in 1; do pkill -f nova-bus; done", "if pkill -f nova-bus; then :; fi",
                                "while pkill -f nova-bus; do :; done", "! pkill -f nova-bus", "{ pkill -f nova-bus; }",
                                "X=1 pkill -f nova-bus", "X=1 Y=2 sudo -u nova pkill -f nova-bus",
                                "if true; then pkill -f nova-bus; fi"}) {
        CHECK_DETAIL(kill_refusal(command).has_value(), std::string("refused: ") + command);
    }
    CHECK(!kill_refusal("for i in 1; do pkill git; done").has_value());  // the AI's own still go
    // 3. A comment read as words sets nothing the shell does not: the line is judged with comments dropped too.
    const std::string compliant = "GIT_SSH_COMMAND=\"" + ok_ssh + "\"";
    expect("# ; export " + compliant + "\ngit push git@github.com:o/r.git", true, "");
    expect("true # ; export " + compliant + "\ngit push git@github.com:o/r.git", true, "");
    expect("export " + compliant + "\ngit push git@github.com:o/r.git", false, "");  // set for real, it goes
    expect("S=(ssh root@h) # S=(" + ok_ssh + ")\n\"${S[@]}\" true", true, "");
    expect("# ; unset GIT_SSH_COMMAND\nexport " + compliant + "; git push git@github.com:o/r.git", false, "");
    CHECK(nexus::guards::without_comments("a # b\nc '#x' \"#y\" d#e # f") == "a \nc '#x' \"#y\" d#e ");
    // 4. A here-document's delimiter is its whole word: a line spelling only its name does not close it.
    expect("cat <<X-Y\nX-Y\nssh root@h\nX", true, "reads_ssh_config");
    expect("cat <<\"X\"Y\nXY\nssh root@h\nX", true, "reads_ssh_config");
    expect("cat <<X.Y\nX.Y\nssh root@h\nX", true, "reads_ssh_config");
    CHECK(kill_refusal("cat <<X-Y\nX-Y\npkill -f nova-bus\nX").has_value());
    expect("cat <<X-Y\nssh root@h\nX\nX-Y\nls", false, "");  // the body, to its own delimiter, is text
    expect("cat <<\\EOF\nssh root@h\nEOF\nls", false, "");
    expect("cat <<'E O'\nssh root@h\nE O\nls", false, "");
    // 5. builtin, noglob, coproc, function, time -p, timeout -s, and bash -c with options after -c.
    for (const std::string& command : std::vector<std::string>{
             "builtin exec ssh root@h", "noglob ssh root@h", "nocorrect ssh root@h", "coproc ssh root@h",
             "coproc S { ssh root@h; }", "function f { ssh root@h; }", "time -p ssh root@h",
             "timeout -s KILL 5 ssh root@h", "bash -c -- 'ssh root@h'", "bash -c -e 'ssh root@h'",
             "bash -c -o pipefail 'ssh root@h'", "bash -c +e 'ssh root@h'", "bash -c - 'ssh root@h'"}) {
        expect(command, true, "reads_ssh_config");
    }
    expect("time -p " + ok_ssh + " root@h", false, "");
    CHECK(kill_refusal("builtin kill -9 76322").has_value());
    CHECK(kill_refusal("noglob pkill -f nova-bus").has_value());
    CHECK(kill_refusal("time -p pkill -f nova-bus").has_value());
    CHECK(kill_refusal("timeout -s KILL 5 pkill -f nova-bus").has_value());
    CHECK(kill_refusal("function f { pkill -f nova-bus; }").has_value());
    CHECK(kill_refusal("coproc pkill -f nova-bus").has_value());
}

/** One very long line and one very deep line: an answer, and the right one, with no crash. */
void test_very_long_and_very_deep_lines() {
    const std::string mb(1 << 20, 'x');
    expect("ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@h " + mb, false, "");
    expect("echo " + mb + "; ssh root@h", true, "reads_ssh_config");
    expect("echo '" + mb + "' <<EOF\n" + mb + "\nEOF\nssh root@h", true, "reads_ssh_config");
    CHECK(kill_refusal("echo " + mb + "; pkill -f nova-bus").has_value());
    CHECK(!kill_refusal("echo " + mb).has_value());
    // Deep: a hundred thousand evals, parentheses and substitutions.
    std::string evals;
    for (int i = 0; i < 100000; ++i) evals += "eval ";
    const auto r = ssh_refusal(evals + "ssh root@h");
    CHECK(r && r->frames.size() == 1 && chain_of(r) == "too_deep");
    const std::string parens = std::string(100000, '(') + "ssh root@h" + std::string(100000, ')');
    expect(parens, true, "reads_ssh_config");
    CHECK(kill_refusal(std::string(100000, '(') + "pkill -f nova-bus" + std::string(100000, ')')).has_value());
    std::string subs;
    for (int i = 0; i < 100000; ++i) subs += "$(";
    expect("echo \"" + subs + "ssh root@h" + std::string(100000, ')') + "\"", true, "");
    (void)kill_refusal("echo \"" + subs + "pkill -f nova-bus" + std::string(100000, ')') + "\"");
}

/** The readers' cases of 24 December: what a crafted line may cost the server, and how a line is read. */
void test_landing_reader_cases() {
    namespace g = nexus::guards;
    g::JudgeReads reads;
    reads.home = "/Users/p";
    reads.fallback_cwd = "/Users/p";
    reads.server = 100;
    reads.harness = 200;
    reads.table = [](std::vector<g::ProcRow>& rows, std::string&) {
        rows = {{1, 0, "launchd", "/sbin/launchd"},         {50, 1, "zsh", "-zsh"},
                {90, 50, "core", "/opt/n/core run"},        {100, 90, "core", "/opt/n/core app server R B"},
                {200, 100, "claude", "claude --a"},         {300, 100, "codex", std::string("codex \xff ") + std::string(900, 'k')},
                {301, 100, "codex", "codex 2"},             {302, 100, "codex", "codex 3"}};
        return true;
    };
    reads.allow_text = [](std::optional<std::string>&, std::string&) { return true; };
    const auto judge = [&](const std::string& c) { return g::judge_tool_call({"Bash", c, ""}, {true, true}, reads); };
    using Kind = g::Judgement::Kind;
    // Variables that multiply: refused as one that cannot be checked, never expanded whole.
    std::string bomb = "A=xxxxxxxx\n";
    for (char v = 'B'; v < 'L'; ++v) {
        bomb += std::string("for ") + v + " in ";
        for (int i = 0; i < 100; ++i) bomb += std::string("$") + static_cast<char>(v - 1);
        bomb += "\n";
    }
    CHECK(judge(bomb + "echo $K").kind == Kind::unchecked);
    // Patterns that cost the C library memory or stack.
    CHECK(judge("pkill '(((a{255}){255}){255}){255}'").kind == Kind::unchecked);
    CHECK(judge("pkill '" + std::string(5000, '(') + "'").kind == Kind::unchecked);
    CHECK(judge("pkill -f '(codex|claude) [0-9]{1,3}'").kind == Kind::kill);
    // A closing quote is no escape's operand, and $$ opens no string.
    CHECK(judge("echo $'\\c'; ssh root@h; echo ''").kind == Kind::ssh_identity);
    CHECK(judge("echo $'\\c'; pkill -f codex; echo ''").kind == Kind::kill);
    CHECK(judge("echo $$'\\'; pkill -f codex #'").kind == Kind::unchecked);
    CHECK(judge("echo $$'a\\'b'; ssh root@h; echo '").kind == Kind::unchecked);
    CHECK(judge("echo $$ > pid").kind == Kind::allow);
    CHECK(judge("env a.b=1 pkill -f codex").kind == Kind::kill);
    CHECK(judge("env C=2 a.b=1 D=3 pkill -f codex").kind == Kind::kill);
    CHECK(judge("env C=2 a.b=1 ssh root@h").kind == Kind::ssh_identity);
    CHECK(judge("echo $'\\c\\''; ssh root@h; echo 'x'").kind == Kind::ssh_identity);
    CHECK(judge("pkill 'a{32767}{32767}'").kind == Kind::unchecked);
    CHECK(judge("pkill '(" + std::string(900, 'a') + "){255}{255}'").kind == Kind::unchecked);
    CHECK(judge("pkill 'a" + std::string(40, '+') + "'").kind == Kind::unchecked);
    CHECK(judge("pkill '(a?){120}{150}'").kind == Kind::unchecked);
    CHECK(judge("pkill -f '[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}'").kind == Kind::allow);
    CHECK(judge("pkill -f '(codex|claude)+ .*[^]x]{2,}'").kind != Kind::unchecked);
    CHECK(judge("pkill '[[:alpha:][](a{255}){255}{255}x]'").kind == Kind::unchecked);
    CHECK(judge("pkill '[[.a.][](a{255}){255}{255}x]'").kind == Kind::unchecked);
    CHECK(judge("pkill '[[=a=][](a{255}){255}{255}x]'").kind == Kind::unchecked);
    CHECK(judge("pkill '[[:alpha:]](a{100}){100}'").kind == Kind::unchecked);
    CHECK(judge("pkill -f '[[:alpha:]]+'").kind != Kind::unchecked);
    CHECK(judge("pkill -f '[[:alpha:][:digit:]_]{2,8}x'").kind != Kind::unchecked);
    CHECK(judge("sudo -nu root pkill -f codex").kind == Kind::kill);
    CHECK(judge("pgrep -f codex | xargs -iP kill P").kind == Kind::kill);
    CHECK(judge("pgrep -f codex | xargs -JP kill P").kind == Kind::kill);
    CHECK(judge("pgrep -f codex | xargs -J % kill %").kind == Kind::kill);
    CHECK(judge("pgrep -f codex | xargs -0n 1 kill").kind == Kind::kill);
    CHECK(judge("sudo -nuroot pkill -f codex").kind == Kind::kill);
    CHECK(judge("sudo -R / pkill -f codex").kind == Kind::kill);
    CHECK(judge("sudo -n --chroot / pkill -f codex").kind == Kind::kill);
    CHECK(judge("sudo A=1 -n pkill -f codex").kind == Kind::kill);
    CHECK(judge("sudo A=1 -u root b.c=2 ssh root@h").kind == Kind::ssh_identity);
    CHECK(judge("pkill '(a*)*\\1'").kind == Kind::unchecked);
    CHECK(judge("env a.b=1 ssh root@h").kind == Kind::ssh_identity);
    // Lines inside the line that its shell runs: a here-document's substitutions when its delimiter has no quote, its whole
    // body when a shell reads it, sh -c's and eval's words, env -S's. A body that is data stays data.
    for (const auto& [text, kind] : std::vector<std::pair<std::string, Kind>>{{"pkill -f codex", Kind::kill}, {"ssh root@h", Kind::ssh_identity}}) {
        for (const std::string& line : std::vector<std::string>{
                 "cat <<EOF\n$(" + text + ")\nEOF", "cat <<EOF\nx `" + text + "` y\nEOF", "cat <<-EOF\n\t$(echo $(" + text + "))\n\tEOF\nls",
                 "cat <<A <<B\n$(" + text + ")\nA\nb\nB", "cat <<EOF\n$(" + text, "bash <<EOF\n" + text + "\nEOF",
                 "bash -s x <<'EOF'\n" + text + "\nEOF", "cat <<'EOF' | sudo sh\n" + text + "\nEOF", "sh /dev/stdin <<'EOF'\n" + text + "\nEOF",
                 "bash -c '" + text + "'", "bash -lc '" + text + "'", "sh -c -o errexit '" + text + "' x", "zsh -c \"bash -c '" + text + "'\"",
                 "eval '" + text + "'", "eval " + text, "sudo -n bash -c '" + text + "'", "env -S '" + text + "'",
                 "env -iS '" + text + "'", "env --split-string='" + text + "'", "/usr/bin/env -S" + g::quoted_line({text}, 0),
                 "echo $[1<<A]\n" + text + "\nA", "echo $[ (2<<A) + [3] ]; " + text,
                 "sudo --made-up v " + text, "time -o f " + text, "time -f %e " + text, "xargs --process-slot-var N " + text,
                 "sudo --made-up v -n " + text, "nice --made-up v env X=1 " + text, "timeout --made-up v 5 " + text}) {
            CHECK_DETAIL(judge(line).kind == kind, line);
        }
        for (const std::string& line : std::vector<std::string>{
                 "bash -O extglob -c '" + text + "'", "zsh --emulate sh -c '" + text + "'", "bash 2>/dev/null -c '" + text + "'",
                 "bash -c 2>/dev/null '" + text + "'", "bash <<'EOF' > out.log\n" + text + "\nEOF",
                 "bash 2>&1 <<'EOF'\n" + text + "\nEOF", "bash > out.log 2> err <<'EOF'\n" + text + "\nEOF",
                 "env -S'" + text + "' bash", "env --split-string='" + text + "' sh", "env X=1 env -S '" + text + "'",
                 "cat <<EOF\n$(echo \")\"; " + text + ")\nEOF", "bash <<< '" + text + "'", "cat <<< '" + text + "' | bash",
                 "eval -- '" + text + "'", ". /dev/stdin <<'EOF'\n" + text + "\nEOF", "command -v bash; bash <<'EOF'\n" + text + "\nEOF",
                 "echo \\>& " + text, "echo '>'& " + text, "ls 2>&1; " + text, "ls >& f; " + text, "ls &> f; " + text, "ls & " + text,
                 "grep x <<< \"$(" + text + ")\"", "cat <<< \"`" + text + "`\"", "bash -ceuo pipefail '" + text + "'",
                 "bash &> out.log <<'EOF'\n" + text + "\nEOF", "bash >| out.log <<'EOF'\n" + text + "\nEOF",
                 "bash -s -- -c x <<'EOF'\n" + text + "\nEOF", "cat <<'EOF' | tee x | bash\n" + text + "\nEOF"}) {
            CHECK_DETAIL(judge(line).kind == kind, line);
        }
        for (const std::string& line : std::vector<std::string>{
                 "command -v bash; cat > run.sh <<'EOF'\n" + text + "\nEOF", "bash --version; cat > run.sh <<'EOF'\n" + text + "\nEOF",
                 "command -v bash <<'EOF'\n" + text + "\nEOF", "cat > run.sh <<'EOF' || bash\n" + text + "\nEOF",
                 "cat > run.sh <<'EOF'; ls | bash\n" + text + "\nEOF",
                 "# cost $[5\ncat > x <<'EOF'\n" + text + "\nEOF", "cat <<< '" + text + "'", "bash run.sh > log <<< '" + text + "'"}) {
            CHECK_DETAIL(judge(line).kind == Kind::allow, line);
        }
        for (const std::string& line : std::vector<std::string>{"cat <<'EOF'\n$(" + text + ")\nEOF", "cat <<EOF\n" + text + "\nEOF",
                                        "cat <<\\EOF\n`" + text + "`\nEOF", "cat <<EOF\n\\$(" + text + ")\nEOF",
                                        "bash script.sh <<EOF\n" + text + "\nEOF"}) {
            CHECK_DETAIL(judge(line).kind == Kind::allow, line);
        }
    }
    // Words after a known option are not taken for a program.
    for (const char* line : {"find . | xargs -0 grep ssh", "ls | xargs -n1 grep ssh", "nice -10 grep ssh notes", "sudo -n grep pkill f",
                             "time -p grep ssh notes", "bash -c 'echo ssh'", "bash build.sh", "env -i PATH=/bin ls"}) {
        CHECK_DETAIL(judge(line).kind == Kind::allow, line);
    }
    // A fed script has the environment the line gives its shell, and this shell's variables only where they are put in it.
    const std::string key = "-F /dev/null -i ~/.ssh/rowan -o IdentitiesOnly=yes";
    CHECK(judge("GIT_SSH_COMMAND='ssh " + key + "' bash <<'EOF'\ngit push origin main\nEOF").kind == Kind::allow);
    CHECK(judge("bash <<'EOF'\ngit push git@h:o/r.git main\nEOF").kind == Kind::ssh_identity);
    CHECK(judge("K='" + key + "'; bash <<'EOF'\nssh $K root@h\nEOF").kind == Kind::ssh_identity);
    CHECK(judge("K='" + key + "'; bash <<EOF\nssh $K root@h\nEOF").kind == Kind::allow);
    CHECK(judge("cat <<'EOF' | bash\nK='" + key + "'\nssh $K root@h\nEOF").kind == Kind::allow);
    // A redirection is no operand, pattern or pid, however it is joined to one.
    for (const char* line : {"git push &>/dev/null", "git push >/dev/null", "git push > /dev/null 2>&1", "git push 2>/dev/null",
                             "git push>/dev/null"}) {
        CHECK_DETAIL(judge(line).kind == Kind::ssh_identity, line);
    }
    for (const char* line : {"pkill -f codex&>/dev/null", "pkill -f codex>/dev/null", "kill 90&>/dev/null", "kill 90 >/dev/null",
                             "kill -9 90 2>/dev/null", "cat <<'EOF' |& bash\npkill -f codex\nEOF"}) {
        CHECK_DETAIL(judge(line).kind == Kind::kill, line);
    }
    CHECK(judge("git status >/dev/null 2>&1").kind == Kind::allow);
    CHECK(judge("echo \"\">f; ''>f; &>f").kind == Kind::allow);
    CHECK(judge("echo a>b; [ 1 -lt 2 ] && echo $((3>2))").kind == Kind::allow);
    // However it is nested, a line costs a bounded amount of reading, and one past it is refused.
    std::string chain;
    for (int i = 0; i < 250; ++i) chain += "env -S x ";
    CHECK(judge(chain + "ls " + std::string(100000, 'y')).kind != Kind::allow);
    std::string shells;
    for (int i = 0; i < 3000; ++i) shells += "bash | ";
    CHECK(judge("cat <<'EOF' | " + shells + "cat\n" + std::string(100000, 'y') + "\nEOF").kind == Kind::allow);
    std::string strings;  // a here-string to each of eleven thousand commands: looked at once each
    for (int i = 0; i < 11000; ++i) strings += "cat <<<a|";
    CHECK(judge(strings + "cat").kind == Kind::allow);
    std::string deep = "ssh root@h";
    for (int i = 0; i < 14; ++i) deep = "bash -c " + g::quoted_line({"echo \"$(" + deep + ")\""}, 0);
    CHECK(judge(deep).kind != Kind::allow);
    std::string wide;
    for (int i = 0; i < 3000; ++i) wide += "eval x;";
    CHECK(judge(wide + "ls ssh").kind != Kind::allow);  // too many to read: refused, never let through unread
    // The supervisor above the server is nexus's; the shell above that is not.
    CHECK(judge("kill 90").kind == Kind::kill);
    CHECK(judge("kill 50").kind == Kind::allow);
    // The answer says how many, and names three, each cut and valid text, whatever the table held.
    const auto many = judge("pkill -f .");
    CHECK(many.kind == Kind::kill && many.json.find("\"count\":6") != std::string::npos);
    CHECK(many.json.find("codex 3") == std::string::npos && many.json.size() < 1000);
    const auto raw = judge("pkill -f codex");
    CHECK(raw.json.find('\xff') == std::string::npos && raw.json.find("\\ufffd") != std::string::npos);
}

/** One tool call judged by both guards, in v1's order, every read a fake. */
void test_judge() {
    using nexus::guards::Judgement;
    nexus::guards::JudgeReads reads;
    reads.home = guards_cases::kHome;
    reads.fallback_cwd = guards_cases::kCwd;
    reads.server = guards_cases::kServer;
    reads.harness = guards_cases::kHarness;
    int table_reads = 0;
    bool table_ok = true;
    std::optional<std::string> allow;
    bool allow_ok = true;
    reads.table = [&](std::vector<ProcRow>& rows, std::string& why) {
        ++table_reads;
        if (!table_ok) {
            why = "process_table";
            return false;
        }
        rows = guards_cases::proc_table();
        return true;
    };
    reads.allow_text = [&](std::optional<std::string>& out, std::string& why) {
        if (!allow_ok) {
            why = "allow_list_read";
            return false;
        }
        out = allow;
        return true;
    };
    const nexus::guards::GuardRules both{true, true};
    const auto judge = [&](const std::string& command, const std::string& tool = "Bash", std::string cwd = "") {
        return nexus::guards::judge_tool_call({tool, command, std::move(cwd)}, both, reads);
    };
    CHECK(judge("ls").kind == Judgement::Kind::allow);
    CHECK(table_reads == 0);
    CHECK(judge("ssh root@h").kind == Judgement::Kind::ssh_identity);
    CHECK(judge("pkill -f nova-bus").kind == Judgement::Kind::kill);
    // v1's order: the kill rule first.
    CHECK(judge("pkill -f nova-bus; ssh root@h").kind == Judgement::Kind::kill);
    CHECK(judge("ssh root@h", "Write").kind == Judgement::Kind::allow);
    CHECK(nexus::guards::judge_tool_call({"Bash", std::nullopt, ""}, both, reads).kind == Judgement::Kind::allow);
    // The hook's cwd, else the seat's: a key named from ~/.ssh.
    CHECK(judge("ssh -F /dev/null -i id_ed25519 -o IdentitiesOnly=yes root@h", "Bash", "/Users/p/.ssh").kind ==
          Judgement::Kind::ssh_identity);
    // A rule off reads nothing for it.
    CHECK(nexus::guards::judge_tool_call({"Bash", std::string("ssh root@h"), ""}, {true, false}, reads).kind ==
          Judgement::Kind::allow);
    CHECK(nexus::guards::judge_tool_call({"Bash", std::string("pkill -f nova-bus"), ""}, {false, true}, reads).kind ==
          Judgement::Kind::allow);
    // What does not read is refused, with its cause.
    table_ok = false;
    const auto t = judge("pkill -f x");
    CHECK(t.kind == Judgement::Kind::unchecked && t.cause == "process_table");
    table_ok = true;
    allow = std::string("not json");
    const auto a = judge("ssh -F /dev/null -i ~/.ssh/rowan -o IdentitiesOnly=yes root@h");
    CHECK(a.kind == Judgement::Kind::unchecked && a.cause == "allow_list_shape");
    allow = std::string("{\"allow\": [\"person-pq\"]}");
    CHECK(judge("ssh -F /dev/null -i ~/.ssh/person-pq -o IdentitiesOnly=yes root@h").kind == Judgement::Kind::allow);
    CHECK(judge("ssh -F /dev/null -i ~/.ssh/rowan -o IdentitiesOnly=yes root@h").kind == Judgement::Kind::ssh_identity);
    allow.reset();
    allow_ok = false;
    const auto r = judge("ssh root@h");
    CHECK(r.kind == Judgement::Kind::unchecked && r.cause == "allow_list_read");
    CHECK(judge("ls").kind == Judgement::Kind::allow);  // read only for a command that could reach ssh
    allow_ok = true;
    // The job's payload, both ways; a payload that does not read is unchecked.
    for (const auto& j : {Judgement{}, Judgement{Judgement::Kind::kill, "{\"shown\":[]}", ""},
                          Judgement{Judgement::Kind::ssh_identity, "{\"frames\":[]}", ""},
                          Judgement{Judgement::Kind::unchecked, "", "timeout"}}) {
        const auto back = nexus::guards::decode_judgement(nexus::guards::encode_judgement(j));
        CHECK(back.kind == j.kind && back.json == j.json && back.cause == j.cause);
    }
    for (const char* bad : {"", "allow\nx", "kill", "kill\n", "maybe\n{}", "unchecked\n"}) {
        CHECK(nexus::guards::decode_judgement(bad).kind == Judgement::Kind::unchecked);
    }
}

void test_json_for_the_words() {
    const auto r = ssh_refusal("ssh -F /dev/null -i ~/.ssh/id_ed25519 -o IdentitiesOnly=yes 'root@h\"x\\y'");
    CHECK(r.has_value());
    if (r) {
        const std::string j = nexus::guards::to_json(*r);
        CHECK_DETAIL(j.find(R"({"frames":[{"shown":["ssh","-F","/dev/null","-i","~/.ssh/id_ed25519","-o",)"
                            R"("IdentitiesOnly=yes","root@h\"x\\y"],"chain":[{"code":"key_person",)"
                            R"("key":"~/.ssh/id_ed25519"}]}],"allow":["rowan-pq",)") == 0,
                     j);
    }
    const KillRefusal k{{"pkill", "a\tb"}, {{5, 1, "n", "line\nnext \x01"}}};
    CHECK(nexus::guards::to_json(k) == R"({"shown":["pkill","a\tb"],"count":1,"hits":[{"pid":5,"args":"line\nnext \u0001"}]})");
}

/** Every text, however broken, gets an answer and never a crash: a seeded walk over shell's own characters. */
void test_arbitrary_text_never_breaks_the_guards() {
    static const std::string kAlphabet = "ssh git kill pkill rsync scp -F -i -o -A -J =$(){}[]`'\"\\;&|<>\n\t #*@:/.~_HOME01";
    std::uint64_t state = 0x9e3779b97f4a7c15ULL;
    const auto next = [&]() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    };
    int refused = 0;
    for (int n = 0; n < 4000; ++n) {
        std::string line;
        const size_t len = next() % 96;
        for (size_t i = 0; i < len; ++i) {
            if (next() % 4 == 0) {
                static const char* kWords[] = {"ssh ", "git push ", "kill -9 ", "pkill -f ", "rsync -e ", "<<EOF\n",
                                               "$(", "S=(", "export ", "cd ~/.ssh;", "-o ProxyCommand=", "xargs "};
                line += kWords[next() % (sizeof(kWords) / sizeof(kWords[0]))];
            } else {
                line += kAlphabet[next() % kAlphabet.size()];
            }
        }
        // A line the guards say they cannot check (an exception, which judge_tool_call answers with a refusal) is an
        // answer too, and the same each time.
        std::optional<nexus::guards::SshRefusal> a;
        std::optional<nexus::guards::SshRefusal> b;
        int unchecked = 0;
        for (auto* r : {&a, &b}) {
            try {
                *r = ssh_refusal(line);
                (void)kill_refusal(line);
            } catch (const std::logic_error&) {
                ++unchecked;
            }
        }
        CHECK_DETAIL(unchecked != 1, line);
        if (unchecked != 0) continue;
        CHECK_DETAIL(a.has_value() == b.has_value() && chain_of(a) == chain_of(b), line);
        if (a) {
            ++refused;
            CHECK_DETAIL(!a->frames.empty() && !a->frames.back().chain.empty(), line);
        }
    }
    CHECK(refused > 0);
}

}  // namespace

int main() {
    test_v1_ssh_cases();
    test_shell_forms();
    test_proxy_command_refusal_is_whole_inside();
    test_reasons_carry_their_values();
    test_allow_list_is_configuration();
    test_allow_list_read_only_when_ssh_is_possible();
    test_link_to_person_key_refused_where_it_lands();
    test_tokenizer_and_paths();
    test_nexus_own_processes();
    test_the_night_pkill_is_refused();
    test_own_processes_only_go();
    test_every_way_to_name_a_driver_is_refused();
    test_table_read_only_for_a_kill();
    test_pattern_that_does_not_compile_is_text();
    test_nesting_past_the_bound_is_refused();
    test_cold_reader_cases();
    test_judge();
    test_landing_reader_cases();
    test_delta_reader_cases();
    test_very_long_and_very_deep_lines();
    test_json_for_the_words();
    test_arbitrary_text_never_breaks_the_guards();
    return guards_check::finish("app_guards_test");
}
