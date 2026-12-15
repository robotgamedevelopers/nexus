// Tests of the window's link opener (src/url_opener.h) over a stub browser (no link is opened).
//
// Unit: a test clock and stub handlers, no real time, no process started.
//   done      closing after the link was opened joins the opener's thread at once (no wait, nothing left running)
//   running   closing while the browser call is stuck waits the 2 s bound by the clock, then leaves the call; from the
//             close on, the call can borrow nothing of the window (what it would have touched is freed by then)
//   borrow    while the opener lives a borrow runs, so a failed link reaches the window's `unopened`
//   handed    handedBrowser (Android's): each link goes to `open` as it is; one it took calls no `unopened`, one it
//             refused (or no `open` at all) calls `unopened` once
//   (Windows) windows      the browser over a stub ShellExecuteW: refused, or not UTF-8, reaches `unopened`
//   (Linux)   handler      runOpener: exit 0 is true, non-zero is false, one that cannot start is false
//   (Linux)   stuckchild   a handler that never exits: true once the wait passes by the clock, and it is left, not
//                          waited on
//   (Linux)   closing      closing while the handler runs: the wait sees the stop and returns, the thread is joined,
//                          the handler left, and `unopened` is not called
//
// Functional: real threads and real time.
//   ordered   links are opened one at a time, in order, off the caller's thread
//   stuck     a browser call that does not return keeps the opener's end waiting 2 s at most (a window still closes),
//             and the call, once it returns, ends its thread on its own
//   opener    (Linux) the window's xdg-open run: a handler that fails is false, one that succeeds is true, a missing
//             program is false, one still running at the end of the wait is true, and nothing a handler prints (gio
//             prints the URL it failed on) reaches the window's stderr

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32) && !defined(__APPLE__)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "url_opener.h"

