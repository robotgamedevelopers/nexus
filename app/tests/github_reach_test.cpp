// Row 1.12: which repositories a nexus_github call can reach (app/broker/policy.cpp github_security_floor), decided by
// everything gh would send, not by one flag. GitHub reads every repo:, user: and org: in a search as "any of", so
// `gh search issues x -R acme/open --owner mas-bandwidth` reaches both.
//
// With no argument, the unit test: a table, nothing is run. With "stub", the nightly functional test: the real gh, as
// plan_github plans it, its API calls sent down a unix socket (gh's http_unix_socket) to a stand-in for GitHub here,
// which keeps every request: a call nexus lets through never asks about the guarded owner, and the same calls given
// to gh directly do, which shows the stand-in would see it. POSIX; every wait has a bound; the token is made up.
#include "app/broker/broker.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "tests/check.h"

#include <cstdio>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <atomic>
#include <filesystem>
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
        {{"api", "repos/acme/open/branches/a%2Fb"}, "acme/open"},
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
        // No repository and no owner named.
        {{"search", "issues", "crash"}, nullptr},
        {{"search", "repos", "engine"}, nullptr},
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

void test_the_table() {
    for (const Case& c : cases()) {
        std::string repo;
        bool writes = false;
        const std::string refused = github_security_floor(c.args, repo, writes);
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

#if !defined(_WIN32)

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
    // The real gh, whose own configuration sends its calls to the stand-in.
    put(dir / "gh", "#!/bin/sh\nGH_CONFIG_DIR=" + (dir / "to-stub").string() + "\nexport GH_CONFIG_DIR\nexec /usr/bin/gh \"$@\"\n", 0755);
    {
        GitHub github((dir / "api").string());
        BrokerDirectory bd;
        bd.owner = "pat";
        bd.github_config_dir = (dir / "gh-empty").string();
        bd.github_program = (dir / "gh").string();
        const DefaultPolicyEvaluator policy(bd);
        HostProcessRunner runner;
        int through = 0, told = 0;
        for (const Case& c : cases()) {
            if (c.args[0] == "issue" && c.args[1] == "create") continue;  // a write: bo may not, and its body is text
            const BrokerRunPlan plan = plan_github(caller(), call_args(c.args), policy, bd, {"PATH=/usr/bin:/bin"});
            if (plan.ready != (c.target != nullptr)) std::fprintf(stderr, "%s: %s\n", shown(c.args).c_str(), plan.refusal.text.c_str());
            CHECK(plan.ready == (c.target != nullptr));
            CommandSpec spec = plan.spec;
            if (!plan.ready) {
                spec.program = (dir / "gh").string();
                spec.argv = {spec.program};
                spec.argv.insert(spec.argv.end(), c.args.begin(), c.args.end());
                spec.env = {"PATH=/usr/bin:/bin", "HOME=" + dir.string()};
                spec.cwd = (dir / "gh-empty").string();
            }
            spec.env.push_back("GH_TOKEN=made-up-token");
            const CommandOutput out = runner.run(spec, 30, {});
            const std::string asked = plain(github.take());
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
            CHECK(asked.find("authorization: token made-up-token") != std::string::npos);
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
#if !defined(_WIN32)
    if (argc > 1 && std::string(argv[1]) == "stub") {
        test_what_reaches_github();
        return check::finish("app_github_reach_nightly_test");
    }
#endif
    (void)argc;
    (void)argv;
    test_the_table();
    test_the_guarded_owner_is_refused_alone_too();
    return check::finish("app_github_reach_test");
}
