// Row 1.12: which repositories a nexus_github call can reach (app/broker/policy.cpp github_security_floor), decided by
// everything gh would send, not by one flag. GitHub reads every repo:, user: and org: in a search as "any of", so
// `gh search issues x -R acme/open --owner mas-bandwidth` reaches both.
//
// With no argument, the unit test: a table, nothing is run. With "stub", the nightly functional test: the real gh, as
// plan_github plans it, its API calls sent down a unix socket (gh's http_unix_socket) to a stand-in for GitHub here,
// which keeps every request: a call nexus lets through never asks about the guarded owner, and the same calls given
// to gh directly do, which shows the stand-in would see it. POSIX; every wait has a bound; the token is made up.
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "tests/check.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <cstdio>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <atomic>
#include <fstream>
#include <mutex>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#endif

using namespace nexus::app::broker;

namespace {

using Args = std::vector<std::string>;

struct Case {
    Args args;
    const char* target;  // the call's target; null: refused
};

const std::vector<Case>& cases() {
    static const std::vector<Case> all = {
        {{"search", "issues", "crash", "-R", "acme/open"}, "acme/open"},
        {{"search", "issues", "crash", "--owner", "acme"}, "acme/*"},
        {{"search", "issues", "crash", "-R", "acme/open", "--owner", "ACME"}, "acme/open"},
        {{"search", "issues", "crash", "--owner", "acme", "-R", "acme/open"}, "acme/*"},
        {{"search", "issues", "crash repo:acme/open"}, "acme/open"},
        {{"search", "prs", "org:acme"}, "acme/*"},
        {{"search", "repos", "engine", "--owner=acme"}, "acme/*"},
        {{"search", "code", "for", "-R", "acme/open", "--language", "go"}, "acme/open"},
        {{"pr", "list", "-R", "acme/open", "--search", "crash repo:acme/open"}, "acme/open"},
        {{"pr", "list", "-R", "acme/open", "--author", "@me"}, "acme/open"},
        {{"issue", "create", "-R", "acme/open", "--title", "t", "--body", "see repo:mas-bandwidth/x (or not)"}, "acme/open"},
        {{"repo", "view", "acme/open"}, "acme/open"},
        {{"repo", "view", "https://github.com/acme/open"}, "acme/open"},
        {{"repo", "list", "acme"}, "acme/*"},
        {{"search", "issues", "crash"}, ""},  // everywhere this caller may look
        {{"search", "repos", "engine", "--", "-fork:true"}, ""},
        {{"status", "--org", "acme"}, "acme/*"},
        {{"repo", "license", "list"}, ""},
        {{"cache", "list", "-R", "acme/open"}, "acme/open"},
        {{"release", "verify", "v1", "-R", "acme/open"}, "acme/open"},
        {{"issue", "transfer", "5", "acme/other", "-R", "acme/open"}, "acme/open"},
        {{"pr", "review", "5", "--comment", "--body", "x", "-R", "acme/open"}, "acme/open"},
        {{"pr", "merge", "5", "-R", "acme/open", "-m", "--delete-branch"}, "acme/open"},
        {{"run", "list", "-R", "acme/open", "--json", "name", "--jq", ".[]|select(.environment)"}, "acme/open"},
        // gh api: v1's lists.
        {{"api", "repos/acme/open/pulls/5/files?per_page=9"}, "acme/open"},
        {{"api", "user"}, ""},
        {{"api", "rate_limit"}, ""},
        {{"api", "users/acme/repos"}, "acme/*"},
        {{"api", "orgs/acme"}, "acme/*"},
        {{"api", "search/issues?q=crash+repo%3Aacme%2Fopen"}, "acme/open"},
        {{"api", "-X", "GET", "search/issues", "-f", "q=crash org:acme"}, "acme/*"},
        {{"api", "repos/acme/open/issues/5/comments", "-f", "body=hi"}, "acme/open"},
        {{"api", "-XPUT", "repos/acme/open/pulls/5/merge"}, "acme/open"},
        {{"api", "graphql", "-f", "query=query{viewer{login}}"}, ""},
        {{"api", "graphql", "-f", "owner=acme", "-f",
          "query=query($owner:String!){r:repository(owner:$owner,name:\"open\"){pullRequest(number:5){reviewThreads(first:9){"
          "nodes{id isResolved comments(first:1){nodes{...c}}}}}}} fragment c on PullRequestReviewComment{body author{login}}"},
         "acme/open"},
        {{"api", "graphql", "-f", "id=PRRT_x", "-f",
          "query=mutation($id:ID!){resolveReviewThread(input:{threadId:$id}){thread{id isResolved}}}"}, nullptr},  // by an id
        {{"api", "repos/acme/open/branches/a%2Fb"}, nullptr},
        {{"api", "-X", "DELETE", "repos/acme/open"}, nullptr},
        {{"api", "-X", "PATCH", "repos/acme/open", "-f", "private=false"}, nullptr},
        {{"api", "repos/acme/open/hooks"}, nullptr},
        {{"api", "repos/acme/open/keys"}, nullptr},
        {{"api", "repos/acme/open/actions/secrets"}, nullptr},
        {{"api", "repos/acme/open/actions/variables"}, nullptr},
        {{"api", "repos/acme/open/collaborators"}, nullptr},
        {{"api", "repos/acme/open/branches/main/protection"}, nullptr},
        {{"api", "-X", "PUT", "repos/acme/open/collaborators/x"}, nullptr},
        {{"api", "-X", "PUT", "repos/acme/open/branches/main/protection"}, nullptr},
        {{"api", "orgs/acme/hooks"}, nullptr},
        {{"api", "user/repos"}, nullptr},
        {{"api", "user/keys"}, nullptr},
        {{"api", "repositories/5"}, nullptr},
        {{"api", "repos/{owner}/{repo}/pulls"}, nullptr},
        {{"api", "https://api.github.com/repos/acme/open/pulls"}, nullptr},
        {{"api", "repos/acme/open/pulls/5", "-H", "X-HTTP-Method-Override: DELETE"}, nullptr},
        {{"api", "repos/acme/open/issues", "-F", "body=@/etc/passwd"}, nullptr},
        {{"api", "search/issues?q=crash"}, nullptr},
        {{"api", "search/issues?q=repo:acme/open+user%3amas-bandwidth"}, nullptr},
        {{"api", "graphql", "-f", "query=query{viewer{repositories(first:9){nodes{name}}}}"}, nullptr},
        {{"api", "graphql", "-f", "query=query{search(type:ISSUE,query:\"user:mas-bandwidth\",first:9){nodes{id}}}"}, nullptr},
        {{"api", "graphql", "-f", "query=query{organization(login:\"mas-bandwidth\"){id}}"}, nullptr},
        {{"api", "graphql", "-f", "query=query{node(id:\"R_x\"){id}}"}, nullptr},
        {{"api", "graphql", "-f", "query=query{a:repository(owner:\"acme\",name:\"open\"){id} "
          "b:repository(owner:\"mas-bandwidth\",name:\"next\"){id}}"}, nullptr},
        {{"api", "graphql", "-f", "query=query{repository(owner:\"acme\",name:\"open\"){owner{repositories(first:9){nodes{name}}}}}"}, nullptr},
        {{"api", "graphql", "-f", "query=query{repository(owner:\"acme\",name:\"open\"){...x}} fragment x on Repository{owner{login}}"}, nullptr},
        {{"api", "graphql", "-f", "query=query{...x} fragment x on Query{viewer{login}}"}, nullptr},
        {{"api", "graphql", "-f", "query=query($o:String=\"mas-bandwidth\"){repository(owner:$o,name:\"next\"){id}}"}, nullptr},
        {{"api", "graphql", "-f", "query=mutation{deleteRepository(input:{repositoryId:\"x\"}){clientMutationId}}"}, nullptr},
        {{"api", "graphql", "-f", "query=mutation{a:addComment(input:{}){subject{id}} deleteRef(input:{}){clientMutationId}}"}, nullptr},
        {{"api", "graphql", "-f", "query=query{viewer{login}", "-f", "query=query{viewer{login}}"}, nullptr},
        {{"api", "graphql", "-f", "query=query{viewer{login}"}, nullptr},
        {{"api", "graphql", "-f", "query=subscription{x}"}, nullptr},
        // A flag gh reads as a switch hides no --repo, and one that takes a word takes it.
        {{"pr", "merge", "5", "-R", "acme/open", "-m", "--repo", "mas-bandwidth/next"}, nullptr},
        {{"pr", "merge", "5", "-R", "acme/open", "-r", "-R", "mas-bandwidth/next"}, nullptr},
        {{"pr", "merge", "5", "-R", "acme/open", "-sRmas-bandwidth/next"}, nullptr},
        {{"pr", "review", "5", "-R", "acme/open", "--comment", "--repo", "mas-bandwidth/next"}, nullptr},
        {{"pr", "create", "-R", "acme/open", "--title", "t", "--body-file", "/etc/passwd"}, nullptr},
        {{"pr", "create", "-R", "acme/open", "-T", "/etc/passwd"}, nullptr},
        {{"run", "list", "-R", "acme/open", "--json", "name", "--jq", "env.GH_TOKEN"}, nullptr},
        {{"run", "list", "-R", "acme/open", "--json", "name", "--jq", "$ENV"}, nullptr},
        {{"release", "create", "v1", "notes.zip", "-R", "acme/open"}, nullptr},
        {{"issue", "transfer", "5", "mas-bandwidth/next", "-R", "acme/open"}, nullptr},
        {{"status"}, nullptr},
        {{"auth", "token"}, nullptr},
        {{"secret", "list", "-R", "acme/open"}, nullptr},
        {{"repo", "delete", "acme/open"}, nullptr},
        // What looks like a scope and is none: everywhere, less the guarded owner (plan_github adds that to every search).
        {{"search", "issues", "crash", "--", "-user:acme"}, ""},
        {{"search", "issues", "crash NOT user:acme"}, ""},
        {{"search", "issues", "\"user:acme\" crash"}, ""},
        {{"search", "issues", "crash", "--json", "title", "-t", "{{range .}}{{.title}}{{end}} user:acme"}, ""},
        {{"api", "search/issues?q=crash+-user:acme"}, nullptr},
        {{"api", "search/issues?q=crash+NOT+user:acme"}, nullptr},
        {{"api", "search/issues?q=\"user:acme\"+crash"}, nullptr},
        {{"api", "search/issues?q=crash&x=user:acme"}, nullptr},
        {{"api", "-X", "GET", "search/issues", "-f", "q=crash", "-f", "x=user:acme"}, nullptr},
        {{"api", "search/issues?q=user:acme&q=crash"}, nullptr},
        {{"api", "-X", "GET", "search/issues?q=user:acme", "-f", "q=crash"}, nullptr},
        {{"api", "search/labels?repository_id=5&q=bug+user:acme"}, nullptr},
        {{"api", "search/issues?q=repo:acme/open+crash&per_page=5"}, "acme/open"},
        // A space this program does not know may be one to GitHub.
        {{"search", "issues", "-R", "acme/open", "x\xc2\xa0user:mas-bandwidth"}, nullptr},
        {{"search", "issues", "-R", "acme/open", "--", "-user:mas-bandwidth"}, nullptr},
        // Another owner's branch, issue or labels: its owner's own rule.
        {{"api", "repos/acme/open/compare/main...bo:fix"}, "acme/open"},
        {{"api", "repos/acme/open/compare/main...mas-bandwidth:main"}, nullptr},
        {{"api", "repos/acme/open/compare/mas-bandwidth:next:main...main"}, nullptr},
        {{"api", "repos/acme/open/pulls", "-f", "title=t", "-f", "base=main", "-f", "head=mas-bandwidth:x"}, nullptr},
        {{"pr", "create", "-R", "acme/open", "--title", "t", "--body", "b", "--head", "bo:fix"}, "acme/open"},
        {{"pr", "create", "-R", "acme/open", "--title", "t", "--body", "b", "--head", "mas-bandwidth:x"}, nullptr},
        {{"pr", "create", "-R", "acme/open", "--title", "t", "--body", "b", "-H", "mas-bandwidth:x"}, nullptr},
        {{"issue", "transfer", "5", "other/repo", "-R", "acme/open"}, "acme/open"},
        {{"label", "clone", "mas-bandwidth/next", "-R", "acme/open"}, nullptr},
        {{"api", "repos/acme/open/issues/5/timeline"}, nullptr},
        // GraphQL: a word gh reads otherwise, a value inside a variable, a person's own lists, a string whose end is moot.
        {{"api", "/graphql", "-f", "query=query{viewer{login}}"}, nullptr},
        {{"api", "graphql?x", "-f", "query=query{viewer{login}}"}, nullptr},
        {{"api", "graphql", "-f", "query=query($o:String!){repository(owner:$o,name:\"open\"){id}}", "-f", "o=acme", "-f",
          "variables[o]=mas-bandwidth"}, nullptr},
        {{"api", "graphql", "-f", "query=query{repository(owner:\"acme\",name:\"open\"){issues(first:9){nodes{title}}"
          "...on Repository{pullRequests(first:9){nodes{title}}}}}"}, "acme/open"},
        {{"api", "graphql", "-f", "query=query{repository(owner:\"acme\",name:\"open\"){issue(number:5){author{... on User{"
          "issues(first:9){nodes{title body}}}}}}}"}, nullptr},
        {{"api", "graphql", "-f", "query=query{repository(owner:\"acme\",name:\"open\"){issue(number:5){assignees(first:1){nodes{"
          "pullRequests(first:9){nodes{title}}}}}}}"}, nullptr},
        {{"api", "graphql", "-f", "query=query{repository(owner:\"acme\",name:\"open\"){issue(number:5){author{...x}}}} "
          "fragment x on User{issues(first:9){nodes{title}}}"}, nullptr},
        {{"api", "graphql", "-f", "query=query{repository(owner:\"acme\",name:\"open\"){object(expression:\"\"\"a\"\"\"\"){id}}}"}, nullptr},
        {{"api", "graphql", "-f", "query=query{repository(owner:\"acme\",name:\"open\"){object(expression:\"\"\"a\\\"\"\"\"){id}}}"}, nullptr},
        {{"api", "graphql", "-f", "operationName=B", "-f", "query=query A{repository(owner:\"acme\",name:\"open\"){id}} "
          "mutation B{mergePullRequest(input:{pullRequestId:\"PR_x\"}){pullRequest{title}}}"}, nullptr},
        {{"api", "graphql", "-f", "operationName=acme", "-f", "query=query acme($operationName:String=\"mas-bandwidth\"){"
          "repository(owner:$operationName,name:\"next\"){id}}"}, nullptr},
        // What one reader sees and the other does not.
        {{"api", "search/issues?q=crash#+user:acme"}, nullptr},
        {{"api", "repos/acme/open/pulls#x"}, nullptr},
        {{"api", "-X", "GET", "search/issues?q=user:acme", "-f", "q[=crash"}, nullptr},
        {{"api", "search/issues?q=user:acme&q[=crash"}, nullptr},
        {{"api", "search/issues?q=crash+owner:acme"}, nullptr},
        {{"api", "-X", "GET", "search/issues", "-f", "q=crash -\"a\\\" user:acme \\\"b\""}, nullptr},
        {{"api", "repos/acme/open/pulls", "-f", "title=t", "-f", "base=main", "-f", "head[=mas-bandwidth:x"}, nullptr},
        {{"api", "repos/acme/open/issues", "-f", "title=t", "-f", "labels[]=bug", "-f", "labels[]=x"}, "acme/open"},
        {{"api", "repos/acme/open/issues", "-f", "title=t", "-f", "labels[]=bug"}, "acme/open"},
        {{"pr", "list", "-R", "acme/open", "--search", "x", "--head", "a:b\" user:mas-bandwidth \"c"}, nullptr},
        {{"pr", "list", "-R", "acme/open", "--search", "x", "--head", "a:b\xc2\xa0user:mas-bandwidth"}, nullptr},
        {{"api", "repos/acme/open/compare/main..mas-bandwidth:main"}, nullptr},
        {{"api", "repos/acme/open/compare/main....x"}, nullptr},
        {{"search", "issues", "crash NOT ."}, nullptr},
        {{"api", "search/issues?%71=crash+user:acme"}, nullptr},
        {{"api", "-X", "GET", "search/issues", "-ifq=crash user:acme"}, nullptr},
        // Ordinary work, as v1 lets it.
        {{"pr", "merge", "5", "-R", "acme/open", "-s", "-t", "fix env"}, "acme/open"},
        {{"release", "edit", "v1", "-R", "acme/open", "--draft=false"}, "acme/open"},
        {{"release", "create", "v1", "-R", "acme/open", "-d", "-t", "env (x) or y", "-n", "notes"}, "acme/open"},
        {{"pr", "comment", "5", "-R", "acme/open", "--edit-last", "-b", "x"}, "acme/open"},
        {{"pr", "edit", "5", "-R", "acme/open", "--remove-milestone"}, "acme/open"},
        {{"pr", "list", "-R", "acme/open", "--json", "title", "-t", "{{range .}}{{if (or .title .title)}}x{{end}}{{end}}"}, "acme/open"},
        {{"run", "list", "-R", "acme/open", "-a"}, "acme/open"},
        {{"cache", "delete", "-R", "acme/open", "-a"}, "acme/open"},
        {{"api", "repos/acme/open/pulls", "--cache", "1h", "-p", "x"}, "acme/open"},
        // The words nexus adds to a search are heard.
        {{"search", "issues", "crash label:"}, nullptr},
        {{"search", "issues", "crash -"}, nullptr},
        {{"search", "issues", "crash NOT"}, nullptr},
        {{"search", "issues", "\"crash"}, nullptr},
        // Two owners, however the second is said.
        {{"search", "issues", "x", "-R", "acme/open", "--owner", "mas-bandwidth"}, nullptr},
        {{"search", "issues", "x", "-R", "acme/open", "--owner=mas-bandwidth"}, nullptr},
        {{"search", "issues", "x", "--owner", "acme", "--owner", "mas-bandwidth"}, nullptr},
        {{"search", "issues", "x", "--owner", "acme,mas-bandwidth"}, nullptr},
        {{"search", "issues", "x", "-R", "acme/open", "-R", "mas-bandwidth/next"}, nullptr},
        {{"search", "issues", "x", "-R", "acme/open", "repo:mas-bandwidth/next"}, nullptr},
        {{"search", "issues", "x repo:mas-bandwidth/next", "-R", "acme/open"}, nullptr},
        {{"search", "issues", "-R", "acme/open", "--", "REPO:mas-bandwidth/next"}, nullptr},
        {{"search", "issues", "-R", "acme/open", "repo:\"mas-bandwidth/next\""}, nullptr},
        {{"search", "issues", "-R", "acme/open", "a\" repo:mas-bandwidth/next \"b"}, nullptr},
        {{"search", "issues", "-R", "acme/open", "x\nuser:mas-bandwidth"}, nullptr},
        {{"search", "prs", "-R", "acme/open", "org:mas-bandwidth"}, nullptr},
        {{"search", "prs", "-R", "acme/open", "is:open,user:mas-bandwidth"}, nullptr},
        {{"search", "prs", "-R", "acme/open", "--label", "a user:mas-bandwidth"}, nullptr},
        {{"search", "code", "-R", "acme/open", "--language", "go repo:mas-bandwidth/next"}, nullptr},
        {{"search", "issues", "-R", "acme/open", "enterprise:mas"}, nullptr},
        {{"search", "issues", "-R", "acme/open", "a", "OR", "b"}, nullptr},
        {{"search", "issues", "-R", "acme/open", "(a) b"}, nullptr},
        {{"pr", "list", "-R", "acme/open", "--search", "repo:mas-bandwidth/next"}, nullptr},
        {{"pr", "list", "-R", "acme/open", "-S", "x user:mas-bandwidth"}, nullptr},
        {{"pr", "list", "-R", "acme/open", "-Suser:mas-bandwidth"}, nullptr},
        {{"pr", "list", "-R", "acme/open", "--search=x OR y"}, nullptr},
        {{"issue", "list", "--search", "org:mas-bandwidth", "-R", "acme/open"}, nullptr},
        {{"issue", "list", "-R", "acme/open", "--author", "x repo:mas-bandwidth/next"}, nullptr},
        {{"repo", "view", "mas-bandwidth/next", "-R", "acme/open"}, nullptr},
        {{"repo", "view", "next"}, nullptr},
        {{"repo", "list"}, nullptr},
        {{"repo", "list", "mas-bandwidth", "-R", "acme/open"}, nullptr},
        {{"api", "repos/acme/open/%2e%2e/%2E%2e/mas-bandwidth/next"}, nullptr},
        {{"api", "repos/acme/open/.%2e/../mas-bandwidth/next"}, nullptr},
        // No repository named, where one is needed.
        {{"pr", "list"}, nullptr},
    };
    return all;
}

std::string shown(const Args& args) {
    std::string s = "gh";
    for (const auto& a : args) s += " [" + a + "]";
    return s;
}

CallerContext caller() {
    CallerContext c;
    c.ai_name = "bo";
    c.owner = "pat";
    c.workspace_org = "robotgamedevelopers";
    c.session_id = "1";
    return c;
}

JsonValue call_args(const Args& args) {
    JsonValue out = JsonValue::make_object(), list = JsonValue::make_array();
    for (const auto& a : args) list.array_val.push_back(JsonValue::make_string(a));
    out.set("args", std::move(list));
    return out;
}

// gh's private, empty configuration directory, as the engine keeps one.
std::string gh_empty() {
    static const std::string dir = [] {
        const std::string made = "github_reach_gh_empty";
        std::error_code ec;
        std::filesystem::create_directories(made, ec);
#if !defined(_WIN32)
        CHECK(::chmod(made.c_str(), 0700) == 0);
#endif
        return std::filesystem::absolute(made).string();
    }();
    return dir;
}

BrokerRunPlan planned(const Args& args) {
    BrokerDirectory dir;
    dir.owner = "pat";
    dir.github_every_ai_writes = true;
    dir.github_config_dir = gh_empty();
    dir.github_program = "/made-up/gh";
    return plan_github(caller(), call_args(args), DefaultPolicyEvaluator(dir), dir, {"PATH=/usr/bin:/bin"});
}

bool has_arg(const BrokerRunPlan& plan, const std::string& part) {
    for (const std::string& a : plan.spec.argv) {
        if (a.find(part) != std::string::npos) return true;
    }
    return false;
}

void test_long_calls_are_read_once() {
    // A line may be 1 MiB; each of these once took a time that grew with its square.
    std::string amps = "search/issues?q=user:acme", many, again, blocks = "query{viewer{login}} ";
    amps.append(400000, '&');
    for (int i = 0; i < 40000; ++i) {
        many += "-user:a" + std::to_string(i) + " ";
        again += "user:acme ";
        blocks += "\"\"\"a\"\"\" ";
    }
    const auto from = std::chrono::steady_clock::now();
    CHECK(!planned({"api", amps}).ready);  // an empty name is no parameter's
    CHECK(planned({"search", "issues", "--", many + "x"}).ready);
    CHECK(planned({"search", "issues", again + "x"}).ready);
    CHECK(!planned({"api", "graphql", "-f", "query=" + blocks}).ready);
    const auto took = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - from).count();
    if (took >= 10) std::fprintf(stderr, "long calls took %lld s\n", static_cast<long long>(took));
    CHECK(took < 10);  // far above what they need, far below a square
}

