// Functional test (label functional): one outbound call through the TLS library this build links, against a local TLS
// server the test starts on the loopback with a certificate it makes, trusted for this test alone.
//
// EXPECTED TO FAIL until roadmap row 1.11 links a TLS library: with none (make_system_tls_backend answers null) there is
// neither a client nor a server to run, and the test says so in one line that its registration matches
// (tests/CMakeLists.txt). The day a library is linked that line goes, and this test fails by name until its body is
// written: start the server, answer one request, and check that the call is ok with X25519MLKEM768, and that a
// server offering only X25519 is refused by name.
#include <cstdio>
#include <string>

#include "app/outbound/outbound.h"

int main() {
    std::string why;
    const auto backend = nexus::app::outbound::make_system_tls_backend(why);
    if (!backend) {
        std::printf("outbound_functional: EXPECTED TO FAIL: no TLS backend: %s\n", why.c_str());
        return 1;
    }
    std::printf("outbound_functional: backend %s is linked; this test's server is not written yet\n", backend->name());
    return 1;
}
