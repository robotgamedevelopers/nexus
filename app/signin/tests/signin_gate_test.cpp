// The window's gate on a real loopback port (signin_gate.h; v1.0.80's tests/server/signin_functional.cpp, its gate
// cases): a stray request changes nothing, the one callback is taken once, both loopback families answer, a port in
// use is a failure in words, and a closed gate lets its port go. Functional: real sockets, every wait bounded.

#include "signin.h"
#include "signin_gate.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

#if defined(_WIN32)
int main() { return 0; }    // the gate is not used by a Windows window yet (app/ builds no window there)
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace {

using namespace nexus::app::signin;

int failures = 0;
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

int listener(std::uint16_t* port) {
    const int s = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(*port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t n = sizeof a;
    if (s < 0 || ::bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0 || ::listen(s, 1) != 0 ||
        ::getsockname(s, reinterpret_cast<sockaddr*>(&a), &n) != 0) {
        return -1;
    }
    *port = ntohs(a.sin_port);
    return s;
}

// One request and its answer; empty when the gate does not answer within its time.
std::string ask(std::uint16_t port, const std::string& request, bool v6 = false) {
    const int s = ::socket(v6 ? AF_INET6 : AF_INET, SOCK_STREAM, 0);
    if (s < 0) return {};
    timeval t{5, 0};
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
    int rc = -1;
    if (v6) {
        sockaddr_in6 a{};
        a.sin6_family = AF_INET6;
        a.sin6_port = htons(port);
        a.sin6_addr = in6addr_loopback;
        rc = ::connect(s, reinterpret_cast<const sockaddr*>(&a), sizeof a);
    } else {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        rc = ::connect(s, reinterpret_cast<const sockaddr*>(&a), sizeof a);
    }
    std::string out;
    if (rc == 0 && ::send(s, request.data(), request.size(), 0) == static_cast<ssize_t>(request.size())) {
        char b[1024];
        for (ssize_t n = 0; (n = ::recv(s, b, sizeof b, 0)) > 0;) out.append(b, static_cast<std::size_t>(n));
    }
    ::close(s);
    return out;
}

template <class F>
bool within(F f) {
    for (int i = 0; i < 500; ++i) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

}  // namespace

int main() {
    std::uint16_t port = 0;
    const int held = listener(&port);
    CHECK(held >= 0);
    SignInTarget target;
    target.port = port;
    target.path = "/callback";
    target.state = SecretValue("fakeState");
    target.host = "localhost";
    std::string why;
    {
        SignInGate taken(target);
        CHECK(within([&] { return taken.failed(&why); }));
        CHECK(why.find(std::to_string(port)) != std::string::npos);
    }
    ::close(held);
    const std::string good = "GET /callback?code=fakeCode&state=fakeState HTTP/1.1\r\nHost: localhost\r\n\r\n";
    {
        SignInGate gate(target);
        const std::string stray = "GET /callback?code=fakeCode&state=other HTTP/1.1\r\n\r\n";
        CHECK(within([&] { return ask(port, stray).find("404") != std::string::npos; }));
        SecretValue query;
        CHECK(!gate.take(&query) && !gate.failed(&why));
        const std::string got = ask(port, good);
        CHECK(got.find("200 OK") != std::string::npos);
        CHECK(within([&] { return gate.take(&query); }) && query.bytes() == "code=fakeCode&state=fakeState");
        CHECK(!gate.take(&query));
    }
    {
        // Closed, the port is free again; and a browser that tries ::1 first is answered there too, where there is one.
        SignInGate gate(target);
        CHECK(within([&] { return ask(port, "GET /x HTTP/1.1\r\n\r\n").find("404") != std::string::npos; }));
        const int six = ::socket(AF_INET6, SOCK_STREAM, 0);
        sockaddr_in6 a{};
        a.sin6_family = AF_INET6;
        a.sin6_addr = in6addr_loopback;
        const bool has_six = six >= 0 && ::bind(six, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0;
        if (six >= 0) ::close(six);
        SecretValue query;
        if (has_six) {
            CHECK(ask(port, good, true).find("200 OK") != std::string::npos);
            CHECK(within([&] { return gate.take(&query); }));
        }
    }
    if (failures != 0) std::fprintf(stderr, "signin_gate_test: %d checks failed\n", failures);
    return failures == 0 ? 0 : 1;
}
#endif
