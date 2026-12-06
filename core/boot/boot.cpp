// nexus core, layer 2: boot and fallback core. boot.h says what each call promises; CoreBoot.tla names each step.
#include "boot/boot.h"

#include <chrono>
#include <cstdio>
#include <thread>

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

class SystemClock : public Clock {
public:
    std::int64_t now_ms() override {
        using namespace std::chrono;
        return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }
    void sleep_ms(int ms) override { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
};

Status refuse(Code code, const std::string& what) {
    Status s;
    s.code = code;
    s.what = what;
    return s;
}

std::string build(const std::string& root, const std::string& id) { return root + "/cores/" + id; }
std::string mark(const std::string& root, const std::string& id, const char* name) { return build(root, id) + "/" + name; }
std::string executable_of(const std::string& root, const std::string& id) { return build(root, id) + "/" + executable_name; }

bool valid_id(const std::string& id) {
    return id.size() == 16 && id.find_first_not_of("0123456789abcdef") == std::string::npos;
}

// Probes whether `path` exists (ok or too_long with limit 0) vs is missing (`Code::not_found`). Any real OS/read
// error is returned so callers never mistake an unreadable marker for its absence.
Status probe_file(const std::string& path, bool& present) {
    present = false;
    std::string bytes;
    Status s = read_file(path, 0, bytes);
    if (s.ok() || s.code == Code::too_long) {
        present = true;
        return Status{};
    }
    if (s.code == Code::not_found) return Status{};
    return s;
}

Status probe_good(const std::string& root, const std::string& id, bool& is_good) {
    if (id.empty()) {
        is_good = false;
        return Status{};
    }
    return probe_file(mark(root, id, "good"), is_good);
}

Status write_text(const std::string& path, const std::string& text) { return durable_replace(path, text.data(), text.size()); }

// The build a link names; empty when the link is missing or names no build.
std::string read_link(const std::string& root, const char* name) {
    std::string text;
    if (!read_file(root + "/" + name, 64, text).ok()) return std::string();
    if (!text.empty() && text.back() == '\n') text.pop_back();
    return valid_id(text) ? text : std::string();
}

std::string content_id(const std::string& bytes) {
    std::uint64_t h = 14695981039346656037ull;
    for (unsigned char c : bytes) h = (h ^ c) * 1099511628211ull;
    char out[17];
    std::snprintf(out, sizeof out, "%016llx", static_cast<unsigned long long>(h));
    return out;
}

std::string describe(const ExitStatus& e) {
    return (e.signaled ? "signal " : "exit code ") + std::to_string(e.code);
}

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
    for (unsigned char c : path) {
        if (c < 0x20 || c == 0x7f) return false;
    }
    return true;
}

