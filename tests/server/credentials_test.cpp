// The credential choice (policy/rules/server/credentials.star through src/server/credentials.h): which GitHub login
// and ssh key an AI's call runs on, the grants, the strict read of credentials.json, show, and the log line. Unit:
// the packaged server rules, run by the policy host in this process; no time, sockets, network or files.
// `credentials_test file` is the functional part: readCredentialsFile on real files in the working directory.
#include "policy/host.h"
#include "server/credentials.h"
#include "refusal_cases.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

using nexus::server::CredentialAnswer;
using nexus::server::CredentialAsk;

int failures = 0;

void check(bool ok, const std::string& what, const std::string& got = {}) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "FAIL %s%s%s\n", what.c_str(), got.empty() ? "" : ": ", got.c_str());
}

const std::string kSample = R"({
  "logins": {
    "rowan-claude": {"account": "rowan-claude", "secret": "ROWAN_GH_TOKEN"},
    "stella-bot": {"account": "stella-bot", "secret": "STELLA_GH_TOKEN"}
  },
  "identities": {
    "fleet": {"secret": "NEXUS_FLEET_SSH_KEY", "user": "nova", "hosts": ["*.tailbd3740.ts.net", "hetzner2", "intel"]},
    "bench": {"secret": "STELLA_BENCH_KEY", "user": "nova", "hosts": ["hetzner2"]}
  },
  "default": {"github": "rowan-claude", "ssh": ["fleet"], "repos": {"robotgamedevelopers/*": "read"}, "hosts": ["hetzner2"]},
  "ais": {
    "stella": {"github": "stella-bot", "ssh": ["bench"], "repos": {"robotgamedevelopers/nexus": "write"}, "hosts": ["hetzner2", "intel"]},
    "emma": {"repos": {}},
    "johnny": {"hosts": []}
  }
})";

// The sample with no default login (the Go draft's c.Default.GitHub = "").
std::string noDefaultLogin() {
    std::string s = kSample;
    const std::string with = R"("default": {"github": "rowan-claude", )";
    s.replace(s.find(with), with.size(), R"("default": {)");
    return s;
}

nexus::policy::Host* host = nullptr;
const std::string kBundle = "no-such-bundle.json"; // none applied: the rules this build packages

CredentialAnswer call(const std::string& text, const std::string& op, const std::string& ai, bool admin,
    const std::string& target, bool write = false, bool present = true) {
    return nexus::server::decideCredential(*host, kBundle, CredentialAsk{op, ai, admin, target, write}, text, present);
}

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

std::string said(const CredentialAnswer& a) { return a.outcome + " " + a.name + " " + a.from + " " + a.why; }

void gitHubIsOwnThenDefaultThenRefused() {
    // The admin passes every grant, so these are the login alone.
    auto a = call(kSample, "github", "stella", true, "robotgamedevelopers/nexus");
    check(a.ran() && a.kind == "github" && a.name == "stella-bot" && a.from == "ai" && a.secret == "STELLA_GH_TOKEN",
        "stella runs on her own login", said(a));
    // Several AIs share the default; an AI with no entry at all is on it too.
    for (const char* ai : {"emma", "aurora"}) {
        a = call(kSample, "github", ai, true, "robotgamedevelopers/nexus");
        check(a.ran() && a.name == "rowan-claude" && a.account == "rowan-claude" && a.from == "default",
            std::string(ai) + " runs on the default", said(a));
    }
    a = call(noDefaultLogin(), "github", "emma", true, "robotgamedevelopers/nexus");
    check(a.outcome == "refused-credential" && has(a.why, "CREDENTIALS REFUSED") &&
        has(a.why, "set ais.emma.github or default.github"), "no login is a loud refusal naming the fix", said(a));
    // Stella keeps her own when the default is gone: never another AI's.
    a = call(noDefaultLogin(), "github", "stella", true, "robotgamedevelopers/nexus");
    check(a.ran() && a.name == "stella-bot", "stella without a default", said(a));
}

