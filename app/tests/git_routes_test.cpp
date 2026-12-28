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
            const bool ok = route_git_request(given, "rowan", row, false, asked, got, why);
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
    CHECK(route_git_request(hosts, "rowan", {}, false, mas + "robotgamedevelopers/nexus.git", route, why) && route.alias == "git-mas-rowan");
    CHECK(!route_git_request(hosts, "aurora", {}, false, mas + "mas-bandwidth/aurora-tools", route, why) &&
          why.find("aurora has no ssh alias of its own for git-mas") == 0);
    CHECK(!route_git_request(hosts, "emma", {}, false, mas + "robotgamedevelopers/nexus", route, why));
    CHECK(!route_git_request(hosts, "Rowan", {}, false, mas + "robotgamedevelopers/nexus", route, why));
    CHECK(!route_git_request(hosts, "rowan", {}, false, "robotgamedevelopers/nexus", route, why) &&
          why.find("no ssh alias of its own for github.com") != std::string::npos);

    // Claude's reach on github.com is its home, however the row spells it; a listed host is as for everybody.
    GitIdentityRow at_github{"https://github.com/pat/ada", "github-ada", "", ""};
    CHECK(github_home(at_github) == "pat/ada" && github_home({}).empty() && github_home({"git@git-mas.tailbd3740.ts.net:o/ada.git", "", "", ""}).empty());
    CHECK(route_git_request(hosts, "ada", at_github, true, "pat/ada.git", route, why) && route.alias == "github-ada");
    CHECK(!route_git_request(hosts, "ada", at_github, true, "pat/ada2", route, why) && !route_git_request(hosts, "ada", at_github, true, "pat/ada.git.git", route, why));
    CHECK(route_git_request(hosts, "ada", at_github, false, "pat/ada2", route, why));
    at_github.repository.clear();
    CHECK(!route_git_request(hosts, "ada", at_github, true, "pat/ada", route, why));
    CHECK(route_git_request(hosts, "rowan", {}, true, mas + "robotgamedevelopers/nexus", route, why));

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

    const auto settings = git_url_settings(hosts, "rowan", "/s p/git-connect", "/t/rowan%", "");
    CHECK(settings[0].first == "protocol.ext.allow" && settings.size() == 1 + 9 + 8);
    CHECK(settings[1].first == "url.ext::/bin/sh /s% p/git-connect /t/rowan%% %S .insteadOf" && settings[1].second == "git@github.com:");
    CHECK(settings[10].first == "url.ext::/bin/sh /s% p/git-connect /t/rowan%% %S @git-mas.tailbd3740.ts.net/.insteadOf");
    CHECK(git_url_settings(hosts, "aurora", "/h", "/g", "").size() == 10);
    for (const auto& [key, url] : git_url_settings(hosts, "aurora", "/h", "/g", std::nullopt)) CHECK(url.rfind("http", 0) != 0);
    int over_https = 0;
    for (const auto& [key, url] : git_url_settings(hosts, "aurora", "/h", "/g", "pat/ada")) {
        if (url.rfind("http", 0) != 0) continue;
        CHECK((url == "https://github.com/pat/ada" || url == "http://github.com/pat/ada") && key == "url.ext::/bin/sh /h /g %S pat/ada.insteadOf");
        ++over_https;
    }
    CHECK(over_https == 2);

    std::string name, email;
    CHECK(git_identity("ada", {}, name, email, why) && name == "Ada" && email == "ada@robotgamedevelopers.ai");
    CHECK(git_identity("ada", {"", "", "Ada L", "ada.l+git@example.org"}, name, email, why) && email == "ada.l+git@example.org");
    for (const char* bad : {"ada", "ada@host", "Ada <ada@x.org>", "a@b..c", "a@-b.c", ".a@b.c", "a@b.c\n"}) {
        CHECK(!git_identity("ada", {"", "", "", bad}, name, email, why));
    }
    CHECK(!git_identity("ada", {"", "", "Ada <x>", ""}, name, email, why));

    // The registry's rows: one AI's own, and a row git cannot use costs that AI its name and address only.
    std::map<std::string, GitIdentityRow> rows;
    std::string left_out;
    CHECK(read_git_rows(R"({"result":{"status":"ok"},"items":[
        {"kind":"friend","fields":{"name":"ada","enabled":true,"startup":{"repository":"git@github.com:o/ada.git","github_ssh_alias":"github-ada","git_name":"Ada L"}}},
        {"kind":"friend","fields":{"name":"bob","startup":{"github_ssh_alias":"github-bob","git_email":"nonsense"}}},
        {"kind":"friend","fields":{"name":"cat"}},{"kind":"friend","fields":{"name":"cat"}},
        {"kind":"machine","fields":{"name":"box"}},{"kind":"friend","fields":{"name":"eve","startup":{"git_email":"Ada@RobotGameDevelopers.ai"}}}]})",
                        rows, left_out, why));
    CHECK(rows.size() == 3 && rows["ada"].github_alias == "github-ada" && rows["ada"].git_name == "Ada L");
    CHECK(rows["bob"].github_alias == "github-bob" && rows["bob"].git_email.empty() && rows.count("cat") == 0);
    CHECK(rows["bob"].unusable.find("startup.git_email must be") != std::string::npos && rows["ada"].unusable.empty());
    CHECK(left_out.find("bob: ") == 0 && left_out.find("cat: two registry rows") != std::string::npos);
    CHECK(git_address_taken(rows, "eve").find("is also ada's") != std::string::npos && git_address_taken(rows, "bob").empty());
    for (const char* bad : {"", "[]", R"({"items":[]})", R"({"result":{"status":"refused"},"items":[]})"}) {
        CHECK(!read_git_rows(bad, rows, left_out, why) && rows.empty());
    }

    // A person of the commit guard's rules, as the guard compares addresses.
    const char* rules = "# people\n  person  Pat @Example.org \r\nmarker Generated\npersons x@y.org\nperson\nperson kim@example.org";
    CHECK(is_guarded_person(rules, "pat@example.org") && is_guarded_person(rules, "KIM@example.org"));
    CHECK(!is_guarded_person(rules, "ada@example.org") && !is_guarded_person(rules, "x@y.org") && !is_guarded_person(rules, "") &&
          !is_guarded_person("", "pat@example.org"));

    // An alias's key: never one every name has, nor the login's own for that host.
    const SshAlias ada = read_ssh_alias("host github-ada\nidentityfile ~/.ssh/id_rsa\nidentityfile ~/.ssh/person\nidentityfile "
                                        "~/.ssh/ada\nidentityfile /k/%r\nuserknownhostsfile ~/.ssh/known_hosts /h/two\n"
                                        "globalknownhostsfile /etc/ssh/ssh_known_hosts\n", "/home/x");
    CHECK(ada.keys.size() == 3 && ada.keys[2] == "/home/x/.ssh/ada" && ada.known_hosts.size() == 3 && ada.known_hosts[1] == "/h/two");
    const SshAlias person = read_ssh_alias("identityfile ~/.ssh/person\n", "/home/x");
    CHECK(git_alias_key(ada, person, "github-ada", "/home/x", why) == "/home/x/.ssh/ada");
    CHECK(git_alias_key(person, person, "github-ada", "/home/x", why).empty() && why.find("no key of its own") != std::string::npos);
    CHECK(git_alias_key(read_ssh_alias("identityfile ~/.ssh/id_ed25519\n", "/home/x"), {}, "nobody", "/home/x", why).empty());
    return check::finish("git_routes_test");
}
