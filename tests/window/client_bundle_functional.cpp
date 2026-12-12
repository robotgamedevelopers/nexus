// The client UI bundle from the server reaches a window that nobody looks at (docs/ui-configuration.md "The UI comes
// from the server"; models/UiBundle.tla Settles): the real nexus-server, its client bundle applied in its own HOME, and
// the window's real link (link::ClientLink, its bootstrap run on this machine) and taker (ServerBundles), wired as
// main.cpp wires them, with a client home of the test's own whose bundle differs. Nothing polls the link and no frame
// is drawn, as with a hidden overlay after a launch or a restart (1.0.70 on the MacBook, 2026-12-12: the window was
// never shown, so the bundle, handed over only from a frame, never reached its taker). The window's bundle file must
// become the server's.
//
//   nexus_client_bundle_functional <nexus-server> <dir>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>

#include "client_bundle.h"
#include "command.h"
#include "link/client.h"
#include "policy/stale.h"
#include "sync/ui_bundle.h"

namespace {

bool writeFile(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    return bool(out);
}

void stopServer(const std::string& server, const std::string& srvHome, const std::string& srv) {
    (void)nexus::runCommand(nexus::Command{"/usr/bin/env", {"HOME=" + srvHome, server, "stop", "--dir", srv},
        "nexus-server stop"}, 30);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: nexus_client_bundle_functional <nexus-server> <dir>\n");
        return 2;
    }
    const std::string server = argv[1];
    const std::string dir = std::filesystem::absolute(argv[2]).string();
    const std::string srv = dir + "/srv", srvHome = dir + "/srv-home", home = dir + "/home/.nexus/client";
    stopServer(server, srvHome, srv);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(srvHome + "/.nexus/client", ec);
    std::filesystem::create_directories(home, ec);
    std::filesystem::create_directories(srv, ec);

    // The window's own bundle: the packaged rules. The server's: the same with one setting changed, as a deploy makes.
    std::string why;
    const std::string packaged = nexus::policy::packagedBundle("client", why);
    if (packaged.size() < 2) {
        std::fprintf(stderr, "client_bundle_functional: no packaged client rules: %s\n", why.c_str());
        return 1;
    }
    std::string served = packaged;
    served.insert(served.size() - 2, R"(,"prompt_style":{"caret_motion":"linear"})");
    if (!writeFile(home + "/policy.bundle.json", packaged) ||
            !writeFile(srvHome + "/.nexus/client/policy.bundle.json", served)) {
        std::fprintf(stderr, "client_bundle_functional: could not write the fixtures under %s\n", dir.c_str());
        return 1;
    }
    const std::string want = nexus::sync::uiBundleStamp(served);

    int result = 1;
    {
        auto bundles = std::make_shared<nexus::ServerBundles>(home);
        nexus::link::ClientLink::Options options;
        options.bootstrap.host = "localhost";
        options.bootstrap.local = true;
        options.bootstrap.command = {"/usr/bin/env", "HOME=" + srvHome, server, "new", "--dir", srv};
        options.ip = "127.0.0.1";
        options.wake = [] {};
        options.uiBundleStamp = [bundles] { return bundles->connecting(); };
        options.uiBundleArrived = [bundles](const nexus::sync::UiBundleRef& b) { bundles->offer(b); };
        nexus::link::ClientLink link(std::move(options));
        // Never polled: the window is hidden. Bounded by what a link takes to come up and a bundle to be checked.
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (std::chrono::steady_clock::now() < until) {
            if (nexus::localBundleStamp(home) == want) {
                result = 0;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    stopServer(server, srvHome, srv);
    if (result != 0) {
        std::fprintf(stderr, "client_bundle_functional: the window's bundle is %s after 60 s, not the server's %s: "
            "a window nobody polls never took the server's UI\n", nexus::localBundleStamp(home).c_str(), want.c_str());
        return 1;
    }
    std::printf("client_bundle_functional: a window nobody polls took the server's UI bundle %s\n", want.c_str());
    return 0;
}