void test_a_deep_document_does_not_deepen_the_stack() {
    const std::size_t levels = 300000;
    std::string doc = "query{repository(owner:\"acme\",name:\"open\"){";
    for (std::size_t i = 0; i < levels; ++i) doc += "id{";
    doc += "id" + std::string(levels + 2, '}');
    std::string repo;
    bool writes = false;
    CHECK(github_security_floor({"api", "graphql", "-f", "query=" + doc}, repo, writes).empty() && repo == "acme/open");
}

void test_the_table() {
    for (const Case& c : cases()) {
        const BrokerRunPlan plan = planned(c.args);
        const std::string refused = plan.ready ? std::string() : plan.refusal.text, repo = plan.target;
        CHECK(plan.ready || !refused.empty());
        if (plan.ready && (c.args[0] == "search" || (c.args[0] == "api" && has_arg(plan, "search/")))) {
            CHECK(has_arg(plan, "-user:mas-bandwidth"));
        }
        const bool good = c.target == nullptr ? !refused.empty() : refused.empty() && repo == c.target;
        if (!good) std::fprintf(stderr, "%s: target '%s', '%s'\n", shown(c.args).c_str(), repo.c_str(), refused.c_str());
        CHECK(good);
    }
}

void test_the_guarded_owner_is_refused_alone_too() {
    BrokerDirectory dir;
    dir.owner = "pat";
    const DefaultPolicyEvaluator policy(dir);
    for (const Args& a : {Args{"search", "issues", "x", "--owner", "mas-bandwidth"}, Args{"search", "code", "user:mas-bandwidth x"},
                          Args{"repo", "list", "MAS-Bandwidth"}, Args{"repo", "view", "mas-bandwidth/next"}}) {
        std::string repo;
        bool writes = false;
        CHECK(github_security_floor(a, repo, writes).empty());
        CHECK(!policy.evaluate(PolicyQuery{caller(), "nexus_github", a[0], repo, writes, call_args(a)}).allowed);
    }
}

