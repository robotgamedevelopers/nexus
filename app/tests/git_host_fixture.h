// A git host of the test's own: sshd on this machine's loopback as this user, with one repository, two AIs' keys and the
// login's. What each key asked for is in `log`. The server under test is given its place as the login's home and the
// host in config.json's git_hosts.
#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pwd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>

#include "app/broker/traits.h"
#include "core/tests/check.h"

namespace nexus::app::test {

struct GitHostFixture {
    std::filesystem::path root, home, repos, log;
    std::string port, name = "127.0.0.1";
    long sshd = 0;

    static std::string text(const std::filesystem::path& p) {
        std::ostringstream out;
        out << std::ifstream(p, std::ios::binary).rdbuf();
        return out.str();
    }
    static void put(const std::filesystem::path& p, const std::string& bytes, mode_t mode = 0600) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
        std::ofstream(p, std::ios::binary | std::ios::trunc) << bytes;
        (void)::chmod(p.c_str(), mode);
    }
    static bool sh(const std::string& command) {
        const int rc = std::system(("{ " + command + "; } </dev/null").c_str());
        if (rc != 0) std::fprintf(stderr, "fixture: %d from: %s\n", rc, command.c_str());
        return rc == 0;
    }

    explicit GitHostFixture(const std::filesystem::path& where) : root(where), home(where / "home"), repos(where / "repos"), log(where / "git.log") {
        std::error_code ec;
        std::filesystem::create_directories(home / ".ssh", ec);
        std::filesystem::create_directories(repos, ec);
        (void)::chmod(root.c_str(), 0700);
        (void)::chmod((home / ".ssh").c_str(), 0700);
        const std::string r = root.string(), ssh = (home / ".ssh").string();
        std::string allowed;
        CHECK(sh("ssh-keygen -q -t ed25519 -N '' -f " + r + "/host"));
        std::filesystem::create_directories(home / ".ssh" / "nexus-127", ec);
        for (const char* key : {"nexus-127/emma", "nexus-127/wren", "id_ed25519"}) {
            CHECK(sh("ssh-keygen -q -t ed25519 -N '' -f " + ssh + "/" + key));
            allowed += "restrict,command=\"/bin/sh " + r + "/serve.sh " + std::filesystem::path(key).filename().string() + "\" " + text(home / ".ssh" / (std::string(key) + ".pub"));
        }
        put(root / "authorized_keys", allowed);
        // o/slow answers nothing for ever; the rest is git's own shell, which runs git's services and nothing else.
        put(root / "serve.sh", "echo \"$1 $SSH_ORIGINAL_COMMAND\" >> " + log.string() + "\ncd " + repos.string() +
                                   "\ncase $SSH_ORIGINAL_COMMAND in *slow*) echo $$ > " + r + "/slow.pid; exec sleep 777;; esac\n"
                                   "exec git shell -c \"$SSH_ORIGINAL_COMMAND\"\n");
        CHECK(sh("cd " + repos.string() + " && git init -q --bare -b main o/tool.git && git init -q -b main seed && cd seed && "
                 "echo one > one.txt && git add one.txt && git -c user.name=s -c user.email=s@x.org commit -q -m seed && "
                 "git push -q ../o/tool.git main"));
        const int s = ::socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof(at);
        CHECK(::bind(s, reinterpret_cast<struct sockaddr*>(&at), len) == 0 && ::getsockname(s, reinterpret_cast<struct sockaddr*>(&at), &len) == 0);
        ::close(s);
        port = std::to_string(ntohs(at.sin_port));
        put(root / "sshd_config", "ListenAddress 127.0.0.1:" + port + "\nHostKey " + r + "/host\nPidFile " + r + "/sshd.pid\nAuthorizedKeysFile " + r +
                                      "/authorized_keys\nPasswordAuthentication no\nKbdInteractiveAuthentication no\nUsePAM no\nStrictModes no\nLogLevel ERROR\n");
#if defined(NEXUS_SSHD_SHELL_SHIM)
        const struct passwd* pw = ::getpwuid(::geteuid());
        const std::string shell = pw != nullptr && pw->pw_shell != nullptr ? pw->pw_shell : "";
        if (shell.find("nologin") != std::string::npos || shell.find("/false") != std::string::npos) {
            put(root / "session", std::string("#!/bin/sh\nLD_PRELOAD=" NEXUS_SSHD_SHELL_SHIM " exec /usr/lib/openssh/sshd-session \"$@\"\n"), 0700);
            std::ofstream(root / "sshd_config", std::ios::app) << "SshdSessionPath " << r << "/session\n";
        }
#endif
        CHECK(sh("/usr/sbin/sshd -f " + r + "/sshd_config -E " + r + "/sshd.log"));
        for (int i = 0; i < 100 && sshd <= 1; ++i) {
            sshd = std::atol(text(root / "sshd.pid").c_str());
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        CHECK(sshd > 1);
        const std::string host_key = text(root / "host.pub");
        put(home / ".ssh" / "known_hosts", "git-test " + host_key);
        // The person's ssh config: whoever reads it is seen, and would be sent to the login's own key.
        put(home / ".ssh" / "config", "Match exec \"touch " + r + "/config-was-read\"\nHost *\n  IdentityFile " + ssh + "/id_ed25519\n");
    }
    ~GitHostFixture() {
        if (sshd > 1) (void)::kill(static_cast<pid_t>(sshd), SIGTERM);
    }

    static std::string me() {
        const struct passwd* pw = ::getpwuid(::geteuid());
        return pw != nullptr ? pw->pw_name : "nobody";
    }
    std::string url(const std::string& repository) const { return "ssh://" + me() + "@" + name + ":" + port + "/" + repository; }
    // The server profile's config.json: emma and wren have aliases there and may reach team o; nothing else is listed.
    std::string profile() const {
        return R"({"git_hosts":{")" + name + R"(":{"user":")" + me() + R"(","port":)" + port +
               R"(,"host_key":"git-test","aliases":{"emma":"git-emma","wren":"git-wren","rowan":"git-rowan"},"repos":{"emma":["o/*"],"wren":["o/tool"]}}}})";
    }
};

// What a server before this one kept of that registry: the first starts have their names from it.
inline void put_git_rows(const std::filesystem::path& state) {
    std::error_code ec;
    std::filesystem::create_directories(state / "broker", ec);
    (void)::chmod((state / "broker").c_str(), 0700);
    GitHostFixture::put(state / "broker" / "git-rows.json",
                        R"({"emma":{"git_name":"Emma E","git_email":"emma@example.org"},"rowan":{},"wren":{"git_email":"pat@example.org"}})");
}

// The AI registry, as `nova-config friend list --json` answers.
struct GitRegistryRunner final : broker::ProcessRunner {
    broker::CommandOutput run(const broker::CommandSpec& spec, int, std::string_view) override {
        broker::CommandOutput out;
        out.exit_code = spec.argv.size() > 1 && spec.argv[1] == "friend" ? 0 : 1;
        out.stdout_text = R"({"result":{"status":"ok"},"items":[
            {"kind":"friend","fields":{"name":"emma","startup":{"git_name":"Emma E","git_email":"emma@example.org"}}},
            {"kind":"friend","fields":{"name":"rowan","startup":{}}},{"kind":"friend","fields":{"name":"wren","startup":{"git_email":"pat@example.org"}}}]})";
        return out;
    }
};

}  // namespace nexus::app::test
