#include "server/mock_signin.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>

#include "accounts/product_names.h"
#include "accounts/registry.h"
#include "sync/signin.h"

namespace nexus::server {

namespace {

std::string http(std::string_view status, std::string_view body) {
    return "HTTP/1.1 " + std::string(status) + "\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: " +
        std::to_string(body.size()) + "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n" + std::string(body);
}

std::string page(std::string_view title, std::string_view body) {
    return "<!doctype html><html><head><meta charset=\"utf-8\"><title>" + std::string(title) + "</title>"
        "<style>body{font:16px system-ui,sans-serif;max-width:32em;margin:4em auto;padding:0 1em}"
        "button{font-size:1.2em;padding:.5em 1.5em}.note{color:#777}</style></head><body>" + std::string(body) +
        "<p class=\"note\">The Mock provider is for testing nexus with no AI account. It is not a real AI: nothing "
        "here reaches a model, an account or the network.</p></body></html>";
}

std::string signedInPage(const std::string& address) {
    return http("200 OK", page("Signed in to Mock", "<h1>Signed in to Mock</h1><p>Signed in as <b>" + address +
        "</b>, a mock account. You can close this tab.</p>"));
}

bool writeAll(int fd, std::string_view bytes) {
    while (!bytes.empty()) {
        const ssize_t n = ::write(fd, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        bytes.remove_prefix(static_cast<std::size_t>(n));
    }
    return true;
}

// A directory made private when missing; one already there is left as it is (another provider's, for harness/).
bool privateDir(const std::string& path) {
    return ::mkdir(path.c_str(), 0700) == 0 || errno == EEXIST;
}

// The receipt hasEnrollment reads: the provider's name and a newline, mode 0600, one link, put in place whole.
bool writeReceipt(const std::string& home, const std::string& account, std::string* why) {
    std::string dir = home;
    bool made = true;
    for (const std::string& part : {std::string("/.nexus"), std::string("/server"), std::string("/harness"),
                                    std::string("/mock"), "/" + account}) {
        dir += part;
        made = made && privateDir(dir);
    }
    if (!made || ::chmod(dir.c_str(), 0700) != 0) {
        *why = "cannot make " + dir + ": " + std::strerror(errno);
        return false;
    }
    const std::string temp = dir + "/.nexus-enrolled.new";
    ::unlink(temp.c_str());
    const int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    const std::string text = std::string(accounts::kMockHarness) + "\n";
    const bool ok = fd >= 0 && ::fchmod(fd, 0600) == 0 && writeAll(fd, text) && ::fsync(fd) == 0;
    if (fd >= 0) ::close(fd);
    if (!ok || ::rename(temp.c_str(), (dir + "/.nexus-enrolled").c_str()) != 0) {
        *why = "cannot write the receipt in " + dir + ": " + std::strerror(errno);
        ::unlink(temp.c_str());
        return false;
    }
    return true;
}

std::string randomHex() {
    std::random_device rd;
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 64; ++i) out.push_back(kHex[rd() % 16]);
    return out;
}

// `open <url>` on the PATH the runner gave: nexus-signin-open, which hands the URL to the server. Its exit status.
int handOver(const std::string& url) {
    const pid_t pid = ::fork();
    if (pid == 0) {
        const char* argv[] = {"open", url.c_str(), nullptr};
        ::execvp("open", const_cast<char* const*>(argv));
        ::_exit(127);
    }
    int status = 0;
    if (pid < 0 || ::waitpid(pid, &status, 0) != pid) return 1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

std::uint64_t nowMs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

// One request's head, read for up to two seconds and 8 KiB; empty when none came whole.
std::string readHead(int fd) {
    std::string head;
    const std::uint64_t until = nowMs() + 2000;
    while (head.find("\r\n\r\n") == std::string::npos && head.size() < 8192) {
        const std::uint64_t now = nowMs();
        if (now >= until) return {};
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, static_cast<int>(until - now)) <= 0) continue;
        char buf[1024];
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n <= 0) return {};
        head.append(buf, static_cast<std::size_t>(n));
    }
    return head;
}

int fail(const std::string& why) {
    std::fprintf(stderr, "nexus server mock-signin: %s\n", why.c_str());
    return 1;
}

} // namespace

MockPageAnswer mockSignInPage(std::string_view request, std::string_view path, const std::string& account, bool autoSignIn) {
    const std::string address = accounts::mockAddress(account);
    const std::string get = "GET " + std::string(path) + " ", post = "POST " + std::string(path) + " ";
    if (request.starts_with(post)) return {signedInPage(address), true};
    if (!request.starts_with(get)) return {http("404 Not Found", page("Not found", "<h1>Not found</h1>")), false};
    if (autoSignIn) return {signedInPage(address), true};
    return {http("200 OK", page("Sign in to Mock", "<h1>Sign in to Mock</h1><p>Mock account <b>" + address +
        "</b>.</p><form method=\"post\" action=\"" + std::string(path) + "\"><button type=\"submit\" autofocus>"
        "Sign in</button></form>")), false};
}

int mockSigninMain(int argc, char** argv) {
    std::string account;
    bool autoSignIn = false, bad = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--account" && i + 1 < argc) account = argv[++i];
        else if (a == "--auto") autoSignIn = true;
        else bad = true;
    }
    const char* home = std::getenv("HOME");
    if (bad || !accounts::isName(account) || home == nullptr || *home != '/') {
        std::fprintf(stderr, "usage: nexus server mock-signin --account NAME [--auto], with HOME set (the server's "
                             "sign-in runner starts it: docs/setup.md, \"Testing without an AI account\")\n");
        return 2;
    }
    ::signal(SIGPIPE, SIG_IGN);
    const int listener = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof addr;
    if (listener < 0 || ::fcntl(listener, F_SETFD, FD_CLOEXEC) != 0 ||
            ::bind(listener, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0 ||
            ::listen(listener, 8) != 0 || ::getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &size) != 0)
        return fail(std::string("cannot listen on loopback: ") + std::strerror(errno));
    const std::string path = "/nexus-signin/" + randomHex();
    const std::string url = "http://127.0.0.1:" + std::to_string(ntohs(addr.sin_port)) + path;
    if (handOver(url) != 0) return fail("`open` did not take the page's address (run it from nexus's sign-in)");
    std::string why;
    const std::uint64_t start = nowMs();
    for (;;) {
        const std::uint64_t now = nowMs();
        if (now - start >= sync::kSignInDeadlineMs) return fail("nobody signed in before the deadline");
        if (autoSignIn && now - start >= kMockAutoMs) {
            // Nothing fetched the page (no browser here): signed in all the same.
            return writeReceipt(home, account, &why) ? 0 : fail(why);
        }
        pollfd p{listener, POLLIN, 0};
        if (::poll(&p, 1, 200) <= 0) continue;
        const int fd = ::accept(listener, nullptr, nullptr);
        if (fd < 0) continue;
        const MockPageAnswer answer = mockSignInPage(readHead(fd), path, account, autoSignIn);
        // The receipt before the page says so: a page that says signed in means it is.
        const bool kept = answer.signedIn && writeReceipt(home, account, &why);
        writeAll(fd, answer.signedIn && !kept ?
            http("500 Internal Server Error", page("Not signed in", "<h1>Not signed in</h1>")) : answer.response);
        ::close(fd);
        if (answer.signedIn) return kept ? 0 : fail(why);
    }
}

} // namespace nexus::server
