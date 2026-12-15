#include "url_opener.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#endif

#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include <CoreServices/CoreServices.h>
#endif
#endif

#if !defined(_WIN32) && !defined(__APPLE__)
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

#include <chrono>
#include <algorithm>
#include <atomic>
#include <climits>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <utility>

#include "pr/app_shell.h"
#include "sync/secrets.h"

namespace nexus {

struct UrlOpener::Shared {
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::string> queue;
    std::size_t opened = 0;
    std::atomic<bool> stop{false};
    bool done = false;      // the opener's thread has left serve() and runs no browser call again
    std::mutex life;        // held by a borrow while it runs, and by the opener's end as it ends borrowing
    bool alive = true;      // borrows still run (under `life`)
};

namespace {

// How long closing waits for a system call still opening a link before it leaves the thread to finish alone: a guess,
// not a measurement (a browser's launch is well under it; a call stuck on a hung system service is not worth a window
// that will not close).
constexpr auto kCloseWait = std::chrono::seconds(2);
// How often closing looks whether the opener's thread has ended.
constexpr auto kClosePoll = std::chrono::milliseconds(5);

#if !defined(_WIN32) && !defined(__APPLE__)
#if !defined(__ANDROID__)
// How long the opener waits for xdg-open to say whether a browser took the link: gio fails at once with no handler, and
// a handler that returns at all does so within a second; longer means a browser kept in the foreground (a guess, not a
// measurement). Android opens links through its activity (handedBrowser), with no xdg-open.
constexpr auto kOpenerWait = std::chrono::milliseconds(10000);
#endif
// How often the opener looks whether the handler has exited.
constexpr auto kHandlerPoll = std::chrono::milliseconds(20);
#endif

void serve(const std::shared_ptr<UrlOpener::Shared>& shared, const UrlOpener::Browser& browser, OpenerCall& call) {
    for (;;) {
        std::string url;
        {
            std::unique_lock<std::mutex> lock(shared->mutex);
            shared->wake.wait(lock, [&] { return shared->stop.load() || !shared->queue.empty(); });
            if (shared->stop.load()) {
                shared->done = true;
                return;
            }
            url = std::move(shared->queue.front());
            shared->queue.pop_front();
        }
        browser(url, call);
        sync::wipeBytes(url);
        std::lock_guard<std::mutex> lock(shared->mutex);
        ++shared->opened;
    }
}

} // namespace

OpenerClock OpenerClock::real() {
    return {[] { return std::chrono::steady_clock::now(); },
            [](std::chrono::milliseconds wait) { std::this_thread::sleep_for(wait); }};
}

bool OpenerCall::stopping() const {
    return shared_->stop.load();
}

bool OpenerCall::borrow(const std::function<void()>& f) {
    std::lock_guard<std::mutex> lock(shared_->life);
    if (!shared_->alive) return false;
    f();
    return true;
}

UrlOpener::UrlOpener(Browser browser, OpenerClock clock)
    : shared_(std::make_shared<Shared>()), clock_(std::move(clock)) {
    // The thread owns its share of the state and its browser: nothing of the opener's, so that it may outlive it.
    thread_ = std::thread([shared = shared_, browser = std::move(browser)] {
        OpenerCall call(shared.get());
        serve(shared, browser, call);
    });
}

UrlOpener::~UrlOpener() {
    {
        std::lock_guard<std::mutex> lock(shared_->mutex);
        shared_->stop = true;
        for (std::string& url : shared_->queue) {
            sync::wipeBytes(url);
        }
        shared_->queue.clear();
    }
    shared_->wake.notify_all();
    // From here no borrow runs: one in progress has returned, and a later one is refused. Whatever the thread does
    // after this, it touches nothing of the window's.
    {
        std::lock_guard<std::mutex> lock(shared_->life);
        shared_->alive = false;
    }
    // A bounded wait: a system call that never returns does not keep the window from closing.
    const auto deadline = clock_.now() + kCloseWait;
    bool done = false;
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(shared_->mutex);
            done = shared_->done;
        }
        if (done || clock_.now() >= deadline) break;
        clock_.pause(kClosePoll);
    }
    if (done) {
        thread_.join();
    } else {
        std::fprintf(stderr, "nexus: a link was still being opened when the window closed; left to finish\n");
        thread_.detach();
    }
}

