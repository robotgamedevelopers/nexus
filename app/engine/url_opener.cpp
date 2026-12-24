#include "app/engine/url_opener.h"

#include "app/window/secret_dialog.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// after windows.h
#include <objbase.h>
#include <shellapi.h>
#elif defined(__APPLE__)
#include <CoreServices/CoreServices.h>
#else
#include "core/platform/platform.h"

#include <fcntl.h>
#include <unistd.h>
#endif
#if !defined(_WIN32)
#include <dlfcn.h>
#endif

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <utility>

namespace nexus::app::engine {

bool web_link(std::string_view url) {
    const auto starts = [&](std::string_view scheme) {
        if (url.size() <= scheme.size()) return false;
        for (std::size_t i = 0; i < scheme.size(); ++i) {
            const char c = url[i] >= 'A' && url[i] <= 'Z' ? static_cast<char>(url[i] - 'A' + 'a') : url[i];
            if (c != scheme[i]) return false;
        }
        return true;
    };
    if (!starts("https://") && !starts("http://")) return false;
    return std::none_of(url.begin(), url.end(), [](char ch) {
        const auto c = static_cast<unsigned char>(ch);
        return c <= 0x20 || c == 0x7f || c == '"' || c == '\\' || c == '<' || c == '>';
    });
}

namespace {

using window::secure_wipe_string;

constexpr auto kHandlerWait = std::chrono::seconds(10);
constexpr auto kHandlerPoll = std::chrono::milliseconds(20);

// Keeps this code mapped for the process's life: a thread left to finish must not return into a library that was closed.
void keep_this_code() {
#if defined(_WIN32)
    HMODULE self = nullptr;
    (void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                             reinterpret_cast<LPCWSTR>(&keep_this_code), &self);
#else
    Dl_info self{};
    if (dladdr(reinterpret_cast<void*>(&keep_this_code), &self) != 0 && self.dli_fname != nullptr) {
        (void)dlopen(self.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE);   // a program's own code is never closed
    }
#endif
}

}  // namespace

bool run_handler(const BrowserHandler& handler, const std::string& url, const std::function<bool()>& stopping) {
    if (!handler.start(url)) return false;
    const auto until = handler.now() + kHandlerWait;
    for (;;) {
        if (const auto opened = handler.ended()) return *opened;
        if (stopping() || handler.now() >= until) break;
        handler.pause(kHandlerPoll);
    }
    handler.leave();
    return true;
}

struct UrlOpener::Shared {
    std::mutex mutex;
    std::condition_variable wake;    // the opener's thread: an address, or the end
    std::condition_variable ended;   // the opener's end: its thread is done
    std::deque<std::string> queue;
    bool stop = false;
    bool done = false;
};

UrlOpener::UrlOpener(Browser browser, std::chrono::milliseconds close_wait)
    : shared_(std::make_shared<Shared>()), close_wait_(close_wait) {
    // The thread holds its share of the state and its browser, and nothing of the opener's: it may outlive it.
    thread_ = std::thread([shared = shared_, browser = std::move(browser)] {
        const std::function<bool()> stopping = [&shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            return shared->stop;
        };
        std::unique_lock<std::mutex> lock(shared->mutex);
        for (;;) {
            shared->wake.wait(lock, [&] { return shared->stop || !shared->queue.empty(); });
            if (shared->stop) break;
            std::string url;
            url.swap(shared->queue.front());   // a move may leave a short one's bytes behind
            shared->queue.pop_front();
            lock.unlock();
            if (!browser || !browser(url, stopping)) {
                std::fprintf(stderr, "nexus window: the system could not open a link of %zu bytes\n", url.size());
            }
            secure_wipe_string(url);
            lock.lock();
        }
        shared->done = true;
        shared->ended.notify_all();
    });
}

UrlOpener::~UrlOpener() {
    bool done = false;
    {
        std::unique_lock<std::mutex> lock(shared_->mutex);
        shared_->stop = true;
        for (auto& url : shared_->queue) secure_wipe_string(url);
        shared_->queue.clear();
        shared_->wake.notify_all();
        done = shared_->ended.wait_for(lock, close_wait_, [&] { return shared_->done; });
    }
    if (done) {
        thread_.join();
    } else {
        std::fprintf(stderr, "nexus window: a link was still being opened when the window closed; left to finish\n");
        keep_this_code();
        thread_.detach();
    }
}

bool UrlOpener::open(std::string url) {
    if (!web_link(url)) {
        std::fprintf(stderr, "nexus window: a link of %zu bytes is not http or https and was not opened\n", url.size());
        secure_wipe_string(url);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(shared_->mutex);
        shared_->queue.emplace_back().swap(url);
    }
    shared_->wake.notify_one();
    return true;
}

#if defined(_WIN32)

UrlOpener::Browser system_browser() {
    return [](const std::string& url, const std::function<bool()>&) {
        // COM for ShellExecuteW, on the opener's own thread, and ended with it.
        struct Com {
            HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            Com() = default;
            Com(const Com&) = delete;
            Com& operator=(const Com&) = delete;
            ~Com() {
                if (SUCCEEDED(hr)) CoUninitialize();
            }
        };
        thread_local const Com com;
        (void)com;
        // Bytes that are not UTF-8 fail, rather than open as another address.
        if (url.size() > 0x7fffffffu) return false;
        const int size = static_cast<int>(url.size());
        const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url.data(), size, nullptr, 0);
        if (n <= 0) return false;
        std::wstring wide(static_cast<std::size_t>(n), L'\0');
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url.data(), size, wide.data(), n) != n) {
            SecureZeroMemory(wide.data(), wide.size() * sizeof(wchar_t));
            return false;
        }
        const HINSTANCE rc = ShellExecuteW(nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        SecureZeroMemory(wide.data(), wide.size() * sizeof(wchar_t));
        return reinterpret_cast<INT_PTR>(rc) > 32;
    };
}