std::string escaped(const std::string& s, Service kind) {
    std::string out;
    for (char c : s) {
        if (kind == Service::launchd) {
            switch (c) {
                case '&': out += "&amp;"; break;
                case '<': out += "&lt;"; break;
                case '>': out += "&gt;"; break;
                case '"': out += "&quot;"; break;
                case '\'': out += "&apos;"; break;
                default: out += c;
            }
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
    Status s = durable_make_directory(root);
    if (!s.ok()) return s;
    Lock lock;
    s = Lock::try_acquire(root + "/install.lock", lock);
    if (!s.ok()) return s;
    std::string bytes;
    s = read_file(executable, max_build, bytes);
    if (!s.ok()) return s;
    if (bytes.empty()) return refuse(Code::invalid, "install " + executable + ": empty file");
    id = content_id(bytes);
    const std::string call = "install " + executable + " as " + id;
    bool has_refused = false;
    if (!(s = probe_file(mark(root, id, "refused"), has_refused)).ok()) return s;
    if (has_refused) return refuse(Code::invalid, call + ": it failed its first start before");
    if (read_link(root, "current") == id) return refuse(Code::exists, call + ": it is current already");
    // Its directory reaches the disk before the build is written into it, and the build before `current` names it.
    bool has_exe = false;
    if (!(s = probe_file(executable_of(root, id), has_exe)).ok()) return s;
    if (!has_exe) {
        for (const std::string& dir : {root + "/cores", build(root, id)}) {
            s = durable_make_directory(dir);
            if (!s.ok()) return s;
        }
        s = durable_replace(executable_of(root, id), bytes.data(), bytes.size(), true);
        if (!s.ok()) return s;
    }
    Reporter report{observer};
    if (report(Step::place, id)) return stopped(Step::place);
    s = write_text(root + "/current", id + "\n");
    if (!s.ok()) return s;
    if (report(Step::link, id)) return stopped(Step::link);
    return Status{};
}

Status install_boot(const std::string& root, const std::string& executable) {
    Status s = durable_make_directory(root);
    if (!s.ok()) return s;
    Lock lock;
    s = Lock::try_acquire(root + "/install.lock", lock);
    if (!s.ok()) return s;
    std::string bytes;
    s = read_file(executable, max_build, bytes);
    if (!s.ok()) return s;
    if (bytes.empty()) return refuse(Code::invalid, "install_boot " + executable + ": empty file");
    return durable_replace(root + "/" + boot_name, bytes.data(), bytes.size(), true);
}

Status mark_good(const std::string& root, const std::string& id) {
    const std::string call = "mark_good " + id;
    if (!valid_id(id)) return refuse(Code::invalid, call + ": not a build id");
    bool has_exe = false;
    Status s = probe_file(executable_of(root, id), has_exe);
    if (!s.ok()) return s;
    if (!has_exe) return refuse(Code::not_found, call + ": no such build under " + root);
    bool has_refused = false;
    if (!(s = probe_file(mark(root, id, "refused"), has_refused)).ok()) return s;
    if (has_refused) return refuse(Code::invalid, call + ": the build was refused");
    return write_text(mark(root, id, "good"), "good\n");
}

Status launch(const std::string& root, Clock& clock, const LaunchOptions& options, ExitStatus& ended, Observer* observer) {
    if (options.poll_ms <= 0 || options.deadline_ms < 0) {
        return refuse(Code::invalid, "launch " + root + ": poll_ms must be positive and deadline_ms non-negative");
    }
    Lock lock;
    Status s = Lock::try_acquire(root + "/boot.lock", lock);
    if (!s.ok()) return s;
    Reporter report{observer};
    const std::string current = read_link(root, "current"), fallback = read_link(root, "fallback");
    Handle lifeline;  // the launcher's end; the build's standard input is the other
    Process process;
    auto spawn = [&](const std::string& id) {
        Handle theirs;
        Status r = local_pair(lifeline, theirs);
        if (!r.ok()) return r;
        SpawnOptions o;
        o.argv = {executable_of(root, id), "run", root, id};
        o.handles = {{0, theirs.get()}};
        for (int n : {1, 2}) {
            native_handle h = standard_handle(n);
            if (h != invalid_handle) o.handles.push_back({n, h});
        }
        return Process::spawn(o, process);
    };
    auto finish = [&](const std::string& id) {
        Status r = process.wait(ended);
        if (!r.ok()) return r;
        return report(Step::ended, id) ? stopped(Step::ended) : Status{};
    };
    // The fallback in place of `current`: started only when it is good.
    auto start_fallback = [&](const std::string& why) {
        bool fallback_good = false;
        Status r = probe_good(root, fallback, fallback_good);
        if (!r.ok()) return r;
        if (!fallback_good) {
            return refuse(Code::not_found, "launch " + root + ": no bootable core: " + why + ", and no good fallback");
        }
        r = spawn(fallback);
        if (!r.ok()) return r;
        return report(Step::spawn, fallback) ? stopped(Step::spawn) : finish(fallback);
    };
    auto promote = [&](const std::string& id) {
        return fallback == id ? Status{} : write_text(root + "/fallback", id + "\n");
    };

    bool current_good = false;
    if (!(s = probe_good(root, current, current_good)).ok()) return s;
    if (current_good) {
        if (report(Step::start, current, "prepromote")) return stopped(Step::start);
        if (!(s = promote(current)).ok()) return s;
        if (report(Step::prepromote, current)) return stopped(Step::prepromote);
        if (!(s = spawn(current)).ok()) return s;
        return report(Step::spawn, current) ? stopped(Step::spawn) : finish(current);
    }
    bool current_refused = false;
    if (!current.empty() && !(s = probe_file(mark(root, current, "refused"), current_refused)).ok()) return s;
    if (current.empty() || current_refused) {
        if (report(Step::start, fallback, "spawn")) return stopped(Step::start);
        return start_fallback(current.empty() ? "`current` names no build" : "current " + current + " is refused");
    }
    bool current_tried = false;
    if (!(s = probe_file(mark(root, current, "tried"), current_tried)).ok()) return s;
    if (current_tried) {
        s = write_text(mark(root, current, "refused"), "its first start was cut short: the launcher or the host died\n");
        if (!s.ok()) return s;
        if (report(Step::start, fallback, "spawn")) return stopped(Step::start);
        return start_fallback("current " + current + " was refused");
    }

    // The first start of `current`.
    if (!(s = write_text(mark(root, current, "tried"), "tried\n")).ok()) return s;
    if (report(Step::start, current, "spawnfirst")) return stopped(Step::start);
    Status started = spawn(current);
    if (report(Step::spawnfirst, current)) return stopped(Step::spawnfirst);
    std::string why;  // why it is refused, once it has ended without its mark
    bool seen = false;
    const std::int64_t start_ms = clock.now_ms();
    if (!started.ok()) {
        why = "it could not be started: " + started.what;
        if (report(Step::ended, current)) return stopped(Step::ended);
    }
    while (why.empty() && !seen) {
        bool done = false;
        const std::int64_t now_ms = clock.now_ms();
        const bool timed_out = now_ms >= start_ms &&
            (static_cast<std::uint64_t>(now_ms) - static_cast<std::uint64_t>(start_ms)) >=
                static_cast<std::uint64_t>(options.deadline_ms);
        bool current_good_now = false;
        if (!(s = probe_good(root, current, current_good_now)).ok()) return s;
        if (current_good_now) {
            seen = true;
            if (report(Step::seen, current)) return stopped(Step::seen);
        } else if (!(s = process.poll(done, ended)).ok()) {
            return s;
        } else if (done) {
            why = "it ended (" + describe(ended) + ") before its first-start-good mark";
            if (report(Step::ended, current)) return stopped(Step::ended);
        } else if (timed_out) {
            // Killed and reaped before it is judged: a build refused while it still runs could mark itself good.
            if (!(s = process.kill_group()).ok() || !(s = process.wait(ended)).ok()) return s;
            why = "no first-start-good mark within " + std::to_string(options.deadline_ms) + " ms";
            if (report(Step::deadline, current)) return stopped(Step::deadline);
        } else {
            clock.sleep_ms(options.poll_ms);
        }
    }
    if (!seen) {
        bool current_good_now = false;
        if (!(s = probe_good(root, current, current_good_now)).ok()) return s;
        if (!current_good_now) {
            if (!(s = write_text(mark(root, current, "refused"), why + "\n")).ok()) return s;
            if (report(Step::judge, current, "spawn")) return stopped(Step::judge);
            return start_fallback("current " + current + " failed its first start: " + why);
        }
        if (report(Step::judge, current, "promote")) return stopped(Step::judge);
    }
    if (!(s = promote(current)).ok()) return s;
    if (report(Step::promote, current)) return stopped(Step::promote);
    return process.running() ? finish(current) : Status{};
}

Status service_text(Service kind, const std::string& boot, const std::string& root, std::string& out) {
    for (const std::string* path : {&boot, &root}) {
        if (!printable_absolute(*path)) {
            return refuse(Code::invalid, "service: '" + *path + "' is not an absolute path of printable characters");
        }
    }
    const std::string b = escaped(boot, kind), r = escaped(root, kind);
    if (kind == Service::launchd) {
        out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
              "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
              "<plist version=\"1.0\">\n<dict>\n"
              "\t<key>Label</key>\n\t<string>" + std::string(launchd_label) + "</string>\n"
              "\t<key>ProgramArguments</key>\n\t<array>\n\t\t<string>" + b + "</string>\n\t\t<string>boot</string>\n"
              "\t\t<string>" + r + "</string>\n\t</array>\n"
              "\t<key>RunAtLoad</key>\n\t<true/>\n\t<key>KeepAlive</key>\n\t<true/>\n"
              "\t<key>StandardOutPath</key>\n\t<string>" + r + "/boot.log</string>\n"
              "\t<key>StandardErrorPath</key>\n\t<string>" + r + "/boot.log</string>\n"
              "</dict>\n</plist>\n";
    } else {
        out = "[Unit]\nDescription=nexus core (the launcher)\nStartLimitIntervalSec=0\n\n"
              "[Service]\nExecStart=\"" + b + "\" boot \"" + r + "\"\nRestart=always\nRestartSec=1\n\n"
              "[Install]\nWantedBy=default.target\n";
    }
    return Status{};
}

int verb(const std::vector<std::string>& args) {
    const std::size_t n = args.size();
    const std::string word = n > 0 ? args[0] : "";
    Status s;
    if (word == "boot" && n == 2) {
        for (;;) {
            ExitStatus ended;
            s = launch(args[1], system_clock(), LaunchOptions{}, ended);
            std::fprintf(stderr, "nexus core boot: %s\n", s.ok() ? ("the core ended: " + describe(ended)).c_str() : s.what.c_str());
            system_clock().sleep_ms(1000);
        }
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