void emptyConfigurationRefusesEverything() {
    for (const bool present : {true, false}) {
        const std::string text = present ? "{}" : "";
        const std::string which = present ? "an empty file" : "no file";
        auto a = call(text, "github", "rowan", true, "robotgamedevelopers/nexus", true, present);
        check(a.outcome == "refused-credential", which + " refuses, never the person's own gh login", said(a));
        a = call(text, "ssh", "rowan", true, "hetzner2", false, present);
        check(a.outcome == "refused-credential", which + " refuses, never the person's own ssh keys", said(a));
        // The admin may reach everything (the refusal is for want of a credential, not of a grant); another AI not.
        a = call(text, "github", "stella", false, "robotgamedevelopers/nexus", false, present);
        check(a.outcome == "refused-grant" && has(a.why, "to default.repos in nexus-config/credentials.json") &&
                  has(a.why, "nexus_bus_send"), which + ": no grant refuses, naming who grants it and how to ask", said(a));
    }
}

void sshIsFirstOwnForTheHostThenDefaults() {
    struct Case { const char *ai, *host, *want, *from; };
    for (const Case& k : std::vector<Case>{
             {"stella", "hetzner2", "bench", "ai"},                       // her own is for it
             {"stella", "intel", "fleet", "default"},                     // her own is not: the default's
             {"stella", "captain.tailbd3740.ts.net", "fleet", "default"}, // a pattern
             {"emma", "hetzner2", "fleet", "default"}}) {
        const auto a = call(kSample, "ssh", k.ai, true, k.host);
        check(a.ran() && a.kind == "ssh" && a.name == k.want && a.from == k.from && a.account == "nova",
            std::string(k.ai) + " -> " + k.host, said(a));
    }
    auto a = call(kSample, "ssh", "emma", true, "github.com");
    check(a.outcome == "refused-credential" && has(a.why, "ais.emma.ssh or default.ssh"),
        "a host no identity is for is refused", said(a));
    a = call(kSample, "ssh", "emma", true, "-oProxyCommand=x");
    check(a.outcome == "refused-grant" && has(a.why, "is not a host name"), "an option as a host is refused", said(a));
    a = call(kSample, "ssh", "emma", true, "tailbd3740.ts.net");
    check(a.outcome == "refused-credential", "*.x is not x itself", said(a));
}

void hostPatterns() {
    const std::string text = R"({"identities": {
        "digit": {"secret": "K1", "user": "nova", "hosts": ["bench[0-9]"]},
        "one": {"secret": "K2", "user": "nova", "hosts": ["?ntel"]},
        "mid": {"secret": "K3", "user": "nova", "hosts": ["a*b*c"]}},
      "default": {"ssh": ["digit", "one", "mid"]}})";
    struct Case { const char *host, *want; };
    for (const Case& k : std::vector<Case>{{"bench7", "digit"}, {"intel", "one"}, {"xintel", ""}, {"benchx", ""},
             {"bench77", ""}, {"abc", "mid"}, {"axxbyyc", "mid"}, {"abcb", ""}, {"ab", ""}}) {
        const auto a = call(text, "ssh", "x", true, k.host);
        check(*k.want ? a.ran() && a.name == k.want : a.outcome == "refused-credential", std::string("pattern for ") + k.host,
            said(a));
    }
    for (const char* bad : {"[a", "a]b[", "[]", "[-a]", "[a-]", "a b", "h/1"}) {
        const auto a = call(std::string(R"({"identities": {"x": {"secret": "K", "user": "nova", "hosts": [")") + bad +
                R"("]}}})", "ssh", "x", true, "h1");
        check(a.outcome == "refused-config" && has(a.why, "is not a host name or pattern"),
            std::string("bad pattern ") + bad, said(a));
    }
}

