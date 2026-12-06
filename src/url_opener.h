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
#include <vector>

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
    if (!starts("https://") && !starts("http://")) return false;
    for (const char ch : url) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c <= 0x20 || c == 0x7f || c == '"' || c == '\\' || c == '<' || c == '>') return false;
    }
    return true;
}

class OpenerCall;

// The opener's clock: now(), and pause(), which waits about that long (the opener's end and the Linux handler wait poll
// with it). real() is the steady clock and a sleep; a test gives its own, so that no unit test waits in real time.
struct OpenerClock {
    std::function<std::chrono::steady_clock::time_point()> now;
    std::function<void(std::chrono::milliseconds)> pause;
    static OpenerClock real();
};

class UrlOpener {
public:
    // Called on the opener's thread for each link, one at a time. It owns what it captures, and reaches anything of the
    // window's (an app, a callback into it) only inside call.borrow().
    using Browser = std::function<void(const std::string& url, OpenerCall& call)>;
    using Open = std::function<void(const std::string& url)>;

    explicit UrlOpener(Browser browser, OpenerClock clock = OpenerClock::real());
    // Drops what is still queued (wiped), tells the call being made that the opener is closing (OpenerCall::stopping),
    // waits out a borrow in progress and lets no borrow run after it, then waits for the opener's thread to end, 2 s at
    // most by the clock, and joins it. Only a system call stuck past that (Launch Services, ShellExecute; the Linux
    // handler wait sees the stop and returns at once) leaves the thread to finish alone, detached: it holds only its
    // own browser and the opener's shared state, and can no longer borrow, so nothing the window frees is touched and
    // the window closes all the same.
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
    OpenerClock clock_;
    std::thread thread_;
};

// What a browser may ask of the opener while it opens one link (on the opener's thread, inside the browser's call).
class OpenerCall {
public:
    // The opener is closing: a browser that waits on something (Linux: the handler's exit) returns at once.
    bool stopping() const;
    // Runs `f` while the opener lives, holding its end off until `f` returns: true. Once the opener is ending, false
    // and `f` is not run. `f` must be quick (it holds the window's close).
    bool borrow(const std::function<void()>& f);

private:
    friend class UrlOpener;
    explicit OpenerCall(UrlOpener::Shared* shared) : shared_(shared) {}
    UrlOpener::Shared* shared_;
};

// The system's browser, safe to call on any thread: on macOS Launch Services (LSOpenCFURLRef, which NSWorkspace's
// openURL is over; it needs nothing of the app, so a call still running when the window closes holds no pointer of
// its); on iOS Prax's prAppOpenUrl over `app` (UIKit's openURL, which returns at once), inside a borrow; on Windows
// ShellExecuteW over a UTF-16 copy of the URL of its own and COM started on the calling thread (Prax's Win32
// prAppOpenUrl converts through a buffer the app shares, so it is the frame thread's alone); on Linux
// runOpener("xdg-open", ...), never Prax's prAppOpenUrl, which reports a start as success and lets xdg-open print the
// URL on the window's stderr (the journal) when it fails. A URL the system cannot open is said on stderr by its length
// alone, never its bytes, and `unopened` (when given) is called inside a borrow, with nothing of the URL: on Linux that
// is a desktop with no browser, or none set as the default (xdg-open exited non-zero); on Windows ShellExecuteW's
// refusal (no program for the link) or a URL it was never given.
UrlOpener::Browser systemBrowser(PrApp* app, std::function<void()> unopened = {});

// A browser that hands each link to `open`, which says whether the system took it: Android's, where only Java can
// start the device's browser (main_android.cpp hands NexusActivity.openUrl, an ACTION_VIEW intent). `open` is called
// on the opener's thread, outside any borrow; a link it refuses (false, or `open` empty) is said on stderr by its
// length alone, and `unopened` (when given) is called inside a borrow. Portable, so that it is tested anywhere.
UrlOpener::Browser handedBrowser(std::function<bool(const std::string& url)> open, std::function<void()> unopened = {});

#if defined(_WIN32)
// systemBrowser's Windows browser over `shellOpen` (ShellExecuteW there; a test gives a stub): the URL converted to
// UTF-16, handed over, and wiped. A URL it does not hand over (too long, not UTF-8) or that `shellOpen` says it did not
// open (false) calls `unopened` inside a borrow, as macOS and Linux do, so that the window hidden for the browser
// shows again.
UrlOpener::Browser windowsBrowser(std::function<bool(const std::wstring& url)> shellOpen,
                                  std::function<void()> unopened);
#endif

#if !defined(_WIN32) && !defined(__APPLE__)
// How the opener starts a link's handler and watches it: the system's (SystemHandlers) or a test's.
class HandlerProcesses {
public:
    enum class State { Running, Succeeded, Failed };
    virtual ~HandlerProcesses() = default;
    // Starts `program url`; false when it could not start.
    virtual bool start(const char* program, const std::string& url, long* id) = 0;
    // Still running, exited 0, or failed (exited non-zero, or lost). Never blocks.
    virtual State poll(long id) = 0;
    // The opener stops watching `id`, still running. It is never killed: it may be the browser the person just opened,
    // kept in the foreground by its handler.
    virtual void leave(long id) = 0;
};

// posix_spawnp with stdin, stdout and stderr on /dev/null (gio, and the handlers xdg-open starts, print the URL they
// were given when they fail), and waitpid. A handler left running is reaped, without waiting, at each later start and
// as this ends (no thread of its own); one still running then is the system's to reap once the window's process exits.
class SystemHandlers final : public HandlerProcesses {
public:
    SystemHandlers() = default;
    ~SystemHandlers() override;
    SystemHandlers(const SystemHandlers&) = delete;
    SystemHandlers& operator=(const SystemHandlers&) = delete;
    bool start(const char* program, const std::string& url, long* id) override;
    State poll(long id) override;
    void leave(long id) override;

private:
    void reapLeft();
    std::vector<long> left_;
};

// Runs `program url` through `processes` and waits for it to exit, `wait` at most by `clock`, polling. False when it
// could not start or failed within the wait; true when it exited 0, or was still running when the wait ended (a handler
// that keeps the browser in the foreground) or when `stopping` said the opener is closing, and it is then left
// (HandlerProcesses::leave), never waited on again. Called on the opener's thread.
bool runOpener(HandlerProcesses& processes, const OpenerClock& clock, const char* program, const std::string& url,
               std::chrono::milliseconds wait, const std::function<bool()>& stopping = {});
#endif

} // namespace nexus