#elif defined(__APPLE__)

UrlOpener::Browser system_browser() {
    return [](const std::string& url, const std::function<bool()>&) {
        CFURLRef address = CFURLCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(url.data()),
                                                static_cast<CFIndex>(url.size()), kCFStringEncodingUTF8, nullptr);
        if (address == nullptr) return false;
        const OSStatus status = LSOpenCFURLRef(address, nullptr);
        CFRelease(address);
        return status == noErr;
    };
}

#else

namespace {

// The program's full path, from PATH's absolute directories; empty for none.
std::string on_path(const std::string& program) {
    std::string path;
    if (!core::platform::environment_value("PATH", path)) return {};
    for (std::size_t at = 0; at <= path.size();) {
        const std::size_t end = std::min(path.find(':', at), path.size());
        const std::string full = path.substr(at, end - at) + "/" + program;
        if (full.front() == '/' && end > at && ::access(full.c_str(), X_OK) == 0) return full;
        at = end + 1;
    }
    return {};
}

}  // namespace

UrlOpener::Browser system_browser() {
    return [](const std::string& url, const std::function<bool()>& stopping) {
        namespace cp = core::platform;
        cp::Process handler;
        BrowserHandler xdg_open;
        xdg_open.start = [&handler](const std::string& address) {
            cp::SpawnOptions options;
            options.argv = {on_path("xdg-open"), address};
            const int nothing = options.argv.front().empty() ? -1 : ::open("/dev/null", O_RDWR | O_CLOEXEC);
            options.handles = {{0, nothing}, {1, nothing}, {2, nothing}};
            options.defer_reap = true;   // left running, it is reaped when it ends
            const bool started = nothing >= 0 && cp::Process::spawn(options, handler).ok();
            if (nothing >= 0) (void)::close(nothing);
            secure_wipe_string(options.argv.back());
            return started;
        };
        xdg_open.ended = [&handler]() -> std::optional<bool> {
            bool ended = false;
            cp::ExitStatus status;
            if (!handler.poll(ended, status).ok()) return false;
            if (!ended) return std::nullopt;
            return !status.signaled && status.code == 0;
        };
        xdg_open.leave = [&handler] { handler.abandon_unreaped(); };
        xdg_open.now = [] { return std::chrono::steady_clock::now(); };
        xdg_open.pause = [](std::chrono::milliseconds wait) { std::this_thread::sleep_for(wait); };
        return run_handler(xdg_open, url, stopping);
    };
}

#endif

}  // namespace nexus::app::engine
