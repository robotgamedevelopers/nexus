// Opens links in the system's browser off the frame thread (frame_host.h LinkSignIn's sign-in page, board.h's links
// off the board). open() hands the URL to a thread of the opener's own and returns at once: the system's call (Launch
// Services on macOS, ShellExecute on Windows) may take its time, and never holds a frame. One at a time, in order; each
// URL is wiped from the opener's memory once handed to the system.
//
// Which call opens them is given (systemBrowser for the window; a test gives a stub), and is called on the opener's
// thread alone.

#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

struct PrApp;

namespace nexus {

// Whether the window hands `url` to the system at all: an http:// or https:// address (the scheme in any case), as chat
// links are (chat_markdown.cpp). Every other scheme (a file, an app's own) is never opened from the window: the opener
// drops it, and the board neither opens nor follows it. Pure.
inline bool webLink(std::string_view url) {
    const auto starts = [&](std::string_view scheme) {
        if (url.size() <= scheme.size()) return false;
        for (std::size_t i = 0; i < scheme.size(); ++i) {
            const char c = url[i] >= 'A' && url[i] <= 'Z' ? char(url[i] - 'A' + 'a') : url[i];
            if (c != scheme[i]) return false;
        }
        return true;
    };
    return starts("https://") || starts("http://");
}

class UrlOpener {
public:
    using Open = std::function<void(const std::string& url)>;

    explicit UrlOpener(Open open);
    // Drops what is still queued (wiped) and waits for the one being opened, if any, for 2 s at most: a system call
    // stuck longer is left to finish on the opener's thread, detached (it holds the shared queue and its own `open`,
    // nothing of the opener's), so that the window closes all the same.
    ~UrlOpener();
    UrlOpener(const UrlOpener&) = delete;
    UrlOpener& operator=(const UrlOpener&) = delete;

    // Queues `url` and returns at once.
    void open(std::string url);
    // open() as a function to hand on (LinkSignIn::openUrl, PraxBoard::Desc::open); valid while this opener lives.
    Open handle();
    // How many URLs the opener's thread has handed to the system so far.
    std::size_t opened() const;

    struct Shared;

private:
    std::shared_ptr<Shared> shared_;
    std::thread thread_;
};

// The system's browser for `app`, safe to call on any thread: on macOS Prax's prAppOpenUrl (NSWorkspace, which holds
// none of the app's state); on Windows ShellExecuteW over a UTF-16 copy of the URL of its own and COM started on the
// calling thread (Prax's Win32 prAppOpenUrl converts through a buffer the app shares, so it is the frame thread's
// alone); on Linux runOpener("xdg-open", ...), never Prax's prAppOpenUrl, which reports a start as success and lets
// xdg-open print the URL on the window's stderr (the journal) when it fails. A URL the system cannot open is said on
// stderr by its length alone, never its bytes, and `unopened` (when given) is called on the opener's thread, with
// nothing of the URL: on Linux that is a desktop with no browser, or none set as the default (xdg-open exited non-zero).
UrlOpener::Open systemBrowser(PrApp* app, std::function<void()> unopened = {});

#if !defined(_WIN32) && !defined(__APPLE__)
// Runs `program url` with stdin, stdout and stderr on /dev/null (gio, and the handlers xdg-open starts, print the URL
// they were given when they fail), and waits for it to exit, `wait` at most. False when it could not start or exited
// non-zero within the wait; true when it exited 0, or was still running when the wait ended (a handler that keeps the
// browser in the foreground), and that child is then reaped by a detached thread. Called on the opener's thread.
bool runOpener(const char* program, const std::string& url, std::chrono::milliseconds wait);
#endif

} // namespace nexus