// v1: the work is every AI's, on the closed lists; the guarded owner's stays its own.
void test_every_ai_does_the_work_when_the_engine_says_so() {
    BrokerDirectory dir;
    dir.owner = "pat";
    const Args create = {"pr", "create", "-R", "acme/open", "--title", "t", "--body", "b", "--head", "bo/x"};
    const auto allowed = [&](const CallerContext& who, const Args& a) {
        std::string repo;
        bool writes = false;
        return github_security_floor(a, repo, writes).empty() && writes &&
               DefaultPolicyEvaluator(dir).evaluate(PolicyQuery{who, "nexus_github", a[0], repo, writes, call_args(a)}).allowed;
    };
    CHECK(!allowed(caller(), create));
    dir.github_every_ai_writes = true;
    for (const Args& a : {create, Args{"pr", "comment", "5", "-R", "acme/open", "-b", "x"}, Args{"pr", "merge", "5", "-R", "acme/open", "-m"},
                          Args{"issue", "create", "-R", "acme/open", "-t", "x"}, Args{"run", "rerun", "5", "-R", "acme/open"}}) {
        CHECK(allowed(caller(), a));
    }
    CHECK(!allowed(caller(), {"pr", "merge", "5", "-R", "mas-bandwidth/next", "-m"}));
    // v1's rule: every AI writes, the admin or not, and a sub-agent as its AI.
    for (const bool admin : {true, false}) {
        for (const bool is_child : {true, false}) {
            CallerContext who = caller();
            who.is_admin = admin;
            who.is_child = is_child;
            CHECK(allowed(who, create));
        }
    }
    CallerContext child = caller();
    child.is_child = true;  // a sub-agent as its AI, as in v1
    CHECK(allowed(child, create));
    CHECK(!allowed(child, {"pr", "merge", "5", "-R", "mas-bandwidth/next", "-m"}));
}

