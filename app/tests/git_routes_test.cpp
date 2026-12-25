// Which repositories an AI's git reaches (app/broker/git_routes.h), against v1.0.80's own shared cases
// (tests/policy/git_host_cases.json, which its launcher, server rules and drivers answer). No file but that one, no
// process, clock or network.
#include "app/broker/git_routes.h"
#include "core/tests/check.h"

#include <algorithm>
#include <fstream>
#include <sstream>

using namespace nexus::app::broker;

namespace {

JsonValue parsed(const std::string& text) {
    JsonValue v;
    std::string why;
    CHECK(parse_json(text, v, why));
    return v;
}
std::vector<GitHost> hosts_of(const std::string& listed, bool* ok = nullptr) {
    std::vector<GitHost> out;
    std::string why;
    const bool good = parse_git_hosts(parsed("{\"git_hosts\":" + listed + "}"), out, why);
    CHECK(good == why.empty());
    if (ok != nullptr) *ok = good;
    return out;
}

}  // namespace

int main() {
    std::ostringstream text;
    text << std::ifstream(NEXUS_GIT_HOST_CASES).rdbuf();
    const JsonValue cases = parsed(text.str());
    std::string listed;
    CHECK(cases.get_string("git_hosts", listed));
    const auto hosts = hosts_of(listed);
    CHECK(hosts.size() == 2);

    for (const JsonValue& c : cases.find("remotes")->array_val) {
        std::string remote, host, repository, refused, why;
        const JsonValue* given = c.find("remote");
        if (given != nullptr && given->is_string()) remote = given->string_val;
        GitRemote got;
        const bool ok = read_git_remote(hosts, remote, got, why);
        if (c.get_string("refused", refused)) {
            CHECK(!ok && !why.empty());
            continue;
        }
        CHECK(c.get_string("host", host) && c.get_string("repository", repository));
        CHECK(ok && got.host == host && got.repository == repository);
    }
    CHECK(cases.find("remotes")->array_val.size() >= 30);
    // A list that is wrong anywhere names no host at all.
    for (const JsonValue& c : cases.find("bad_git_hosts")->array_val) {
        bool ok = true;
        CHECK(hosts_of(c.string_val, &ok).empty());
        CHECK(!ok);
        if (ok) std::fprintf(stderr, "  taken: %s\n", c.string_val.c_str());
    }

    // The request as each driver answered it: the routes of the case, given here as the list and the AI's row.
    for (const JsonValue& set : cases.find("route_requests")->array_val) {
        std::vector<GitHost> given;
        GitIdentityRow row;
        row.github_alias = "github-rowan";
        for (const JsonValue& r : set.find("routes")->array_val) {
            const JsonValue route = parsed(r.string_val);
            std::string host, alias, home;
            route.get_string("host", host);
            route.get_string("alias", alias);
            auto it = std::find_if(given.begin(), given.end(), [&](const GitHost& h) { return h.host == host; });
            if (it == given.end()) it = given.insert(given.end(), GitHost{});
            it->host = host;
            route.get_string("user", it->user);
            route.get_string("host_key", it->host_key);
            it->port = static_cast<int>(route.find("port")->int_val);
            it->aliases["rowan"] = alias;
            if (route.get_string("repository", home)) row.repository = it->user + "@" + host + ":" + home + ".git";
            if (const JsonValue* list = route.find("repositories"); list != nullptr) {
                for (const JsonValue& p : list->array_val) it->repos["rowan"].push_back(p.string_val);
            }
        }
        for (const JsonValue& ask : set.find("asks")->array_val) {
            std::string asked, host, repository, refused, why;
            ask.get_string("asked", asked);
            GitRoute got;
            const bool ok = route_git_request(given, "rowan", row, asked, got, why);
            if (ask.get_string("refused", refused)) {
                CHECK(!ok && !why.empty());
                if (ok) std::fprintf(stderr, "  reached: %s\n", asked.c_str());
                CHECK(why.find(asked) == std::string::npos || asked.empty());
                continue;
            }
            const bool named = ask.get_string("host", host);
            CHECK(ask.get_string("repository", repository));
            CHECK(ok && got.repository == repository && got.host == (named && !host.empty() ? host : kGithubHost));
            if (!ok) std::fprintf(stderr, "  refused: %s: %s\n", asked.c_str(), why.c_str());
        }
    }

    // Never another AI's alias, nor the person's.
    GitRoute route;
    std::string why;
    const std::string mas = "@git-mas.tailbd3740.ts.net/";
    CHECK(route_git_request(hosts, "rowan", {}, mas + "robotgamedevelopers/nexus.git", route, why) && route.alias == "git-mas-rowan");
    CHECK(!route_git_request(hosts, "aurora", {}, mas + "mas-bandwidth/aurora-tools", route, why) &&
          why.find("aurora has no ssh alias of its own for git-mas") == 0);
    CHECK(!route_git_request(hosts, "emma", {}, mas + "robotgamedevelopers/nexus", route, why));
    CHECK(!route_git_request(hosts, "Rowan", {}, mas + "robotgamedevelopers/nexus", route, why));
    CHECK(!route_git_request(hosts, "rowan", {}, "robotgamedevelopers/nexus", route, why) &&
          why.find("no ssh alias of its own for github.com") != std::string::npos);

    // ssh: the host, port and pinned name of the list, one of git's two services, no configuration, nothing asked.
    GitRoute at;
    at.host = "git.alt.example";
    at.user = "forge";
    at.host_key = "git-alt";
    at.port = 2222;
    at.repository = "team/tool.kit";
    const auto argv = git_ssh_argv(at, "git-receive-pack", "KEY", "known");
    CHECK(argv.size() > 4 && argv[1] == "-F" && argv[2] == "/dev/null" && argv.back() == "git-receive-pack 'team/tool.kit.git'" &&
          argv[argv.size() - 2] == "forge@git.alt.example" && argv[argv.size() - 3] == "--");
    for (const char* must : {"-oIdentityFile=KEY", "-oIdentitiesOnly=yes", "-oIdentityAgent=none", "-oHostKeyAlias=git-alt",
                             "-oStrictHostKeyChecking=yes", "-oUserKnownHostsFile=known", "-oProxyCommand=none"}) {
        CHECK(std::find(argv.begin(), argv.end(), must) != argv.end());
    }
    CHECK(git_ssh_argv(at, "sh", "KEY", "known").empty());
    CHECK(git_error_packet("no") == "0012ERR nexus: no\n");

    const auto settings = git_url_settings(hosts, "rowan", "/s p/git-connect", "/t/rowan%");
    CHECK(settings[0].first == "protocol.ext.allow" && settings.size() == 1 + 9 + 8);
    CHECK(settings[1].first == "url.ext::/bin/sh /s% p/git-connect /t/rowan%% %S .insteadOf" && settings[1].second == "git@github.com:");
    CHECK(settings[10].first == "url.ext::/bin/sh /s% p/git-connect /t/rowan%% %S @git-mas.tailbd3740.ts.net/.insteadOf");
    CHECK(git_url_settings(hosts, "aurora", "/h", "/g").size() == 10);

    std::string name, email;
    CHECK(git_identity("ada", {}, name, email, why) && name == "Ada" && email == "ada@robotgamedevelopers.ai");
    CHECK(git_identity("ada", {"", "", "Ada L", "ada.l+git@example.org"}, name, email, why) && email == "ada.l+git@example.org");
    for (const char* bad : {"ada", "ada@host", "Ada <ada@x.org>", "a@b..c", "a@-b.c", ".a@b.c", "a@b.c\n"}) {
        CHECK(!git_identity("ada", {"", "", "", bad}, name, email, why));
    }
    CHECK(!git_identity("ada", {"", "", "Ada <x>", ""}, name, email, why));
    return check::finish("git_routes_test");
}
