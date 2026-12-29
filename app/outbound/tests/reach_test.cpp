// Whether a host can be reached, and what a log's end says (app/outbound/reach.h). Functional: it uses this machine's own
// loopback, nothing beyond it.
#include "app/outbound/reach.h"
#include "check.h"

#include <cstdio>

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <filesystem>
#include <fstream>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace nexus::app::outbound;

int main() {
    const std::atomic<bool> never{false};
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof at;
    CHECK(fd >= 0 && ::bind(fd, reinterpret_cast<sockaddr*>(&at), sizeof at) == 0 && ::listen(fd, 1) == 0);
    CHECK(::getsockname(fd, reinterpret_cast<sockaddr*>(&at), &len) == 0);
    const std::uint16_t port = ntohs(at.sin_port);
    CHECK(unreachable_cause("127.0.0.1", port, 3000, never).empty());
    ::close(fd);
    CHECK(unreachable_cause("127.0.0.1", port, 3000, never) == "connection refused");
    // A name that cannot be one: no question leaves this machine.
    CHECK(unreachable_cause("not a name", 443, 3000, never) == "no DNS answer");

    namespace fs = std::filesystem;
    fs::remove_all("logs");
    fs::create_directories("logs/dir");
    std::ofstream("logs/a.log") << std::string(20000, 'x') << "lookup host: no such host";
    std::ofstream("elsewhere.log") << "not this server's to read";
    fs::create_symlink(fs::absolute("elsewhere.log"), "logs/b.log");
    CHECK(::mkfifo("logs/fifo", 0600) == 0);
    const std::string text = recent_log_text("logs", 1000);
    CHECK(text.find("no such host") != std::string::npos && text.size() < 17000);
    CHECK(text.find("not this server") == std::string::npos);
    CHECK(recent_log_text("logs", 32503680000000ULL).empty());  // the year 3000: nothing is as new
    CHECK(recent_log_text("no-such-directory", 1).empty());
    return check::finish("reach_test");
}
#else
int main() { return 0; }
#endif