void grantsAreOwnElseDefaultsAndAdminIsAll() {
    struct Repo { const char* ai; bool admin; const char* repo; bool write, allows; };
    for (const Repo& k : std::vector<Repo>{
             {"stella", false, "robotgamedevelopers/nexus", true, true},
             {"stella", false, "robotgamedevelopers/fixed", false, false}, // her own replace the default's read
             {"aurora", false, "robotgamedevelopers/fixed", false, true},  // the default's
             {"aurora", false, "robotgamedevelopers/fixed", true, false},
             {"aurora", false, "mas-bandwidth/rowan-new", false, false},
             {"emma", false, "robotgamedevelopers/nexus", false, false}, // her own {} grants nothing
             {"rowan", true, "mas-bandwidth/anything", true, true}}) {
        const auto a = call(kSample, "github", k.ai, k.admin, k.repo, k.write);
        const std::string what = std::string(k.ai) + " " + k.repo + (k.write ? " write" : " read");
        check(k.allows ? a.ran() : a.outcome == "refused-grant" && has(a.why, "grants it by adding"), what, said(a));
    }
    auto a = call(kSample, "github", "emma", false, "robotgamedevelopers/nexus");
    check(has(a.why, "ais.emma.repos"), "the refusal names the AI's own grant", said(a));
    a = call(kSample, "github", "aurora", false, "not-a-repo");
    check(a.outcome == "refused-grant" && has(a.why, "is not a repository"), "a malformed repository", said(a));
    struct HostCase { const char* ai; bool admin; const char* host; bool allows; };
    for (const HostCase& k : std::vector<HostCase>{
             {"stella", false, "intel", true},
             {"aurora", false, "hetzner2", true},
             {"aurora", false, "intel", false},
             {"johnny", false, "hetzner2", false}, // his own [] reaches nothing
             {"rowan", true, "anything", true}}) {
        const auto b = call(kSample, "ssh", k.ai, k.admin, k.host);
        check((b.outcome != "refused-grant") == k.allows, std::string(k.ai) + " reaches " + k.host, said(b));
    }
}

void parseRefusesATypo() {
    for (const auto& [what, raw] : std::vector<std::pair<std::string, std::string>>{
             {"unknown login", R"({"logins": {}, "default": {"github": "rowan-claud"}})"},
             {"unknown identity", R"({"default": {"ssh": ["flet"]}})"},
             {"unknown field", R"({"default": {"gh": "x"}})"},
             {"unknown top field", R"({"defaults": {}})"},
             {"a value as key", R"({"logins": {"x": {"account": "x", "secret": "ghp_abc-def"}}})"},
             {"level", R"({"default": {"repos": {"a/b": "admin"}}})"},
             {"repo pattern", R"({"default": {"repos": {"a/b/c": "read"}}})"},
             {"no hosts", R"({"identities": {"x": {"secret": "K", "user": "nova", "hosts": []}}})"},
             {"per-repo login", R"({"default": {"github": {"robotgamedevelopers": "x"}}})"},
             {"two values", "{} {}"},
             {"not an object", "[]"},
             {"not JSON", "{"},
             {"a key twice", R"({"default": {"github": "a"}, "default": {}})"},
             {"a key twice, deep", R"({"logins": {"x": {"account": "x", "account": "y", "secret": "K"}}})"},
             {"a null", R"({"default": {"github": null}})"},
             {"an AI's bad name", R"({"ais": {"-x": {}}})"},
             {"ssh not a list", R"({"default": {"ssh": "fleet"}})"}}) {
        const auto a = call(raw, "github", "x", true, "a/b");
        check(a.outcome == "refused-config" && has(a.why, "CREDENTIALS REFUSED: credentials.json"), what + ": " + raw,
            said(a));
    }
    auto a = call(R"({"default": {"github": "rowan-claud"}, "logins": {}})", "github", "x", true, "a/b");
    check(has(a.why, "default.github names \"rowan-claud\""), "the error names the place", said(a));
    a = call(R"({"default": {"gh": "x"}})", "github", "x", true, "a/b");
    check(has(a.why, "default: unknown field \"gh\""), "an unknown field is named", said(a));
}

