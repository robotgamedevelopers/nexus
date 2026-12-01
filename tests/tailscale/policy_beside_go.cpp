// The Starlark engine (Rust, nexus_policy) and the Tailscale shim (Go, a c-archive) in one process, linked in the order
// this program's target names them (tests/tailscale/CMakeLists.txt): both runtimes answer. No network, no time.
//
//   policy_beside_go_<order> RULES     RULES is the repository's policy/rules

#include <cstdio>
#include <cstring>

#include "nts.h"
#include "policy/cli.h"

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: policy_beside_go RULES\n");
        return 2;
    }
    const char* version = nts_version();
    if (version == nullptr || std::strstr(version, "tailscale.com") == nullptr) {
        std::fprintf(stderr, "policy_beside_go: the shim's version is \"%s\"\n", version ? version : "(null)");
        return 1;
    }
    const auto r = nexus::policy::runCli({"preview", "client", argv[1], "text_zoom"},
        R"({"current":0,"delta":1,"min":-3,"max":4})", nullptr);
    if (r.status != 0 || r.out != "1") {
        std::fprintf(stderr, "policy_beside_go: preview said %d \"%s\" \"%s\"\n", r.status, r.out.c_str(), r.err.c_str());
        return 1;
    }
    std::printf("policy_beside_go: ok (%s, and the engine answered)\n", version);
    return 0;
}
