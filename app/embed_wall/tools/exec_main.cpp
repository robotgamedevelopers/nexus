// nexus-embed-wall-exec: the Linux wall for a harness CLI spawned by someone else (part A's launch hook puts it in
// front of the CLI's argv; wrap_argv builds the line). It stays outside the wall, forks the walled CLI with its own
// stdio and kept descriptors, answers the CLI's connects (the gate), relays a private network namespace's listeners,
// and exits with the CLI's status: 125 when the wall was refused, with the reason on stderr.
//
//   nexus-embed-wall-exec --harness claude|codex|agy|probe --binary B --install D --session D --proxy-port P
//                         --mcp-port Q --netns prefer|require|off --keep-fds 3,4|- -- <argv...>
#include "embed_wall.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

extern char** environ;

using namespace nexus::app::embed_wall;

int main(int argc, char** argv) {
    std::map<std::string, std::string> a;
    int i = 1;
    while (i < argc) {
        if (std::strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (std::strncmp(argv[i], "--", 2) != 0 || i + 1 >= argc) {
            std::fprintf(stderr, "nexus-embed-wall-exec: bad argument %s\n", argv[i]);
            return 125;
        }
        a[argv[i] + 2] = argv[i + 1];
        i += 2;
    }
    std::vector<std::string> child(argv + i, argv + argc);
    WallConfig cfg;
    const std::string h = a["harness"];
    if (h == "claude") cfg.harness = Harness::claude;
    else if (h == "codex") cfg.harness = Harness::codex;
    else if (h == "agy") cfg.harness = Harness::agy;
    else if (h == "probe") cfg.harness = Harness::probe;
    else {
        std::fprintf(stderr, "nexus-embed-wall-exec: unknown harness %s\n", h.c_str());
        return 125;
    }
    cfg.binary = a["binary"];
    cfg.install_dir = a["install"];
    cfg.session_dir = a["session"];
    cfg.proxy_port = static_cast<std::uint16_t>(std::atoi(a["proxy-port"].c_str()));
    cfg.mcp_port = static_cast<std::uint16_t>(std::atoi(a["mcp-port"].c_str()));
    const std::string nn = a["netns"];
    cfg.netns = nn == "require" ? WallConfig::Netns::require : (nn == "off" ? WallConfig::Netns::off
                                                                            : WallConfig::Netns::prefer);
    std::vector<int> keep;
    const std::string k = a["keep-fds"];
    if (!k.empty() && k != "-") {
        std::size_t start = 0;
        while (start <= k.size()) {
            std::size_t comma = k.find(',', start);
            if (comma == std::string::npos) comma = k.size();
            keep.push_back(std::atoi(k.substr(start, comma - start).c_str()));
            start = comma + 1;
        }
    }
    std::vector<std::string> env;
    for (char** e = environ; e != nullptr && *e != nullptr; ++e) env.emplace_back(*e);
    std::string why;
    const int rc = run_exec_helper(cfg, child, env, keep, why);
    if (rc == 125 && !why.empty()) std::fprintf(stderr, "nexus-embed-wall-exec: refused: %s\n", why.c_str());
    return rc;
}