void logLineIsNamesOnly() {
    auto a = call(kSample, "github", "stella", false, "robotgamedevelopers/nexus", true);
    check(a.line == "credentials github ai=stella target=robotgamedevelopers/nexus ran github=stella-bot "
                    "account=stella-bot key=STELLA_GH_TOKEN from=ai", "the line of a call that runs", a.line);
    a = call(kSample, "ssh", "emma", false, "bad\nhost");
    check(a.outcome == "refused-grant" && a.line.find('\n') == std::string::npos && has(a.line, "target=\"bad\\nhost\""),
        "a refusal's line is one line, the target quoted", a.line);
}

void show() {
    std::string why;
    const std::map<std::string, bool> ais{{"rowan", true}, {"stella", false}, {"emma", false}, {"aurora", false}};
    const auto out = nexus::server::showCredentials(*host, kBundle, kSample, true, ais, why);
    check(why.empty(), "show answers", why);
    for (const char* want : {
             "rowan (admin)\n  github=rowan-claude account=rowan-claude key=ROWAN_GH_TOKEN from=default\n",
             "stella\n  github=stella-bot account=stella-bot key=STELLA_GH_TOKEN from=ai\n  ssh=bench user=nova "
             "key=STELLA_BENCH_KEY from=ai for hetzner2\n  ssh=fleet",
             "  repos: robotgamedevelopers/nexus write (ais.stella.repos)\n",
             "emma\n", "  repos: none (ais.emma.repos)\n",
             "johnny (not in ais.json)\n",
             "aurora\n", "  repos: robotgamedevelopers/* read (default.repos)\n",
             "  repos: every repository, write (admin)\n  hosts: every host (admin)\n"}) {
        check(has(out, want), std::string("show has ") + want, out);
    }
    const auto none = nexus::server::showCredentials(*host, kBundle, noDefaultLogin(), true, {{"emma", false}}, why);
    check(has(none, "github: CREDENTIALS REFUSED: no GitHub login for emma"), "show names a missing login", none);
    const auto bad = nexus::server::showCredentials(*host, kBundle, "{", true, {{"emma", false}}, why);
    check(why.empty() && has(bad, "CREDENTIALS REFUSED: credentials.json is not JSON"), "show of a broken file", bad);
}

// A fleet's file decides within the policy host's budget (50,000 ticks a call, policy/native/src/lib.rs bounded): 40
// AIs, 20 logins, 20 identities of 5 patterns each, every AI with its own repos and hosts.
void largeFile() {
    std::string logins, idents, ais;
    for (int i = 0; i < 20; ++i) {
        const auto n = std::to_string(i);
        logins += (i ? "," : "") + std::string("\"l") + n + "\":{\"account\":\"acct-" + n + "\",\"secret\":\"GH_" + n + "\"}";
        idents += (i ? "," : "") + std::string("\"i") + n + "\":{\"secret\":\"KEY_" + n + "\",\"user\":\"nova\",\"hosts\":[" +
            "\"bench" + n + "\",\"*.zone" + n + ".ts.net\",\"w[0-9]" + n + "\",\"?ost" + n + "\",\"a*b" + n + "*c\"]}";
    }
    for (int i = 0; i < 40; ++i) {
        const auto n = std::to_string(i);
        ais += (i ? "," : "") + std::string("\"ai") + n + "\":{\"github\":\"l" + std::to_string(i % 20) +
            "\",\"ssh\":[\"i" + std::to_string(i % 20) + "\",\"i" + std::to_string((i + 1) % 20) +
            "\"],\"repos\":{\"robotgamedevelopers/nexus\":\"write\",\"robotgamedevelopers/*\":\"read\"},\"hosts\":[\"*\"]}";
    }
    const std::string text = "{\"logins\":{" + logins + "},\"identities\":{" + idents +
        "},\"default\":{\"github\":\"l0\",\"ssh\":[\"i0\",\"i1\",\"i2\",\"i3\"]},\"ais\":{" + ais + "}}";
    auto a = call(text, "ssh", "ai39", false, "host.zone2.ts.net");
    check(a.ran() && a.name == "i2" && a.from == "default", "a large file decides", said(a));
    a = call(text, "github", "ai7", false, "robotgamedevelopers/nexus", true);
    check(a.ran() && a.name == "l7" && a.from == "ai", "a large file decides a GitHub call", said(a));
    std::string why;
    std::map<std::string, bool> known;
    for (int i = 0; i < 40; ++i) known["ai" + std::to_string(i)] = i == 0;
    const auto out = nexus::server::showCredentials(*host, kBundle, text, true, known, why);
    check(why.empty() && has(out, "ai39\n  github=l19"), "a large file shows", why);
}