#if !defined(_WIN32)

void test_the_secret_is_the_one_v1s_file_names() {
    const std::string dir = "github_reach_credentials_" + std::to_string(::getpid());
    CHECK(::mkdir(dir.c_str(), 0700) == 0);
    const std::string path = dir + "/credentials.json";
    const auto named = [&path](const std::string& ai, const char* text) {
        if (text != nullptr) {
            std::ofstream(path) << text;
            CHECK(::chmod(path.c_str(), 0600) == 0);
        }
        std::string name = "GH_TOKEN", why;
        return read_github_secret_name(path, ai, name, why) ? name : why;
    };
    CHECK(named("bo", nullptr) == "GH_TOKEN");  // no file
    const char* both = R"({"logins":{"team":{"account":"team","secret":"TEAM_TOKEN"},"bo-bot":{"secret":"BO_TOKEN"}},)"
                       R"("default":{"github":"team","repos":{"*":"read"}},"ais":{"bo":{"github":"bo-bot"},"ada":{}}})";
    CHECK(named("bo", both) == "BO_TOKEN" && named("ada", both) == "TEAM_TOKEN" && named("pat", both) == "TEAM_TOKEN");
    CHECK(named("bo", R"({"identities":{}})") == "GH_TOKEN");
    CHECK(named("bo", R"({"default":{"github":"team"}})").find("has no \"secret\" for it") != std::string::npos);
    CHECK(named("bo", "not json").find("CREDENTIALS REFUSED") == 0);
    CHECK(::chmod(path.c_str(), 0666) == 0);
    CHECK(named("bo", nullptr).find("writable by no one else") != std::string::npos);
    std::remove(path.c_str());
    ::rmdir(dir.c_str());
}