void UrlOpener::open(std::string url) {
    // Only a web address goes to the system (webLink): any other scheme is dropped here, said by its length alone.
    if (!webLink(url)) {
        std::fprintf(stderr, "nexus: a link of %zu bytes is not http or https and was not opened\n", url.size());
        sync::wipeBytes(url);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(shared_->mutex);
        shared_->queue.push_back(std::move(url));
    }
    shared_->wake.notify_one();
    sync::wipeBytes(url);   // moved from: empty, unless the move copied
}

UrlOpener::Open UrlOpener::handle() {
    return [this](const std::string& url) { open(url); };
}

std::size_t UrlOpener::opened() const {
    std::lock_guard<std::mutex> lock(shared_->mutex);
    return shared_->opened;
}

#if defined(_WIN32)
UrlOpener::Browser windowsBrowser(std::function<bool(const std::wstring& url)> shellOpen, std::function<void()> unopened) {
    return [shellOpen = std::move(shellOpen), unopened](const std::string& url, OpenerCall& call) {
        // COM for ShellExecuteW, started once on this thread (the opener's, never the frame thread) and ended as the
        // thread ends: each CoInitializeEx that succeeded (S_OK or S_FALSE) is balanced by one CoUninitialize.
        struct Com {
            HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            Com() = default;
            Com(const Com&) = delete;
            Com& operator=(const Com&) = delete;
            ~Com() {
                if (SUCCEEDED(hr)) {
                    CoUninitialize();
                }
            }
        };
        thread_local const Com com;
        (void)com;
        // A link the system did not open brings the window back (main.cpp: openExternal hid it to give the browser
        // the screen), as on macOS and Linux: never a hidden window waiting for a browser that is not coming.
        const auto notOpened = [&] {
            if (unopened) call.borrow(unopened);
        };
        if (url.size() > static_cast<std::size_t>(INT_MAX)) {
            std::fprintf(stderr, "nexus: a link of %zu bytes is too long and was not opened\n", url.size());
            notOpened();
            return;
        }
        // Bytes that are not UTF-8 fail the conversion (MB_ERR_INVALID_CHARS), rather than become U+FFFD in a link the
        // system would then open as something else.
        const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url.data(), static_cast<int>(url.size()),
                                          nullptr, 0);
        if (n <= 0) {
            std::fprintf(stderr, "nexus: a link of %zu bytes is not UTF-8 and was not opened\n", url.size());
            notOpened();
            return;
        }
        std::wstring wide(static_cast<std::size_t>(n), L'\0');
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url.data(), static_cast<int>(url.size()), wide.data(),
                                n) != n) {
            SecureZeroMemory(wide.data(), wide.size() * sizeof(wchar_t));
            std::fprintf(stderr, "nexus: a link of %zu bytes is not UTF-8 and was not opened\n", url.size());
            notOpened();
            return;
        }
        const bool opened = shellOpen(wide);
        SecureZeroMemory(wide.data(), wide.size() * sizeof(wchar_t));
        if (!opened) {
            std::fprintf(stderr, "nexus: the system could not open a link of %zu bytes\n", url.size());
            notOpened();
        }
    };
}
#endif

UrlOpener::Browser handedBrowser(std::function<bool(const std::string& url)> open, std::function<void()> unopened) {
    return [open = std::move(open), unopened = std::move(unopened)](const std::string& url, OpenerCall& call) {
        if (open && open(url)) return;
        std::fprintf(stderr, "nexus: the system could not open a link of %zu bytes\n", url.size());
        if (unopened) call.borrow(unopened);
    };
}

UrlOpener::Browser systemBrowser(PrApp* app, std::function<void()> unopened) {
#if defined(__ANDROID__)
    // Android has no xdg-open, and Prax's Android backend opens no URL: only Java can (handedBrowser, which
    // main_android.cpp gives NexusActivity.openUrl). With nothing handed, every link is said as not opened.
    (void)app;
    return handedBrowser({}, std::move(unopened));
#elif defined(_WIN32)
    (void)app;
    return windowsBrowser([](const std::wstring& url) {
        const HINSTANCE rc = ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(rc) <= 32) {
            std::fprintf(stderr, "nexus: ShellExecuteW refused a link (error %lld)\n",
                         static_cast<long long>(reinterpret_cast<INT_PTR>(rc)));
            return false;
        }
        return true;
    }, std::move(unopened));