void secretNames() {
    using nexus::server::isSecretName;
    check(isSecretName("ROWAN_GH_TOKEN") && isSecretName("_k") && isSecretName(std::string(128, 'K')),
        "nova-secrets names");
    check(!isSecretName("") && !isSecretName("9K") && !isSecretName("ghp_abc-def") && !isSecretName("A B") &&
        !isSecretName(std::string(129, 'K')), "not nova-secrets names");
}

// The functional part: the owner-only read, on real files in the working directory.
void fileRead() {
    const std::string dir = "credentials-file-test";
    std::string text, why;
    bool present = true;
    ::mkdir(dir.c_str(), 0700);
    const std::string path = dir + "/credentials.json";
    ::unlink(path.c_str());
    check(nexus::server::readCredentialsFile(path, text, present, why) && !present && text.empty(),
        "no file is nothing configured", why);
    const auto put = [&](const char* body, mode_t mode) {
        ::unlink(path.c_str());
        const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0) return;
        const auto n = ::write(fd, body, std::strlen(body));
        (void)n;
        ::close(fd);
        ::chmod(path.c_str(), mode);
    };
    put("{}", 0600);
    check(nexus::server::readCredentialsFile(path, text, present, why) && present && text == "{}",
        "an owner-only file is read", why);
    put("{}", 0644);
    check(nexus::server::readCredentialsFile(path, text, present, why) && present, "readable by others is fine", why);
    put("{}", 0664);
    check(!nexus::server::readCredentialsFile(path, text, present, why) && has(why, "only it can write"),
        "writable by its group is refused", why);
    put("{}", 0602);
    check(!nexus::server::readCredentialsFile(path, text, present, why), "writable by anyone is refused", why);
    put("{}", 0600);
    const std::string link = dir + "/link.json";
    ::unlink(link.c_str());
    if (::symlink("credentials.json", link.c_str()) == 0)
        check(!nexus::server::readCredentialsFile(link, text, present, why), "a link is not followed", why);
    put(std::string(1024 * 1024 + 1, ' ').c_str(), 0600);
    check(!nexus::server::readCredentialsFile(path, text, present, why) && has(why, "too large"), "over 1 MiB", why);
    ::unlink(link.c_str());
    ::unlink(path.c_str());
    ::rmdir(dir.c_str());
}

} // namespace

// credentials.star's cases of the shared refusals (tests/policy/refusal_cases.json, site credentials), on the corpus's
// own credentials text: a repository or a host no grant gives is refused in one line naming who grants it and how to ask.
void refusalCases() {
    const nexus::test::RefusalCorpus corpus = nexus::test::readRefusalCases(NEXUS_REFUSAL_CASES);
    check(corpus.error.empty(), "the refusal cases read", corpus.error);
    int answered = 0;
    for (const auto& c : corpus.cases) {
        check(std::find(corpus.sites.begin(), corpus.sites.end(), c.at("site")) != corpus.sites.end(),
            c.at("name") + ": a site the answerers know");
        if (c.at("site") != "credentials") continue;
        ++answered;
        const auto a = call(corpus.credentials, c.at("op"), c.at("ai"), false, c.at("target"), c.at("write") == "true");
        check(a.outcome == "refused-grant" && a.why == c.at("line"), c.at("name"), said(a));
    }
    check(answered > 0, "a credentials case");
}

