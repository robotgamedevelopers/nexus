// Opens web addresses in the system's browser off the window's thread (v1.0.80: src/url_opener.h). open() queues the
// address and returns at once: the system's call may take its time and never holds a frame. One at a time, in order.
//
// The system is given the address as an argument of its own, never through a shell: Launch Services on macOS,
// ShellExecuteW on Windows, xdg-open on Linux. An address is not written to the log, only its length: it may hold a
// sign-in's code.
#pragma once

#include <chrono>
#include <functional>
#include <memory>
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
    bool open(const std::string& url);

private:
    struct Shared;
    std::shared_ptr<Shared> shared_;
    std::chrono::milliseconds close_wait_;
    std::thread thread_;
};

// The system's own browser.
[[nodiscard]] UrlOpener::Browser system_browser();

}  // namespace nexus::app::engine