namespace {

using namespace nexus;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

using Clock = std::chrono::steady_clock;

void ordered() {
    struct Seen {
        std::mutex mutex;
        std::vector<std::string> urls;
        std::thread::id thread;
    };
    auto seen = std::make_shared<Seen>();
    {
        UrlOpener urls([seen](const std::string& url, OpenerCall&) {
            std::lock_guard<std::mutex> lock(seen->mutex);
            seen->urls.push_back(url);
            seen->thread = std::this_thread::get_id();
        });
        urls.open("https://a.example/1");
        urls.open("https://a.example/2");
        const Clock::time_point until = Clock::now() + std::chrono::seconds(5);
        while (urls.opened() < 2 && Clock::now() < until) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(urls.opened() == 2);
    }
    std::lock_guard<std::mutex> lock(seen->mutex);
    CHECK((seen->urls == std::vector<std::string>{"https://a.example/1", "https://a.example/2"}));
    CHECK(seen->thread != std::this_thread::get_id());
}

void stuck() {
    // The browser call blocks until the test lets it go; everything it touches is shared, so that it outlives the
    // opener.
    struct Gate {
        std::mutex mutex;
        std::condition_variable cv;
        bool entered = false;
        bool release = false;
        std::atomic<bool> returned{false};
    };
    auto gate = std::make_shared<Gate>();
    Clock::time_point closed;
    const Clock::time_point start = Clock::now();
    {
        UrlOpener urls([gate](const std::string&, OpenerCall&) {
            std::unique_lock<std::mutex> lock(gate->mutex);
            gate->entered = true;
            gate->cv.notify_all();
            gate->cv.wait(lock, [&] { return gate->release; });
            gate->returned = true;
        });
        urls.open("https://stuck.example/");
        std::unique_lock<std::mutex> lock(gate->mutex);
        CHECK(gate->cv.wait_for(lock, std::chrono::seconds(5), [&] { return gate->entered; }));
    }
    closed = Clock::now();
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(closed - start).count();
    CHECK(took >= 1500 && took < 4000);     // the 2 s wait, not the stuck call's
    CHECK(!gate->returned);
    {
        std::lock_guard<std::mutex> lock(gate->mutex);
        gate->release = true;
    }
    gate->cv.notify_all();
    const Clock::time_point until = Clock::now() + std::chrono::seconds(5);
    while (!gate->returned && Clock::now() < until) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(gate->returned);
    // A beat for the detached thread to leave serve() (it holds its own share of the state).
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

// A clock that moves only when the opener pauses on it (by the pause, or not at all when frozen), so that the 2 s bound
// passes in no real time, or never.
struct TestClock {
    std::atomic<long long> ms{0};
    bool frozen = false;
    OpenerClock clock() {
        return {[this] { return Clock::time_point(std::chrono::milliseconds(ms.load())); },
                [this](std::chrono::milliseconds wait) {
                    if (!frozen) ms += wait.count();
                    std::this_thread::yield();
                }};
    }
};

// Waits, in no real time, until `done` holds; a test whose code is broken hangs here and fails on ctest's timeout.
template <typename F>
void until(F done) {
    while (!done()) std::this_thread::yield();
}

void done() {
    auto seen = std::make_shared<std::atomic<int>>(0);
    // Slow to let go (its copy in the thread is the last to go): a close that left the thread, rather than joined it,
    // returns while the thread still holds it.
    struct Slow {
        std::shared_ptr<std::atomic<int>> seen;
        Slow(std::shared_ptr<std::atomic<int>> s) : seen(std::move(s)) {}
        Slow(const Slow&) = default;
        // Slow by work, not by yields: 20000 sched_yield calls on a loaded Linux machine each gave up a whole time
        // slice, and the join this checks took past the test's 30 s (seen under ctest -j beside the window's tests).
        ~Slow() {
            volatile unsigned spin = 0;
            for (unsigned i = 0; i < 2000000; ++i) spin = spin + i;
        }
    };
    TestClock time;
    time.frozen = true;     // a close that waited on the clock would never end
    {
        UrlOpener urls([slow = Slow(seen)](const std::string&, OpenerCall&) { ++*slow.seen; }, time.clock());
        urls.open("https://a.example/done");
        until([&] { return urls.opened() == 1; });
    }
    // Joined: the thread has ended and let go of its browser, and the close took no time on the clock.
    CHECK(seen.use_count() == 1);
    CHECK(*seen == 1);
    CHECK(time.ms.load() == 0);
}

void running() {
    struct Call {
        std::mutex mutex;
        std::condition_variable cv;
        bool entered = false;
        bool release = false;
        bool stopping = false;
        bool borrowed = false;      // the borrow ran (it must not, once the opener is closed)
        bool refused = false;       // borrow() said no
        bool returned = false;
    };
    auto call = std::make_shared<Call>();
    // What the window lends the browser: freed once the opener is closed, as main.cpp's App is when main returns.
    auto window = std::make_unique<int>(7);
    int* lent = window.get();
    TestClock time;
    {
        UrlOpener urls(
            [call, lent](const std::string&, OpenerCall& opener) {
                std::unique_lock<std::mutex> lock(call->mutex);
                call->entered = true;
                call->cv.notify_all();
                call->cv.wait(lock, [&] { return call->release; });
                call->stopping = opener.stopping();
                lock.unlock();
                const bool ran = opener.borrow([&] { *lent += 1; });
                lock.lock();
                call->borrowed = ran;
                call->refused = !ran;
                call->returned = true;
                call->cv.notify_all();
            },
            time.clock());
        urls.open("https://stuck.example/");
        std::unique_lock<std::mutex> lock(call->mutex);
        call->cv.wait(lock, [&] { return call->entered; });
    }
    // The close waited the bound on the clock (2 s and a poll at most), not the stuck call.
    CHECK(time.ms.load() >= 2000 && time.ms.load() < 2100);
    window.reset();
    {
        std::unique_lock<std::mutex> lock(call->mutex);
        CHECK(!call->returned);
        call->release = true;
        call->cv.notify_all();
        call->cv.wait(lock, [&] { return call->returned; });
        CHECK(call->stopping);
        CHECK(call->refused);
        CHECK(!call->borrowed);
    }
    // The detached thread ends and lets go of its browser.
    until([&] { return call.use_count() == 1; });
}

void borrow() {
    auto unopened = std::make_shared<std::atomic<int>>(0);
    auto ran = std::make_shared<std::atomic<bool>>(false);
    TestClock time;
    time.frozen = true;
    {
        UrlOpener urls(
            [unopened, ran](const std::string&, OpenerCall& call) {
                *ran = call.borrow([&] { ++*unopened; });
            },
            time.clock());
        urls.open("https://a.example/no-browser");
        until([&] { return urls.opened() == 1; });
    }
    CHECK(*ran);
    CHECK(*unopened == 1);
}

#if defined(_WIN32)
// Windows: the browser over a stub ShellExecuteW. A link it opens calls nothing more; one it refuses, or one never handed
// to it (not UTF-8), reaches the window's `unopened`, so the window hidden for the browser shows again.
void windows() {
    TestClock time;
    time.frozen = true;
    struct Run {
        int handed = 0;         // calls of ShellExecuteW
        bool exact = false;     // it was given the link as it is, in UTF-16
        int unopened = 0;
    };
    const auto run = [&](bool opens, const std::string& url) {
        auto r = std::make_shared<Run>();
        {
            UrlOpener urls(windowsBrowser(
                               [r, opens](const std::wstring& wide) {
                                   ++r->handed;
                                   r->exact = wide == L"https://a.example/sign-in";
                                   return opens;
                               },
                               [r] { ++r->unopened; }),
                           time.clock());
            urls.open(url);
            until([&] { return urls.opened() == 1; });
        }
        return *r;
    };
    Run r = run(true, "https://a.example/sign-in");
    CHECK(r.handed == 1 && r.exact && r.unopened == 0);
    r = run(false, "https://a.example/sign-in");
    CHECK(r.handed == 1 && r.exact && r.unopened == 1);
    r = run(true, std::string("https://a.example/\xff"));
    CHECK(r.handed == 0 && r.unopened == 1);
}
#endif

void handed() {
    struct Seen {
        std::mutex mutex;
        std::vector<std::string> urls;
        bool take = true;
    };
    auto seen = std::make_shared<Seen>();
    auto unopened = std::make_shared<std::atomic<int>>(0);
    TestClock time;
    time.frozen = true;
    {
        UrlOpener urls(handedBrowser(
                           [seen](const std::string& url) {
                               std::lock_guard<std::mutex> lock(seen->mutex);
                               seen->urls.push_back(url);
                               return seen->take;
                           },
                           [unopened] { ++*unopened; }),
                       time.clock());
        urls.open("https://claude.ai/oauth/authorize?code=true&state=FAKEstate");
        until([&] { return urls.opened() == 1; });
        CHECK(*unopened == 0);
        {
            std::lock_guard<std::mutex> lock(seen->mutex);
            seen->take = false;
        }
        urls.open("https://a.example/no-browser");
        until([&] { return urls.opened() == 2; });
    }
    CHECK(*unopened == 1);
    std::lock_guard<std::mutex> lock(seen->mutex);
    CHECK((seen->urls ==
           std::vector<std::string>{"https://claude.ai/oauth/authorize?code=true&state=FAKEstate",
                                    "https://a.example/no-browser"}));
    // Nothing handed: every link is said as not opened.
    auto none = std::make_shared<std::atomic<int>>(0);
    {
        UrlOpener urls(handedBrowser({}, [none] { ++*none; }), time.clock());
        urls.open("https://a.example/nothing-handed");
        until([&] { return urls.opened() == 1; });
    }
    CHECK(*none == 1);
}

#if !defined(_WIN32) && !defined(__APPLE__)
// Handlers that are never started: each answers poll() with what the test set, and records what the opener did.
struct TestHandlers final : HandlerProcesses {
    std::mutex mutex;
    bool starts = true;
    State answer = State::Running;
    std::vector<std::string> started;
    std::vector<long> left;
    std::atomic<int> polls{0};
    bool start(const char* program, const std::string& url, long* id) override {
        std::lock_guard<std::mutex> lock(mutex);
        if (!starts) return false;
        started.push_back(std::string(program) + " " + url);
        *id = static_cast<long>(started.size());
        return true;
    }
    State poll(long) override {
        ++polls;
        std::lock_guard<std::mutex> lock(mutex);
        return answer;
    }
    void leave(long id) override {
        std::lock_guard<std::mutex> lock(mutex);
        left.push_back(id);
    }
};

void handler() {
    TestClock time;
    const auto wait = std::chrono::milliseconds(10000);
    TestHandlers ok;
    ok.answer = HandlerProcesses::State::Succeeded;
    CHECK(runOpener(ok, time.clock(), "xdg-open", "https://a.example/", wait));
    CHECK((ok.started == std::vector<std::string>{"xdg-open https://a.example/"}));
    CHECK(ok.left.empty());
    TestHandlers fails;
    fails.answer = HandlerProcesses::State::Failed;
    CHECK(!runOpener(fails, time.clock(), "xdg-open", "https://a.example/", wait));
    CHECK(fails.left.empty());
    TestHandlers missing;
    missing.starts = false;
    CHECK(!runOpener(missing, time.clock(), "xdg-open", "https://a.example/", wait));
    CHECK(time.ms.load() == 0);
}

void stuckchild() {
    TestClock time;
    TestHandlers stuck;
    CHECK(runOpener(stuck, time.clock(), "xdg-open", "https://a.example/", std::chrono::milliseconds(10000)));
    CHECK(time.ms.load() >= 10000 && time.ms.load() < 10100);
    CHECK((stuck.left == std::vector<long>{1}));
}

void closing() {
    auto handlers = std::make_shared<TestHandlers>();
    auto unopened = std::make_shared<std::atomic<int>>(0);
    TestClock handlerTime;
    handlerTime.frozen = true;      // the handler's wait never passes: only the close ends it
    TestClock closeTime;
    closeTime.frozen = true;        // a close that had to wait out the bound would never end
    {
        const OpenerClock handlerClock = handlerTime.clock();
        UrlOpener urls(
            [handlers, unopened, handlerClock](const std::string& url, OpenerCall& call) {
                const auto stopping = [&call] { return call.stopping(); };
                if (!runOpener(*handlers, handlerClock, "xdg-open", url, std::chrono::milliseconds(10000), stopping)) {
                    call.borrow([&] { ++*unopened; });
                }
            },
            closeTime.clock());
        urls.open("https://a.example/stuck-handler");
        until([&] { return handlers->polls.load() > 0; });
    }
    CHECK(handlers.use_count() == 1);   // joined
    CHECK((handlers->left == std::vector<long>{1}));
    CHECK(*unopened == 0);
}
#endif

#if !defined(_WIN32) && !defined(__APPLE__)
// A handler script in the test's working directory: prints its argument on stderr and stdout, then `body`.
std::string handler(const char* name, const char* body) {
    const std::string path = std::string("./") + name;
    FILE* f = std::fopen(path.c_str(), "w");
    std::fprintf(f, "#!/bin/sh\necho \"handler saw $1\" >&2\necho \"handler saw $1\"\n%s\n", body);
    std::fclose(f);
    chmod(path.c_str(), 0700);
    return path;
}

void opener() {
    const std::string fails = handler("opener-fails.sh", "exit 4");
    const std::string opens = handler("opener-opens.sh", "exit 0");
    const std::string lingers = handler("opener-lingers.sh", "sleep 2; exit 0");
    const std::string url = "https://example.invalid/secret-state";

    // The test's own stderr goes to a file while the handlers run: nothing of theirs may land in it.
    std::fflush(stderr);
    const int saved = dup(2);
    const int capture = open("opener-stderr.txt", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    dup2(capture, 2);
    SystemHandlers handlers;
    const OpenerClock clock = OpenerClock::real();
    const bool failed = runOpener(handlers, clock, fails.c_str(), url, std::chrono::milliseconds(5000));
    const bool opened = runOpener(handlers, clock, opens.c_str(), url, std::chrono::milliseconds(5000));
    const bool missing = runOpener(handlers, clock, "./opener-not-there", url, std::chrono::milliseconds(5000));
    const auto before = Clock::now();
    const bool lingering = runOpener(handlers, clock, lingers.c_str(), url, std::chrono::milliseconds(200));
    const auto waited = Clock::now() - before;
    std::fflush(stderr);
    dup2(saved, 2);
    close(saved);
    close(capture);

    CHECK(!failed);
    CHECK(opened);
    CHECK(!missing);
    CHECK(lingering);
    CHECK(waited < std::chrono::milliseconds(1500));
    struct stat info{};
    CHECK(stat("opener-stderr.txt", &info) == 0 && info.st_size == 0);
}
#endif

struct Case {
    const char* name;
    void (*run)();
};

const Case kCases[] = {
    {"done", done},
    {"running", running},
    {"borrow", borrow},
    {"handed", handed},
#if defined(_WIN32)
    {"windows", windows},
#endif
#if !defined(_WIN32) && !defined(__APPLE__)
    {"handler", handler},
    {"stuckchild", stuckchild},
    {"closing", closing},
#endif
    {"ordered", ordered},
    {"stuck", stuck},
#if !defined(_WIN32) && !defined(__APPLE__)
    {"opener", opener},
#endif
};

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: nexus_url_opener_tests <case>\n");
        return 2;
    }
    for (const Case& c : kCases) {
        if (std::strcmp(argv[1], c.name) == 0) {
            c.run();
            if (failures != 0) {
                std::fprintf(stderr, "url_opener %s: %d check(s) failed\n", c.name, failures);
                return 1;
            }
            std::printf("url_opener %s: ok\n", c.name);
            return 0;
        }
    }
    std::fprintf(stderr, "url_opener: no case %s\n", argv[1]);
    return 2;
}