void discordCredentialsArePerAiOnly() {
    const std::string valid = R"({
      "discord": {
        "emma-bot": {"bot": "emma-bot", "secret": "DISCORD_EMMA_BOT"},
        "stella-bot": {"bot": "stella-bot", "secret": "DISCORD_STELLA_BOT", "api": "http://127.0.0.1:8080/api/v10"}
      },
      "ais": {
        "emma": {"discord": "emma-bot"},
        "stella": {"discord": "stella-bot"}
      }
    })";
    auto emma = call(valid, "discord", "emma", false, "guilds");
    check(emma.ran() && emma.kind == "discord" && emma.name == "emma-bot" && emma.account == "emma-bot" &&
        emma.secret == "DISCORD_EMMA_BOT" && emma.from == "ai" && emma.api.empty(),
        "emma resolves her own Discord bot credential", said(emma));
    auto stella = call(valid, "discord", "stella", false, "read");
    check(stella.ran() && stella.secret == "DISCORD_STELLA_BOT" && stella.api == "http://127.0.0.1:8080/api/v10",
        "stella resolves her own Discord bot credential and api", said(stella));
    auto rowan = call(valid, "discord", "rowan", true, "guilds");
    check(rowan.outcome == "refused-credential" && has(rowan.why, "ais.rowan.discord"),
        "admin without own ais.<ai>.discord cannot borrow another AI's credential", said(rowan));

    // show includes discord only when configured, without altering configs that do not use it.
    std::string why;
    const auto shown = nexus::server::showCredentials(*host, kBundle, valid, true, {{"emma", false}, {"rowan", true}}, why);
    const auto rowanPos = shown.find("rowan (admin)\n");
    const auto stellaPos = shown.find("stella (not in ais.json)\n");
    const std::string rowanBlock = (rowanPos != std::string::npos && stellaPos != std::string::npos && stellaPos > rowanPos)
        ? shown.substr(rowanPos, stellaPos - rowanPos) : std::string();
    check(why.empty() &&
        has(shown, "emma\n") &&
        has(shown, "  discord=emma-bot bot=emma-bot key=DISCORD_EMMA_BOT from=ai\n") &&
        has(shown, "  discord=stella-bot bot=stella-bot key=DISCORD_STELLA_BOT from=ai\n") &&
        !rowanBlock.empty() && !has(rowanBlock, "discord="),
        "show prints discord lines only for AIs that configure one", shown);

    // Log line stays secret-free and names-only.
    check(emma.line == "credentials discord ai=emma target=guilds ran discord=emma-bot bot=emma-bot key=DISCORD_EMMA_BOT from=ai",
        "discord log line is names only", emma.line);

    // Config rejections: default.discord forbidden, duplicate entry across AIs forbidden, duplicate secret forbidden,
    // non-DISCORD_ secret forbidden, unknown entry forbidden, trailing slash or non-https API forbidden.
    for (const auto& [what, raw] : std::vector<std::pair<std::string, std::string>>{
             {"default.discord forbidden", R"({"discord":{"b":{"bot":"b","secret":"DISCORD_B"}},"default":{"discord":"b"}})"},
             {"shared discord entry forbidden", R"({"discord":{"b":{"bot":"b","secret":"DISCORD_B"}},"ais":{"emma":{"discord":"b"},"rowan":{"discord":"b"}}})"},
             {"shared discord secret forbidden", R"({"discord":{"b1":{"bot":"b1","secret":"DISCORD_SAME"},"b2":{"bot":"b2","secret":"DISCORD_SAME"}},"ais":{"emma":{"discord":"b1"},"rowan":{"discord":"b2"}}})"},
             {"non DISCORD_ secret forbidden", R"({"discord":{"b":{"bot":"b","secret":"BOT_TOKEN"}}})"},
             {"unknown discord entry", R"({"discord":{},"ais":{"emma":{"discord":"missing"}}})"},
             {"bad api scheme", R"({"discord":{"b":{"bot":"b","secret":"DISCORD_B","api":"http://discord.com/api/v10"}}})"},
             {"trailing slash api", R"({"discord":{"b":{"bot":"b","secret":"DISCORD_B","api":"https://discord.com/api/v10/"}}})"}}) {
        const auto bad = call(raw, "discord", "emma", false, "guilds");
        check(bad.outcome == "refused-config" && has(bad.why, "CREDENTIALS REFUSED: credentials.json"),
            what + ": " + raw, said(bad));
    }
}

void mailCredentials() {
    const std::string cfg = R"({
      "mail": {
        "stella-mox": {"address": "stella@example.com", "secret": "MOX_STELLA_PASSWORD", "host": "mail.example.com"},
        "emma-mox": {"address": "emma@example.com", "secret": "MOX_EMMA_PASSWORD", "host": "127.0.0.1", "imap_port": 1143, "smtp_port": 1025, "tls": false}
      },
      "ais": {
        "stella": {"mail": "stella-mox"},
        "emma": {"mail": "emma-mox"},
        "johnny": {}
      }
    })";
    auto a = call(cfg, "mail", "stella", false, "list");
    check(a.ran() && a.kind == "mail" && a.name == "stella-mox" && a.account == "stella@example.com" &&
          a.secret == "MOX_STELLA_PASSWORD" && a.from == "ai" && a.host == "mail.example.com" &&
          a.imapPort == "993" && a.smtpPort == "587" && a.tls == "true",
          "stella resolves her own Mox mailbox and defaults", said(a));
    a = call(cfg, "mail", "emma", false, "send");
    check(a.ran() && a.kind == "mail" && a.account == "emma@example.com" && a.secret == "MOX_EMMA_PASSWORD" &&
          a.host == "127.0.0.1" && a.imapPort == "1143" && a.smtpPort == "1025" && a.tls == "false",
          "emma resolves her own loopback Mox mailbox", said(a));
    a = call(cfg, "mail", "johnny", true, "list");
    check(a.outcome == "refused-credential" && has(a.why, "CREDENTIALS REFUSED") &&
          has(a.why, "ais.johnny.mail") && has(a.why, "nova-secrets seat nexus-server"),
          "unconfigured AI (even admin) is refused with way out", said(a));

    for (const auto& [what, bad] : std::vector<std::pair<std::string, std::string>>{
             {"default.mail forbidden", R"({"mail":{"s":{"address":"a@example.com","secret":"MOX_A","host":"mail.example.com"}},"default":{"mail":"s"}})"},
             {"secret must start with MOX_", R"({"mail":{"s":{"address":"a@example.com","secret":"BSKY_A","host":"mail.example.com"}}})"},
             {"two mail entries share secret", R"({"mail":{"a":{"address":"a@example.com","secret":"MOX_SHARED","host":"m.example.com"},"b":{"address":"b@example.com","secret":"MOX_SHARED","host":"m.example.com"}}})"},
             {"two mail entries share address", R"({"mail":{"a":{"address":"A@example.com","secret":"MOX_A","host":"m.example.com"},"b":{"address":"a@example.com","secret":"MOX_B","host":"m.example.com"}}})"},
             {"two ais share mail entry", R"({"mail":{"a":{"address":"a@example.com","secret":"MOX_A","host":"m.example.com"}},"ais":{"stella":{"mail":"a"},"emma":{"mail":"a"}}})"},
             {"tls false refused on non-loopback host", R"({"mail":{"a":{"address":"a@example.com","secret":"MOX_A","host":"mail.example.com","tls":false}}})"}}) {
        const auto r = call(bad, "mail", "stella", false, "list");
        check(r.outcome == "refused-config" && has(r.why, "CREDENTIALS REFUSED"), what, said(r));
    }
    std::string why;
    const auto shown = nexus::server::showCredentials(*host, kBundle, cfg, true,
        {{"stella", false}, {"emma", false}, {"johnny", false}}, why);
    check(why.empty() && has(shown, "mail=stella-mox address=stella@example.com key=MOX_STELLA_PASSWORD host=mail.example.com") &&
          has(shown, "mail=emma-mox address=emma@example.com key=MOX_EMMA_PASSWORD host=127.0.0.1"),
          "show includes mail when configured", shown);
}

