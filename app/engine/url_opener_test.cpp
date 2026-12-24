// The window's opener of links (app/engine/url_opener.h): in order, off the caller's thread, web addresses alone, and an
// end that a browser which never answers does not hold. The browser here is a stub: nothing is opened.
//
//   app_engine_url_opener_test rules     what is an address, and what comes of the program it is handed to: a made-up clock
//   app_engine_url_opener_test thread    the opener's own thread, for real
#include "app/engine/url_opener.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace engine = nexus::app::engine;

namespace {

int failures = 0;

void check(bool passed, const char* message) {
    if (passed) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
}

struct Seen {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::string> urls;
    std::thread::id thread;
    bool release = false, left = false;
};

void rules() {
    for (const char* good : {"https://a.test/1", "HTTP://a.test/$(x);y'z", "http://a"}) check(engine::web_link(good), "a web address is one");
    for (const char* bad : {"file:///etc/passwd", "-a Terminal", "https://a.test/ x", "https://a.test/\n", "javascript:1", "", "http://"}) {
        check(!engine::web_link(bad), "nothing else is");
    }
    // The program an address is handed to: how it ends, whether it is left, and after how long.
    struct Case {
        const char* what;
        bool starts;
        int ends_after;      // looks at it, -1 for never
        bool succeeds;
        int stops_after;     // the opener closes, -1 for never
        bool opened, left;
    };
    for (const Case& c : {Case{"it ends well", true, 2, true, -1, true, false}, Case{"it fails", true, 0, false, -1, false, false},
                          Case{"it cannot start", false, -1, false, -1, false, false},
                          Case{"it never ends", true, -1, false, -1, true, true},
                          Case{"the opener closes meanwhile", true, -1, false, 3, true, true}}) {
        std::chrono::steady_clock::time_point clock{};
        const auto began = clock;
        int looks = 0;
        bool left = false;
        std::string given;
        engine::BrowserHandler handler;
        handler.start = [&](const std::string& url) {
            given = url;
            return c.starts;
        };
        handler.ended = [&]() -> std::optional<bool> {
            return looks++ == c.ends_after ? std::optional<bool>(c.succeeds) : std::nullopt;
        };
        handler.leave = [&] { left = true; };
        handler.now = [&] { return clock; };
        handler.pause = [&](std::chrono::milliseconds wait) { clock += wait; };
        const bool opened = engine::run_handler(handler, "https://a.test/$(x)", [&] { return c.stops_after >= 0 && looks > c.stops_after; });
        check(opened == c.opened && left == c.left && given == "https://a.test/$(x)", c.what);
        const bool waited = clock - began >= std::chrono::seconds(10);
        check(waited == (c.starts && c.ends_after < 0 && c.stops_after < 0) && clock - began < std::chrono::seconds(11), "and it is waited for ten seconds at most");
    }
}

void thread() {
    const auto seen = std::make_shared<Seen>();
    {
        engine::UrlOpener opener([seen](const std::string& url, const std::function<bool()>&) {
            std::lock_guard<std::mutex> lock(seen->mutex);
            seen->urls.push_back(url);
            seen->thread = std::this_thread::get_id();
            seen->changed.notify_all();
            return seen->urls.size() != 1;   // the first is not opened: the next still is
        });
        check(opener.open("https://a.test/1"), "a web address is taken");
        for (const char* bad : {"file:///etc/passwd", "-a Terminal", "https://a.test/ x", "javascript:1", "", "http://"}) {
            check(!opener.open(bad), "only a web address is");
        }
        check(opener.open("HTTP://a.test/$(x);y'z"), "what a shell would read is an address's own");
        std::unique_lock<std::mutex> lock(seen->mutex);
        check(seen->changed.wait_for(lock, std::chrono::seconds(30), [&] { return seen->urls.size() == 2; }), "both are opened");
        check(seen->urls == std::vector<std::string>({"https://a.test/1", "HTTP://a.test/$(x);y'z"}), "in order, as given");
        check(seen->thread != std::this_thread::get_id(), "on a thread of the opener's own");
    }
    // A browser that hangs, and one that waits for the end: neither holds the close, and what was queued is dropped.
    const auto stuck = std::make_shared<Seen>();
    {
        engine::UrlOpener opener(
            [stuck](const std::string& url, const std::function<bool()>&) {
                std::unique_lock<std::mutex> lock(stuck->mutex);
                stuck->urls.push_back(url);
                stuck->changed.notify_all();
                stuck->changed.wait(lock, [&] { return stuck->release; });
                stuck->left = true;
                stuck->changed.notify_all();
                return true;
            },
            std::chrono::milliseconds(0));
        check(opener.open("https://a.test/1") && opener.open("https://a.test/2"), "two are asked for");
        std::unique_lock<std::mutex> lock(stuck->mutex);
        check(stuck->changed.wait_for(lock, std::chrono::seconds(30), [&] { return !stuck->urls.empty(); }), "the first is at work");
    }
    {
        std::unique_lock<std::mutex> lock(stuck->mutex);
        stuck->release = true;
        stuck->changed.notify_all();
        check(stuck->changed.wait_for(lock, std::chrono::seconds(30), [&] { return stuck->left; }), "it finishes by itself");
        check(stuck->urls.size() == 1, "what was queued is dropped");
    }
    const auto waits = std::make_shared<Seen>();
    {
        engine::UrlOpener opener(
            [waits](const std::string&, const std::function<bool()>& stopping) {
                {
                    std::lock_guard<std::mutex> lock(waits->mutex);
                    waits->release = true;
                    waits->changed.notify_all();
                }
                while (!stopping()) std::this_thread::yield();
                waits->left = true;
                return true;
            },
            std::chrono::seconds(30));
        check(opener.open("https://a.test/1"), "one is asked for");
        std::unique_lock<std::mutex> lock(waits->mutex);
        check(waits->changed.wait_for(lock, std::chrono::seconds(30), [&] { return waits->release; }), "it is at work");
    }
    check(waits->left, "one that waits is told of the end, and waited for");
}

}  // namespace

int main(int argc, char** argv) {
    const std::string part = argc == 2 ? argv[1] : "";
    if (part == "rules") {
        rules();
    } else if (part == "thread") {
        thread();
    } else {
        return 2;
    }
    if (failures == 0) std::printf("PASS the opener of links: %s\n", part.c_str());
    return failures == 0 ? 0 : 1;
}