#elif defined(__APPLE__) && TARGET_OS_OSX
    (void)app;
    return [unopened](const std::string& url, OpenerCall& call) {
        bool opened = false;
        if (url.size() <= static_cast<std::size_t>(LONG_MAX)) {
            CFURLRef address = CFURLCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(url.data()),
                                                    static_cast<CFIndex>(url.size()), kCFStringEncodingUTF8, nullptr);
            if (address != nullptr) {
                const OSStatus status = LSOpenCFURLRef(address, nullptr);
                CFRelease(address);
                opened = status == noErr;
                if (!opened) {
                    std::fprintf(stderr, "nexus: the system could not open a link of %zu bytes (status %d)\n",
                                 url.size(), static_cast<int>(status));
                }
            } else {
                std::fprintf(stderr, "nexus: a link of %zu bytes is not a URL and was not opened\n", url.size());
            }
        }
        if (!opened && unopened) call.borrow(unopened);
    };
#elif defined(__APPLE__)
    return [app, unopened](const std::string& url, OpenerCall& call) {
        if (app == nullptr) {
            return;
        }
        PrStatus status = PrStatus_Ok;
        if (!call.borrow([&] { status = prAppOpenUrl(app, PrStringView{url.data(), url.size()}); })) return;
        if (status != PrStatus_Ok) {
            std::fprintf(stderr, "nexus: the system could not open a link of %zu bytes (status %d)\n", url.size(),
                         static_cast<int>(status));
            if (unopened) call.borrow(unopened);
        }
    };
#else
    (void)app;
    auto handlers = std::make_shared<SystemHandlers>();
    return [handlers, unopened](const std::string& url, OpenerCall& call) {
        const auto stopping = [&call] { return call.stopping(); };
        if (!runOpener(*handlers, OpenerClock::real(), "xdg-open", url, kOpenerWait, stopping)) {
            std::fprintf(stderr, "nexus: no browser opened a link of %zu bytes (xdg-open failed)\n", url.size());
            if (unopened) call.borrow(unopened);
        }
    };
#endif
}

#if !defined(_WIN32) && !defined(__APPLE__)
SystemHandlers::~SystemHandlers() {
    reapLeft();
}

void SystemHandlers::reapLeft() {
    left_.erase(std::remove_if(left_.begin(), left_.end(),
                               [](long id) {
                                   int status = 0;
                                   pid_t done = 0;
                                   do {
                                       done = waitpid(static_cast<pid_t>(id), &status, WNOHANG);
                                   } while (done < 0 && errno == EINTR);
                                   return done != 0;    // reaped, or no longer ours to reap
                               }),
                left_.end());
}

bool SystemHandlers::start(const char* program, const std::string& url, long* id) {
    reapLeft();
    posix_spawn_file_actions_t files;
    if (posix_spawn_file_actions_init(&files) != 0) return false;
    bool quiet = true;
    for (int fd = 0; fd < 3; ++fd) {
        quiet = quiet && posix_spawn_file_actions_addopen(&files, fd, "/dev/null", fd == 0 ? O_RDONLY : O_WRONLY, 0) == 0;
    }
    std::string argument = url;
    char* arguments[] = {const_cast<char*>(program), argument.data(), nullptr};
    pid_t child = 0;
    const bool started = quiet && posix_spawnp(&child, program, &files, nullptr, arguments, environ) == 0;
    posix_spawn_file_actions_destroy(&files);
    sync::wipeBytes(argument);
    if (started) *id = child;
    return started;
}

HandlerProcesses::State SystemHandlers::poll(long id) {
    int status = 0;
    const pid_t done = waitpid(static_cast<pid_t>(id), &status, WNOHANG);
    if (done == static_cast<pid_t>(id)) {
        return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? State::Succeeded : State::Failed;
    }
    if (done == 0 || (done < 0 && errno == EINTR)) return State::Running;
    return State::Failed;
}

void SystemHandlers::leave(long id) {
    left_.push_back(id);
}

bool runOpener(HandlerProcesses& processes, const OpenerClock& clock, const char* program, const std::string& url,
               std::chrono::milliseconds wait, const std::function<bool()>& stopping) {
    long id = 0;
    if (!processes.start(program, url, &id)) return false;
    const auto deadline = clock.now() + wait;
    for (;;) {
        switch (processes.poll(id)) {
        case HandlerProcesses::State::Succeeded:
            return true;
        case HandlerProcesses::State::Failed:
            return false;
        case HandlerProcesses::State::Running:
            break;
        }
        // Still running when the opener closes, or past the wait: a handler holding the browser in the foreground. It
        // opened; it is left to end on its own.
        if ((stopping && stopping()) || clock.now() >= deadline) {
            processes.leave(id);
            return true;
        }
        clock.pause(kHandlerPoll);
    }
}
#endif

} // namespace nexus