// A stand-in for api.github.com on a unix socket: keeps every request, answers each with nothing found.
class GitHub {
public:
    explicit GitHub(const std::string& path) {
        fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        CHECK(path.size() < sizeof a.sun_path);
        std::snprintf(a.sun_path, sizeof a.sun_path, "%s", path.c_str());
        CHECK(::bind(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && ::listen(fd_, 16) == 0);
        thread_ = std::thread([this] { serve(); });
    }
    ~GitHub() {
        stop_ = true;
        thread_.join();
        ::close(fd_);
    }
    std::string take() {
        std::lock_guard<std::mutex> lock(mu_);
        return std::exchange(seen_, {});
    }

private:
    static bool ready(int fd, int ms) {
        pollfd p{fd, POLLIN, 0};
        return ::poll(&p, 1, ms) == 1;
    }
    void serve() {
        while (!stop_) {
            if (!ready(fd_, 50)) continue;
            const int c = ::accept(fd_, nullptr, nullptr);
            if (c < 0) continue;
            std::string req;
            std::size_t want = std::string::npos;
            char buf[8192];
            while (req.size() < want && ready(c, 5000)) {
                const ssize_t n = ::read(c, buf, sizeof buf);
                if (n <= 0) break;
                req.append(buf, static_cast<std::size_t>(n));
                const std::size_t head = req.find("\r\n\r\n");
                if (head == std::string::npos || want != std::string::npos) continue;
                const std::size_t len = req.find("Content-Length: ");
                want = head + 4 + (len < head ? std::strtoul(req.c_str() + len + 16, nullptr, 10) : 0);
            }
            {
                std::lock_guard<std::mutex> lock(mu_);
                seen_ += req + "\n";
            }
            static const std::string body =
                R"({"total_count":0,"incomplete_results":false,"items":[],"data":{"search":{"issueCount":0,"nodes":[],)"
                R"("pageInfo":{"hasNextPage":false}},"repository":{"hasIssuesEnabled":true,"pullRequests":{"totalCount":0,)"
                R"("nodes":[],"pageInfo":{"hasNextPage":false}},"issues":{"totalCount":0,"nodes":[],)"
                R"("pageInfo":{"hasNextPage":false}}},"viewer":{"login":"made-up"}}})";
            const std::string answer = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " +
                                       std::to_string(body.size()) + "\r\n\r\n" + body;
            (void)!::write(c, answer.data(), answer.size());
            ::close(c);
        }
    }
    int fd_ = -1;
    std::atomic<bool> stop_{false};
    std::mutex mu_;
    std::string seen_;
    std::thread thread_;
};

// What was asked, as GitHub reads it: percent signs and JSON's quotes undone, lower case.
std::string plain(const std::string& raw) {
    std::string out;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '%' && i + 2 < raw.size()) {
            out.push_back(static_cast<char>(std::strtol(raw.substr(i + 1, 2).c_str(), nullptr, 16)));
            i += 2;
        } else if (raw[i] == '+') {
            out.push_back(' ');
        } else if (raw[i] != '\\') {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(raw[i]))));
        }
    }
    return out;
}

