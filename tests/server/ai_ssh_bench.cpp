// The bench test of nexus_ssh run by the server as an AI (docs/ai-users.md, "ssh"): serveAiSsh with the server's own
// world (real ssh-agent, nova-secrets, ssh and scp), the AI's own key ID_<NAME> from the seat nexus-server, and the
// AI's own login on a real fleet machine. Needs the person's seat key file (~/.config/nova-secrets/nexus-server.key)
// with the AI's key in it, the AI's public key in that login's authorized_keys on the host, and nova-config and
// nova-secrets on PATH. It writes only under a directory of its own in the build tree; nothing on the host is changed
// but the one file it copies to the AI's /tmp and removes. A missing key, login or tool fails the test; nothing skips.
//
//   ai_ssh_bench <ai> <host> <dir>
//
// What it shows: the call logs in as the AI (id -un), the forwarded agent holds the AI's one key and nothing else
// (ssh-add -l on the host), a copy goes there and back byte for byte, a refused login runs nothing, and every call's
// folder is gone after it.

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

#include "server/ssh_run.h"

namespace {

using namespace nexus::server;

int failures = 0;
#define CHECK(c)                                                                                \
    do {                                                                                        \
        if (!(c)) {                                                                             \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);          \
            ++failures;                                                                         \
        }                                                                                       \
    } while (0)

std::string readAll(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

bool emptyDir(const std::string& path) {
    DIR* d = ::opendir(path.c_str());
    if (d == nullptr) return true;
    int n = 0;
    while (const dirent* e = ::readdir(d)) n += std::string(e->d_name) != "." && std::string(e->d_name) != "..";
    ::closedir(d);
    return n == 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: ai_ssh_bench <ai> <host> <dir>\n");
        return 2;
    }
    const std::string ai = argv[1], hostName = argv[2], dir = argv[3];
    const char* home = std::getenv("HOME");
    const char* path = std::getenv("PATH");
    CHECK(home != nullptr && path != nullptr);
    if (home == nullptr || path == nullptr) return 1;
    const std::string work = dir + "/work", calls = dir + "/ssh";
    ::mkdir(dir.c_str(), 0700);
    ::mkdir(work.c_str(), 0700);
    ::mkdir(calls.c_str(), 0700);

    AiSshServer server;
    server.person = std::getenv("USER") != nullptr ? std::getenv("USER") : "";
    server.key.novaSecrets = programOnPath("nova-secrets", path);
    CHECK(!server.key.novaSecrets.empty());
    server.key.keyFile = std::string(home) + "/" + kAiKeyFile;
    server.key.seat = kAiKeySeat;
    server.key.environment = {std::string("HOME=") + home, std::string("PATH=") + path};
    server.callsDir = calls;
    const std::string config = programOnPath("nova-config", path);
    CHECK(!config.empty());
    server.inventory = [config](const AiSshCall&, std::string& text, std::string& why) {
        FILE* p = ::popen((config + " machine list --json").c_str(), "r");
        if (p == nullptr) {
            why = "nova-config did not start";
            return false;
        }
        char buf[4096];
        for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, p)) > 0;) text.append(buf, n);
        if (::pclose(p) != 0) {
            why = "nova-config machine list failed";
            return false;
        }
        return true;
    };
    server.folderName = sshFolderName;
    const std::string known = std::string(home) + "/.ssh/known_hosts";
    const auto cancel = std::make_shared<std::atomic<bool>>(false);
    server.world = [known, cancel] { return posixSshWorld(known, cancel); };

    const auto call = [&](const std::string& action, const std::string& unixUser, const std::string& command,
                          const std::string& file, const std::string& remote) {
        AiSshCall c;
        c.ai = ai;
        c.unixUser = unixUser;
        c.home = work;
        c.request.action = action;
        c.request.host = hostName;
        c.request.command = command;
        c.request.path = file;
        c.request.remote = remote;
        c.request.timeoutSeconds = 60;
        const AiSshAnswer a = serveAiSsh(server, c);
        std::fprintf(stderr, "%s\n", a.log.c_str());
        CHECK(emptyDir(calls));
        return a;
    };

    // Logged in as the AI itself.
    const AiSshAnswer who = call("run", "", "id -un", "", "");
    CHECK(who.error.empty());
    CHECK(who.receipt == "0 0\n" + ai + "\n");
    // The forwarded agent holds the AI's one key, and only for this call.
    const AiSshAnswer keys = call("run", "", "ssh-add -l | wc -l | tr -d ' '", "", "");
    CHECK(keys.error.empty());
    CHECK(keys.receipt == "0 0\n1\n");
    // A copy there and back.
    const std::string body = "nexus ssh bench " + sshFolderName() + "\n";
    std::ofstream(work + "/out.txt") << body;
    const std::string remote = "/tmp/nexus-ssh-bench-" + sshFolderName();
    CHECK(call("copy_to", "", "", "out.txt", remote).error.empty());
    CHECK(call("copy_from", "", "", "back.txt", remote).error.empty());
    CHECK(readAll(work + "/back.txt") == body);
    CHECK(call("run", "", "rm -f " + remote, "", "").receipt == "0 0\n");
    // A refused login runs nothing.
    const AiSshAnswer root = call("run", "root", "id -un", "", "");
    CHECK(root.receipt.empty() && !root.error.empty());

    if (failures != 0) std::fprintf(stderr, "ai_ssh_bench: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
