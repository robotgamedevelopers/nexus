// Opens web addresses in the system's browser off the window's thread (v1.0.80: src/url_opener.h). open() queues the
// address and returns at once: the system's call may take its time and never holds a frame. One at a time, in order.
//
// The system is given the address as an argument of its own, never through a shell: Launch Services on macOS,
// ShellExecuteW on Windows, xdg-open on Linux. An address is not written to the log, only its length: it may hold a
// sign-in's code. For the same reason each copy made here is wiped once it is used, refused or dropped.
#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace nexus::app::engine {

// Whether `url` is a web address, the only kind the system is ever given (v1.0.80: src/url_opener.h webLink): any other
// scheme, and any byte an opener's command line could take for its own, is refused.
[[nodiscard]] bool web_link(std::string_view url);

class UrlOpener {
public:
    // Opens one address, on the opener's thread; false when nothing did. `stopping` turns true when the opener closes:
    // what waits returns then.
    using Browser = std::function<bool(const std::string& url, const std::function<bool()>& stopping)>;

    explicit UrlOpener(Browser browser, std::chrono::milliseconds close_wait = std::chrono::seconds(2));
    // Drops what is queued, and waits `close_wait` at most for the call being made: one stuck longer is left to finish
    // by itself, with nothing of the opener's in its hands.
    ~UrlOpener();
    UrlOpener(const UrlOpener&) = delete;
    UrlOpener& operator=(const UrlOpener&) = delete;

    // Queues it; false, with nothing queued, for what is not a web address.
    bool open(std::string url);

private:
    struct Shared;
    std::shared_ptr<Shared> shared_;
    std::chrono::milliseconds close_wait_;
    std::thread thread_;
};

// A program that hands an address to a browser, as the opener's thread sees it (v1.0.80: HandlerProcesses): Linux's
// xdg-open, or a test's.
struct BrowserHandler {
    std::function<bool(const std::string& url)> start;   // false: it cannot be started
    std::function<std::optional<bool>()> ended;          // none while it runs, then whether it opened the address
    std::function<void()> leave;                         // it runs on without us
    std::function<std::chrono::steady_clock::time_point()> now;
    std::function<void(std::chrono::milliseconds)> pause;
};
// Whether a browser took the address. A handler that runs on for ten seconds is a browser kept in the foreground, and is
// left to run (v1.0.80: kOpenerWait); so is one still running when the opener closes.
[[nodiscard]] bool run_handler(const BrowserHandler& handler, const std::string& url, const std::function<bool()>& stopping);

// The system's own browser.
[[nodiscard]] UrlOpener::Browser system_browser();

}  // namespace nexus::app::engine