void test_what_reaches_github() {
    namespace fs = std::filesystem;
    if (::access("/usr/bin/gh", X_OK) != 0) {
        std::fprintf(stderr, "/usr/bin/gh is not on this machine: this functional test needs GitHub's own program\n");
        CHECK(false);
        return;
    }
    char made[] = "/tmp/nexus-gh-XXXXXX";  // short: a unix socket's path has 108 bytes
    CHECK(::mkdtemp(made) != nullptr);
    const fs::path dir(made);
    const auto put = [](const fs::path& p, const std::string& text, mode_t mode) {
        std::ofstream(p) << text;
        CHECK(::chmod(p.c_str(), mode) == 0);
    };
    fs::create_directories(dir / "gh-empty");
    fs::create_directories(dir / "to-stub");
    CHECK(::chmod((dir / "gh-empty").c_str(), 0700) == 0);
    put(dir / "to-stub" / "config.yml", "version: \"1\"\nhttp_unix_socket: " + (dir / "api").string() + "\n", 0600);
    // The real gh, in a directory with the files nexus plans for it (and one line more, which sends its calls to the
    // stand-in), named to it as nexus names it.
    put(dir / "gh", "#!/bin/sh\ncd " + (dir / "to-stub").string() + " || exit 1\nexec /usr/bin/gh \"$@\"\n", 0755);
    {
        GitHub github((dir / "api").string());
        BrokerDirectory bd;
        bd.owner = "pat";
        bd.github_config_dir = (dir / "gh-empty").string();
        bd.github_program = (dir / "gh").string();
        bd.github_every_ai_writes = true;
        const DefaultPolicyEvaluator policy(bd);
        HostProcessRunner runner;
        int through = 0, told = 0;
        for (const Case& c : cases()) {
            if (c.args[0] == "issue" && c.args[1] == "create") continue;  // its body names the guarded owner, as text
            const bool expected = c.target != nullptr;
            if (c.args[0] == "status" || c.args[0] == "release") continue;  // the stand-in's one answer is not theirs
            const BrokerRunPlan plan = plan_github(caller(), call_args(c.args), policy, bd, {"PATH=/usr/bin:/bin"});
            if (plan.ready != expected) std::fprintf(stderr, "%s: %s\n", shown(c.args).c_str(), plan.refusal.text.c_str());
            CHECK(plan.ready == expected);
            CommandSpec spec = plan.spec;
            if (!plan.ready) {
                spec.program = (dir / "gh").string();
                spec.argv = {spec.program};
                spec.argv.insert(spec.argv.end(), c.args.begin(), c.args.end());
                spec.env = {"PATH=/usr/bin:/bin", "HOME=" + dir.string()};
                spec.cwd = (dir / "gh-empty").string();
            }
            // The token as nexus gives it: gh's hosts.yml, never its environment.
            const auto hosts = std::find_if(plan.secret_files.begin(), plan.secret_files.end(), [](const auto& f) { return f.file == "hosts.yml"; });
            CHECK(!plan.ready || hosts != plan.secret_files.end());
            if (plan.ready) {
                CHECK(std::find(spec.env.begin(), spec.env.end(), "GH_CONFIG_DIR=.") != spec.env.end());
                const auto own = std::find_if(plan.secret_files.begin(), plan.secret_files.end(), [](const auto& f) { return f.file == "config.yml"; });
                CHECK(own != plan.secret_files.end());
                if (own != plan.secret_files.end()) {
                    put(dir / "to-stub" / "config.yml", own->before + "http_unix_socket: " + (dir / "api").string() + "\n", 0600);
                }
            } else {
                spec.env.push_back("GH_CONFIG_DIR=.");
            }
            put(dir / "to-stub" / "hosts.yml",
                hosts != plan.secret_files.end() ? hosts->before + "made-up-token" + hosts->after
                                                 : std::string("github.com:\n    oauth_token: \"made-up-token\"\n"), 0600);
            const CommandOutput out = runner.run(spec, 30, {});
            std::string asked = plain(github.take());
            const bool everywhere = plan.ready && c.args[0] == "search" && *c.target == '\0';
            if (plan.ready && (c.args[0] == "search" || c.args.back().find("search/") == 0 || c.args.back().find("q=") == 0)) {
                // Every search is told to leave the guarded owner out, and says nothing else about it.
                const std::string out_of_it = "-user:mas-bandwidth";
                const std::size_t at = asked.find(out_of_it);
                CHECK(at != std::string::npos);
                if (at != std::string::npos) asked.replace(at, out_of_it.size(), everywhere ? "[left out: acme]" : "");
            }
            // A flag newer than this gh asks nobody; and gh's first question may be about GitHub itself, whose answer the
            // stand-in does not have.
            const bool newer = c.args.back() == "--remove-milestone" || c.args.back() == "-a";
            if (plan.ready && (newer || c.args[1] == "merge") && asked.find("mas-bandwidth") == std::string::npos &&
                (out.stderr_text.find("unknown ") == 0 || out.stderr_text.find("to unmarshal") != std::string::npos)) {
                continue;
            }
            const bool nobody = plan.ready && c.target != nullptr && *c.target == '\0' && !everywhere;  // the account's own, or templates
            if (nobody) asked += " [acme]";
            const bool guarded = asked.find("mas-bandwidth") != std::string::npos;
            if (!plan.ready) {
                told += guarded ? 1 : 0;  // what a refusal kept from GitHub
                continue;
            }
            ++through;
            if (asked.empty() || guarded || asked.find("acme") == std::string::npos) {
                std::fprintf(stderr, "%s: exit %d %s\nasked: %s\n", shown(c.args).c_str(), out.exit_code,
                             (out.stderr_text + out.spawn_error).c_str(), asked.c_str());
            }
            CHECK(!asked.empty() && !guarded && asked.find("acme") != std::string::npos);
            CHECK(nobody || asked.find("authorization: token made-up-token") != std::string::npos);
        }
        std::printf("github reach: %d calls let through, %d refused ones would have asked about the guarded owner\n", through, told);
        CHECK(through >= 12 && told >= 12);
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

#endif

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "long") {
        test_long_calls_are_read_once();
        return check::finish("app_github_reach_long_calls_test");
    }
#if !defined(_WIN32)
    if (argc > 1 && std::string(argv[1]) == "stub") {
        test_what_reaches_github();
        return check::finish("app_github_reach_nightly_test");
    }
#endif
    (void)argc;
    (void)argv;
    test_the_table();
    test_a_deep_document_does_not_deepen_the_stack();
    test_the_guarded_owner_is_refused_alone_too();
    test_every_ai_does_the_work_when_the_engine_says_so();
#if !defined(_WIN32)
    test_the_secret_is_the_one_v1s_file_names();
#endif
    return check::finish("app_github_reach_test");
}
