// nexus core, layer 2: boot and fallback core. boot.h says what each call promises; CoreBoot.tla names each step.
#include "boot/boot.h"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "crypto/pq_sign.h"

namespace nexus::core::boot {

using namespace platform;

const char* const launchd_label = "com.robotgamedevelopers.nexus-core";
const char* const systemd_unit = "nexus-core.service";

namespace {

#if defined(_WIN32)
const char* const executable_name = "core.exe";
const char* const boot_name = "boot.exe";
#else
const char* const executable_name = "core";
const char* const boot_name = "boot";
#endif
const std::size_t max_build = std::size_t(256) << 20;  // a build or launcher past this is refused
volatile std::sig_atomic_t g_stop = 0;
void on_stop_signal(int) { g_stop = 1; }

class SystemClock : public Clock {
public: std::int64_t now_ms() override {
        using namespace std::chrono;
        return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }
    void sleep_ms(int ms) override { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
};

Status refuse(Code code, const std::string& what) { return Status{code, 0, what}; }

std::string build(const std::string& root, const std::string& id) { return root + "/cores/" + id; }
std::string mark(const std::string& root, const std::string& id, const char* name) { return build(root, id) + "/" + name; }
std::string executable_of(const std::string& root, const std::string& id) { return build(root, id) + "/" + executable_name; }

bool valid_id(const std::string& id) {
    return id.size() == 16 && id.find_first_not_of("0123456789abcdef") == std::string::npos;
}

// Probes whether `path` exists (ok or too_long with limit 0) vs is missing (`Code::not_found`). Any real OS/read
// error is returned so callers never mistake an unreadable marker for its absence.
bool probe_or(const std::string& path, Status& err) {
    std::string bytes;
    Status s = read_file(path, 0, bytes);
    if (s.ok() || s.code == Code::too_long) { err = Status{}; return true; }
#if defined(ELOOP)
    if (s.code == Code::invalid && s.os_error == ELOOP) { err = Status{}; return false; }
#endif
    err = (s.code == Code::not_found) ? Status{} : std::move(s);
    return false;
}

Status probe_good(const std::string& root, const std::string& id, bool& is_good) {
    is_good = false;
    Status s;
    if (id.empty() || !probe_or(executable_of(root, id), s) || !probe_or(mark(root, id, "good"), s)) return s;
    bool has_refused = probe_or(mark(root, id, "refused"), s);
    if (s.ok()) is_good = !has_refused;
    return s;
}

Status write_text(const std::string& path, const std::string& text) { return durable_replace(path, text.data(), text.size()); }

std::string sanitize_single_line(std::string text) {
    for (char& c : text) {
        if (c == '\n' || c == '\r') c = ' ';
    }
    return text;
}

void write_fallback_notice(const std::string& root, const std::string& current, const std::string& fallback,
                           const std::string& detail) {
    const std::string body = "reason=judge_lock_busy\ncurrent=" + current + "\nfallback=" + fallback +
                             "\ndetail=" + sanitize_single_line(detail) + "\n";
    if (Status ws = write_text(root + "/boot.fallback", body); !ws.ok()) {
        std::fprintf(stderr, "nexus core boot: fallback notice write failed (%s)\n", ws.what.c_str());
    }
}

void clear_fallback_notice(const std::string& root) { (void)remove_file(root + "/boot.fallback"); }

Status acquire_judge_lock(const std::string& root, const std::string& id, Clock& clock, Lock& out) {
    Status js;
    for (int tries = 0; tries < 50; ++tries) {
        js = Lock::try_acquire(build(root, id) + "/judge.lock", out);
        if (js.code != Code::busy) break;
        clock.sleep_ms(1);
    }
    return js;
}

// How many first starts of a build may begin before one that was cut short (its launcher or the host died) gets it
// refused: a power loss is not the build's fault, and a build that takes the host down every time is refused all the
// same, after this many (CoreBoot.tla's FirstStarts).
constexpr int kFirstStarts = 3;

// The first starts begun, from the `tried` mark: "tried <n>", or "tried" (one) as it was written before.
// first_starts() is defined in namespace nexus::core::boot below.

// The build a link names; empty when the link is missing or names no build.
std::string read_link(const std::string& root, const char* name) {
    std::string text;
    if (!read_file(root + "/" + name, 64, text).ok()) return std::string();
    if (!text.empty() && text.back() == '\n') text.pop_back();
    return valid_id(text) ? text : std::string();
}

std::string content_id(const std::string& bytes) {
    const auto d = crypto::sha256(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
    return crypto::bytes_to_hex(d.data(), 8);
}

std::string describe(const ExitStatus& e) { return (e.signaled ? "signal " : "exit code ") + std::to_string(e.code); }

// Tells the observer each step; true when the call must stop there.
struct Reporter {
    Observer* observer;
    int count = 0;
    bool operator()(Step step, const std::string& id, const char* next = "") {
        if (observer == nullptr) return false;
        observer->seen(step, id, next);
        return ++count == observer->stop_after;
    }
};

Status stopped(Step step) { return refuse(Code::os, "stopped after step " + std::to_string(static_cast<int>(step))); }

bool printable_absolute(const std::string& path) {
    if (path.empty() || path[0] != '/') return false;
    for (unsigned char c : path) if (c < 0x20 || c == 0x7f) return false;
    return true;
}

std::string escaped(const std::string& s, Service kind) {
    std::string out;
    for (char c : s) {
        if (kind == Service::launchd) {
            if (c == '&') out += "&amp;";
            else if (c == '<') out += "&lt;";
            else if (c == '>') out += "&gt;";
            else if (c == '"') out += "&quot;";
            else if (c == '\'') out += "&apos;";
            else out += c;
        } else {
            // Inside systemd's double quotes: C escapes for \ and ", %% for a specifier's %, $$ for a variable's $.
            if (c == '\\' || c == '"') out += '\\';
            if (c == '%' || c == '$') out += c;
            out += c;
        }
    }
    return out;
}

}  // namespace

Clock& system_clock() {
    static SystemClock clock;
    return clock;
}

Status install(const std::string& root, const std::string& executable, std::string& id, Observer* observer) {
    Status s = durable_make_directory(root); if (!s.ok()) return s;
    Lock lock;
    if (!(s = Lock::try_acquire(root + "/install.lock", lock)).ok()) return s;
    std::string bytes;
    if (!(s = read_file(executable, max_build, bytes)).ok()) return s;
    if (bytes.empty()) return refuse(Code::invalid, "install " + executable + ": empty file");
    id = content_id(bytes);
    const std::string call = "install " + executable + " as " + id;
    if (probe_or(mark(root, id, "refused"), s)) return refuse(Code::invalid, call + ": it failed its first start before");
    if (!s.ok()) return s;
    // Its directory reaches the disk before the build is written into it, and the build before `current` names it.
    const std::string exe_path = executable_of(root, id);
    bool need_write = !probe_or(exe_path, s);
    if (!s.ok()) return s;
    if (!need_write) {
        std::string existing;
        if (!(s = read_file(exe_path, max_build, existing)).ok()) return s;
        if (existing != bytes) return refuse(Code::invalid, call + ": placed build bytes mismatch content id");
    }
    if (read_link(root, "current") == id) return refuse(Code::exists, call + ": it is current already");
    if (need_write) {
        if (!(s = durable_make_directory(root + "/cores")).ok() || !(s = durable_make_directory(build(root, id))).ok()) return s;
        if (!(s = durable_replace(exe_path, bytes.data(), bytes.size(), true)).ok()) return s;
    }
    Reporter report{observer};
    if (report(Step::place, id)) return stopped(Step::place);
    if (!(s = write_text(root + "/current", id + "\n")).ok()) return s;
    if (report(Step::link, id)) return stopped(Step::link);
    return Status{};
}

Status install_boot(const std::string& root, const std::string& executable) {
    Status s = durable_make_directory(root); if (!s.ok()) return s;
    Lock lock;
    if (!(s = Lock::try_acquire(root + "/install.lock", lock)).ok()) return s;
    std::string bytes;
    if (!(s = read_file(executable, max_build, bytes)).ok()) return s;
    if (bytes.empty()) return refuse(Code::invalid, "install_boot " + executable + ": empty file");
    return durable_replace(root + "/" + boot_name, bytes.data(), bytes.size(), true);
}

Status mark_good(const std::string& root, const std::string& id) {
    const std::string call = "mark_good " + id;
    if (!valid_id(id)) return refuse(Code::invalid, call + ": not a build id");
    Status s;
    if (!probe_or(executable_of(root, id), s)) return !s.ok() ? s : refuse(Code::not_found, call + ": no such build under " + root);
    Lock jlock;
    if (!(s = Lock::try_acquire(build(root, id) + "/judge.lock", jlock)).ok()) return s;
    if (probe_or(mark(root, id, "refused"), s)) return refuse(Code::invalid, call + ": the build was refused");
    if (!s.ok()) return s;
    return write_text(mark(root, id, "good"), "good\n");
}

int first_starts(const std::string& root, const std::string& id) {
    std::string text;
    if (!read_file(mark(root, id, "tried"), 64, text).ok()) {
        return 0;
    }
    int n = 1;
    if (text.rfind("tried ", 0) == 0) {
        n = std::atoi(text.c_str() + 6);
    }
    return n < 1 ? 1 : n;
}

Status read_fallback_status(const std::string& root, FallbackStatus& out) {
    out = FallbackStatus{};
    std::string text;
    Status s = read_file(root + "/boot.fallback", 4096, text);
    if (s.code == Code::not_found) return Status{};
    if (!s.ok()) return s;
    for (std::size_t pos = 0; pos < text.size();) {
        const std::size_t nl = text.find('\n', pos);
        std::string line = nl == std::string::npos ? text.substr(pos) : text.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t eq = line.find('=');
        if (eq != std::string::npos) {
            const std::string key = line.substr(0, eq), val = line.substr(eq + 1);
            if (key == "reason") {
                out.active = !val.empty();
                out.judge_lock_busy = (val == "judge_lock_busy");
            } else if (key == "current") {
                out.current_id = val;
            } else if (key == "fallback") {
                out.fallback_id = val;
            } else if (key == "detail") {
                out.detail = val;
            }
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    return Status{};
}

void install_stop_signals() {
    g_stop = 0;
    std::signal(SIGTERM, on_stop_signal);
    std::signal(SIGINT, on_stop_signal);
}

void clear_stop_signal() { g_stop = 0; }
void request_stop() { g_stop = 1; }

Status launch(const std::string& root, Clock& clock, const LaunchOptions& options, ExitStatus& ended, Observer* observer) {
    if (options.poll_ms <= 0 || options.deadline_ms < 0) {
        return refuse(Code::invalid, "launch " + root + ": poll_ms must be positive and deadline_ms non-negative");
    }
    Lock lock;
    Status s = Lock::try_acquire(root + "/boot.lock", lock); if (!s.ok()) return s;
    Reporter report{observer};
    const std::string current = read_link(root, "current"), fallback = read_link(root, "fallback");
    Handle lifeline;  // the launcher's end; the build's standard input is the other
    Process process;
    auto spawn = [&](const std::string& id) {
        Handle theirs; Status r = local_pair(lifeline, theirs);
        if (!r.ok()) return r;
        SpawnOptions o{{executable_of(root, id), "run", root, id}, true, {}, "", {{0, theirs.get()}}, {}};
        for (int n : {1, 2}) { native_handle h = standard_handle(n); if (h != invalid_handle) o.handles.push_back({n, h}); }
        return Process::spawn(o, process);
    };
    auto reap_child = [&](ExitStatus& st_out, bool graceful = false) -> Status {
        lifeline.reset(); if (!process.running()) { return Status{}; }
        if (graceful) { bool done = false; for (int i = 0; i < 200; ++i) { Status ps = process.poll(done, st_out); if (!ps.ok() || done) { return ps; } clock.sleep_ms(10); } }
        Status ks = process.kill_group(), ws = process.wait(st_out); return !ks.ok() ? ks : ws;
    };
    auto finish = [&](const std::string& id) {
        bool done = false;
        Status r;
        while (!done && !g_stop) { if (!(r = process.poll(done, ended)).ok()) { return r; } if (!done) { clock.sleep_ms(options.poll_ms); } }
        if (!done) { r = reap_child(ended, true); return !r.ok() ? r : (report(Step::termstop, id) ? stopped(Step::termstop) : Status{}); }
        return !r.ok() ? r : (report(Step::ended, id) ? stopped(Step::ended) : Status{});
    };
    // The fallback in place of `current`: started only when it is good.
    auto start_fallback = [&](const std::string& why, bool judge_busy = false) {
        bool fallback_good = false;
        Status r = probe_good(root, fallback, fallback_good); if (!r.ok()) return r;
        if (!fallback_good) return refuse(Code::not_found, "launch " + root + ": no bootable core: " + why + ", and no good fallback");
        if (judge_busy) write_fallback_notice(root, current, fallback, why);
        else clear_fallback_notice(root);
        if (!(r = spawn(fallback)).ok()) {
            if (judge_busy) clear_fallback_notice(root);
            return r;
        }
        return report(Step::spawn, fallback) ? stopped(Step::spawn) : finish(fallback);
    };
    auto promote = [&](const std::string& id) {
        return fallback == id ? Status{} : write_text(root + "/fallback", id + "\n");
    };

    bool current_good = false;
    if (!(s = probe_good(root, current, current_good)).ok()) return s;
    if (current_good) {
        if (report(Step::start, current, "prepromote")) return stopped(Step::start);
        if (!(s = promote(current)).ok()) {
            std::fprintf(stderr, "nexus core boot: promote fallback failed (%s); booting good current\n", s.what.c_str());
        }
        if (report(Step::prepromote, current)) return stopped(Step::prepromote);
        clear_fallback_notice(root);
        if (!(s = spawn(current)).ok()) return s;
        return report(Step::spawn, current) ? stopped(Step::spawn) : finish(current);
    }
    bool current_refused = !current.empty() && probe_or(mark(root, current, "refused"), s);
    if (!s.ok()) return s;
    bool current_has_exe = !current.empty() && probe_or(executable_of(root, current), s);
    if (!s.ok()) return s;
    if (current.empty() || !current_has_exe || current_refused) {
        if (report(Step::start, fallback, "spawn")) return stopped(Step::start);
        return start_fallback(current.empty() ? "`current` names no build"
                                              : (!current_has_exe ? "current " + current + " is missing"
                                                                  : "current " + current + " is refused"));
    }
    const bool current_tried = probe_or(mark(root, current, "tried"), s);
    if (!s.ok()) return s;
    const int starts = current_tried ? first_starts(root, current) : 0;
    if (starts >= kFirstStarts) {
        // core.md M10: serialize refused-mark writes with mark_good() via judge.lock and re-check good
        // so a build can never end up both good and refused.
        Lock jlock;
        Status js = acquire_judge_lock(root, current, clock, jlock);
        if (js.code == Code::busy) {
            std::fprintf(stderr, "nexus core boot: judge.lock busy for %s; booting good fallback without writing refused\n", current.c_str());
            if (report(Step::judgebusy, fallback, "spawn")) return stopped(Step::judgebusy);
            return start_fallback("judge.lock busy for current " + current, true);
        }
        if (!js.ok()) return js;
        bool current_good_now = false;
        if (!(s = probe_good(root, current, current_good_now)).ok()) return s;
        if (current_good_now) {
            jlock.release();
            if (report(Step::start, current, "prepromote")) return stopped(Step::start);
            if (!(s = promote(current)).ok()) {
                std::fprintf(stderr, "nexus core boot: promote fallback failed (%s); booting good current\n", s.what.c_str());
            }
            if (report(Step::prepromote, current)) return stopped(Step::prepromote);
            clear_fallback_notice(root);
            if (!(s = spawn(current)).ok()) return s;
            return report(Step::spawn, current) ? stopped(Step::spawn) : finish(current);
        }
        s = write_text(mark(root, current, "refused"),
                       "its first start was cut short " + std::to_string(starts) + " times: the launcher or the host died\n");
        if (!s.ok()) std::fprintf(stderr, "nexus core boot: refused mark write failed (%s); falling back\n", s.what.c_str());
        jlock.release();
        if (report(Step::start, fallback, "spawn")) return stopped(Step::start);
        return start_fallback("current " + current + " was refused");
    }

    // The first start of `current` (again, when an earlier one was cut short).
    if (!(s = write_text(mark(root, current, "tried"), "tried " + std::to_string(starts + 1) + "\n")).ok()) {
        std::fprintf(stderr, "nexus core boot: tried mark write failed (%s); falling back\n", s.what.c_str());
        bool fb_good = false;
        if (probe_good(root, fallback, fb_good).ok() && fb_good) return start_fallback("tried mark write failed: " + s.what);
        return s;
    }
    if (report(Step::start, current, "spawnfirst")) return stopped(Step::start);
    clear_fallback_notice(root);
    Status started = spawn(current);
    if (report(Step::spawnfirst, current)) return stopped(Step::spawnfirst);
    std::string why;  // why it is refused, once it has ended without its mark
    bool seen = false;
    const std::int64_t start_ms = clock.now_ms();
    if (!started.ok()) {
        why = "it could not be started: " + started.what;
        if (report(Step::ended, current)) return stopped(Step::ended);
    }
    while (why.empty() && !seen && !g_stop) {
        bool done = false, current_good_now = false;
        const std::int64_t now_ms = clock.now_ms();
        const bool timed_out = options.deadline_ms <= 0 || (now_ms >= start_ms && (static_cast<std::uint64_t>(now_ms) - static_cast<std::uint64_t>(start_ms)) >= static_cast<std::uint64_t>(options.deadline_ms));
        if (!(s = probe_good(root, current, current_good_now)).ok()) { (void)reap_child(ended); return s; }
        if (current_good_now) {
            seen = true;
            if (report(Step::seen, current)) return stopped(Step::seen);
        } else if (!(s = process.poll(done, ended)).ok()) {
            (void)reap_child(ended); return s;
        } else if (done) {
            why = "it ended (" + describe(ended) + ") before its first-start-good mark";
            if (report(Step::ended, current)) return stopped(Step::ended);
        } else if (timed_out) {
            if (!(s = reap_child(ended)).ok()) return s;
            why = "no first-start-good mark within " + std::to_string(options.deadline_ms) + " ms";
            if (report(Step::deadline, current)) return stopped(Step::deadline);
        } else clock.sleep_ms(options.poll_ms);
    }
    if (g_stop) { Status r = reap_child(ended, true); return !r.ok() ? r : (report(Step::termstop, current) ? stopped(Step::termstop) : Status{}); }
    if (!seen) {
        (void)reap_child(ended);
        Lock jlock;
        Status js = acquire_judge_lock(root, current, clock, jlock);
        if (js.code == Code::busy) {
            std::fprintf(stderr, "nexus core boot: judge.lock busy for %s; booting good fallback without writing refused\n", current.c_str());
            if (report(Step::judgebusy, fallback, "spawn")) return stopped(Step::judgebusy);
            return start_fallback("judge.lock busy for current " + current + (why.empty() ? "" : " (" + why + ")"), true);
        }
        if (!js.ok()) return js;
        bool current_good_now = false;
        if (!(s = probe_good(root, current, current_good_now)).ok()) return s;
        if (!current_good_now) {
            if (!(s = write_text(mark(root, current, "refused"), why + "\n")).ok()) {
                std::fprintf(stderr, "nexus core boot: refused mark write failed (%s); falling back\n", s.what.c_str());
            }
            jlock.release();
            if (report(Step::judge, current, "spawn")) return stopped(Step::judge);
            return start_fallback("current " + current + " failed its first start: " + why);
        }
        if (report(Step::judge, current, "promote")) return stopped(Step::judge);
    }
    clear_fallback_notice(root);
    if (!(s = promote(current)).ok()) std::fprintf(stderr, "nexus core boot: promote fallback failed (%s)\n", s.what.c_str());
    if (report(Step::promote, current)) return stopped(Step::promote);
    return process.running() ? finish(current) : Status{};
}

Status service_text(Service kind, const std::string& boot, const std::string& root, std::string& out) {
    for (const std::string* path : {&boot, &root}) {
        if (!printable_absolute(*path)) return refuse(Code::invalid, "service: '" + *path + "' is not an absolute path of printable characters");
    }
    if (boot.find("/apps/") != std::string::npos || boot.find("/cores/") != std::string::npos) {
        return refuse(Code::invalid, "service: boot path '" + boot + "' must point at boot, never inside apps/ or cores/");
    }
    const std::string b = escaped(boot, kind), r = escaped(root, kind);
    if (kind == Service::launchd) {
        out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n<plist version=\"1.0\">\n<dict>\n\t<key>Label</key>\n\t<string>" + std::string(launchd_label) + "</string>\n\t<key>ProgramArguments</key>\n\t<array>\n\t\t<string>" + b + "</string>\n\t\t<string>boot</string>\n\t\t<string>" + r + "</string>\n\t</array>\n\t<key>RunAtLoad</key>\n\t<true/>\n\t<key>KeepAlive</key>\n\t<true/>\n\t<key>StandardOutPath</key>\n\t<string>" + r + "/boot.log</string>\n\t<key>StandardErrorPath</key>\n\t<string>" + r + "/boot.log</string>\n</dict>\n</plist>\n";
    } else {
        out = "[Unit]\nDescription=nexus core (the launcher)\nStartLimitIntervalSec=0\n\n[Service]\nExecStart=\"" + b + "\" boot \"" + r + "\"\nRestart=always\nRestartSec=1\n\n[Install]\nWantedBy=default.target\n";
    }
    return Status{};
}

int verb(const std::vector<std::string>& args) {
    const std::size_t n = args.size();
    const std::string word = n > 0 ? args[0] : "";
    Status s;
    if (word == "boot" && n == 2) {
        install_stop_signals(); Lock service_lock;
        (void)durable_make_directory(args[1]); (void)Lock::try_acquire(args[1] + "/service.lock", service_lock);
        while (!g_stop) {
            std::uint64_t lsz = 0;
            if (file_size(args[1] + "/boot.log", lsz).ok() && lsz > (std::uint64_t(4) << 20)) {
                std::string tail;
                if (platform::read_file_tail(args[1] + "/boot.log", std::size_t(4) << 20, tail).ok() &&
                    durable_replace(args[1] + "/boot.log.old", tail.data(), tail.size()).ok())
                    (void)truncate_file(args[1] + "/boot.log", 0);
            }
            ExitStatus ended;
            s = launch(args[1], system_clock(), LaunchOptions{}, ended);
            std::fprintf(stderr, "nexus core boot: %s\n", s.ok() ? ("the core ended: " + describe(ended)).c_str() : s.what.c_str());
            if (!g_stop) system_clock().sleep_ms(1000);
        } return 0;
    } else if (word == "install" && n == 3) {
        std::string id;
        if ((s = install(args[1], args[2], id)).ok()) std::printf("installed %s as current; it starts at the launcher's next start\n", id.c_str());
    } else if (word == "install-boot" && n == 3) {
        s = install_boot(args[1], args[2]);
    } else if (word == "mark-good" && n == 3) {
        s = mark_good(args[1], args[2]);
    } else if (word == "service" && n == 5 && (args[1] == "launchd" || args[1] == "systemd")) {
        std::string text;
        s = service_text(args[1] == "launchd" ? Service::launchd : Service::systemd, args[3], args[4], text);
        if (s.ok()) s = write_text(args[2], text);
    } else {
        std::fprintf(stderr, "usage: boot ROOT | install ROOT EXECUTABLE | install-boot ROOT EXECUTABLE | "
                             "mark-good ROOT ID | service launchd|systemd PATH BOOT ROOT\n");
        return 2;
    }
    if (s.ok()) return 0;
    std::fprintf(stderr, "nexus core %s: %s\n", word.c_str(), s.what.c_str());
    return 1;
}

}  // namespace nexus::core::boot