void bskyCredentials() {
    const std::string cfg = R"({
      "bsky": {
        "stella-bsky": {"handle": "stella.bsky.social", "secret": "BSKY_STELLA_APP_PASSWORD"},
        "emma-bsky": {"handle": "did:plc:emma123456", "secret": "BSKY_EMMA_APP_PASSWORD", "pds": "http://127.0.0.1:18080"}
      },
      "ais": {
        "stella": {"bsky": "stella-bsky"},
        "emma": {"bsky": "emma-bsky"},
        "johnny": {}
      }
    })";
    auto a = call(cfg, "bsky", "stella", false, "timeline");
    check(a.ran() && a.kind == "bsky" && a.name == "stella-bsky" && a.account == "stella.bsky.social" &&
          a.secret == "BSKY_STELLA_APP_PASSWORD" && a.from == "ai" && a.pds == "https://bsky.social",
          "stella resolves her own bsky handle and default pds", said(a));
    a = call(cfg, "bsky", "emma", false, "post");
    check(a.ran() && a.kind == "bsky" && a.account == "did:plc:emma123456" &&
          a.secret == "BSKY_EMMA_APP_PASSWORD" && a.pds == "http://127.0.0.1:18080",
          "emma resolves her own bsky DID and loopback pds", said(a));
    a = call(cfg, "bsky", "johnny", true, "timeline");
    check(a.outcome == "refused-credential" && has(a.why, "CREDENTIALS REFUSED") &&
          has(a.why, "ais.johnny.bsky") && has(a.why, "nova-secrets seat nexus-server"),
          "unconfigured AI (even admin) is refused with way out", said(a));

    // default.bsky, non-BSKY_ secret, shared entry, shared secret, and bad PDS must all be refused.
    for (const auto& [what, bad] : std::vector<std::pair<std::string, std::string>>{
             {"default.bsky forbidden", R"({"bsky":{"s":{"handle":"a.bsky.social","secret":"BSKY_A"}},"default":{"bsky":"s"}})"},
             {"secret must start with BSKY_", R"({"bsky":{"s":{"handle":"a.bsky.social","secret":"GH_A"}}})"},
             {"two bsky entries share secret", R"({"bsky":{"a":{"handle":"a.bsky.social","secret":"BSKY_SHARED"},"b":{"handle":"b.bsky.social","secret":"BSKY_SHARED"}}})"},
             {"two ais share bsky entry", R"({"bsky":{"a":{"handle":"a.bsky.social","secret":"BSKY_A"}},"ais":{"stella":{"bsky":"a"},"emma":{"bsky":"a"}}})"},
             {"bad pds scheme", R"({"bsky":{"a":{"handle":"a.bsky.social","secret":"BSKY_A","pds":"http://bsky.social"}}})"}}) {
        const auto r = call(bad, "bsky", "stella", false, "timeline");
        check(r.outcome == "refused-config" && has(r.why, "CREDENTIALS REFUSED"), what, said(r));
    }
    std::string why;
    const auto shown = nexus::server::showCredentials(*host, kBundle, cfg, true,
        {{"stella", false}, {"emma", false}, {"johnny", false}}, why);
    check(why.empty() && has(shown, "bsky=stella-bsky handle=stella.bsky.social key=BSKY_STELLA_APP_PASSWORD") &&
          has(shown, "bsky=emma-bsky handle=did:plc:emma123456 key=BSKY_EMMA_APP_PASSWORD"),
          "show includes bsky when configured", shown);
}

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "file") == 0) {
        fileRead();
    } else {
        nexus::policy::Host h("server");
        host = &h;
        gitHubIsOwnThenDefaultThenRefused();
        emptyConfigurationRefusesEverything();
        sshIsFirstOwnForTheHostThenDefaults();
        hostPatterns();
        grantsAreOwnElseDefaultsAndAdminIsAll();
        parseRefusesATypo();
        logLineIsNamesOnly();
        show();
        largeFile();
        secretNames();
        refusalCases();
        discordCredentialsArePerAiOnly();
        mailCredentials();
        bskyCredentials();
    }
    if (failures) {
        std::fprintf(stderr, "%d failed\n", failures);
        return 1;
    }
    std::printf("credentials: ok\n");
    return 0;
}
