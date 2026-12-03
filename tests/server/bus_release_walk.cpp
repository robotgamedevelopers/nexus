// The walk whose traces BusReleaseTrace.tla checks against models/BusRelease.tla: the server's end of its bus hooks
// (BusListeners::release, endBusThenServices) run for real, on fake nova-bus hooks that record, from inside each hook,
// when they are asked to release, whether the bus's Redis still runs when they release, and when they exit. The
// bus's Redis is a marker file that the services' end (the stopServices given to endBusThenServices) removes.
//
//   bus_release_walk SEED STEPS OUT.tla [--faulty-services-first | --faulty-kill-early]
//
// SEED picks the case: 1 a stop with one hook, 2 a stop with two, 3 a swap with two (the services go on), 4 a stop
// with two of which one never answers (killed past the wait, and reported). STEPS is unused (each case is one end).
// The faulty walks are the code as it was until 2026-11-30, whose traces the spec must reject: services-first ends
// the services before the hooks, kill-early kills a hook still releasing at a wait shorter than its own.
#include "server/bus_listener.h"

#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using nexus::server::BusAccept;
using nexus::server::BusListeners;
using nexus::server::BusMessage;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

void writeFile(const fs::path& path, const std::string& data, bool executable = false) {
    std::ofstream file(path, std::ios::binary);
    file << data;
    file.close();
    require(file.good(), "could not write " + path.string());
    if (executable) fs::permissions(path, fs::perms::owner_all);
}

void appendEvent(const fs::path& events, const std::string& line) {
    std::ofstream file(events, std::ios::app);
    file << line << '\n';
    require(file.good(), "could not record an event");
}

std::vector<std::string> lines(const fs::path& path) {
    std::ifstream file(path);
    std::vector<std::string> out;
    for (std::string line; std::getline(file, line);) out.push_back(line);
    return out;
}

// A fake nova-bus hook: it records its release in $HOME/events, as `term`, then `release <name> up|down` (whether the
// Redis marker is there) and `exit`, or `hang` for one that never answers. $HOME/<name>.delay is how long its release
// takes. Each line is appended by the hook itself, so the events are in the order they happened.
constexpr const char* kHook = R"SH(#!/bin/sh
set -eu
[ "$1" = hook ] || exit 72
shift
while [ $# -gt 0 ]; do
    case "$1" in
        --as) inbox=$2 ;;
        --exec) ;;
        *) exit 74 ;;
    esac
    shift 2
done
mode=$(cat "$HOME/$inbox.mode")
if [ "$mode" = hung ]; then
    trap 'echo "term $inbox" >> "$HOME/events"; echo "hang $inbox" >> "$HOME/events"' TERM
else
    trap 'echo "term $inbox" >> "$HOME/events"; sleep "$(cat "$HOME/$inbox.delay")"
          if [ -f "$HOME/redis.up" ]; then r=up; else r=down; fi
          echo "release $inbox $r" >> "$HOME/events"; echo "exit $inbox" >> "$HOME/events"; exit 0' TERM
fi
mkfifo "$HOME/$inbox.wait"
exec 3<> "$HOME/$inbox.wait"
: > "$HOME/$inbox.ready"
while :; do IFS= read -r unused <&3 || :; done
)SH";

struct Case {
    std::string kind;
    int hooks;
    bool hung;
};

Case caseOf(int seed) {
    switch (seed) {
    case 1: return {"stop", 1, false};
    case 2: return {"stop", 2, false};
    case 3: return {"swap", 2, false};
    case 4: return {"stop", 2, true};
    default: throw std::runtime_error("SEED is 1 to 4");
    }
}

std::string tlaString(const std::string& s) { return "\"" + s + "\""; }

// The model's state, rebuilt from the events in order, written after each one.
struct State {
    std::string kind, phase = "serving";
    std::vector<std::string> hook, key;
    bool redis = true;
    std::set<int> hungEver;

    std::string tla() const {
        std::ostringstream out;
        auto seq = [&](const std::vector<std::string>& v) {
            out << "<<";
            for (std::size_t i = 0; i < v.size(); ++i) out << (i ? ", " : "") << tlaString(v[i]);
            out << ">>";
        };
        out << "[kind |-> " << tlaString(kind) << ", phase |-> " << tlaString(phase) << ", hook |-> ";
        seq(hook);
        out << ", key |-> ";
        seq(key);
        out << ", redis |-> " << (redis ? "TRUE" : "FALSE") << ", hungEver |-> {";
        bool comma = false;
        for (int h : hungEver) {
            out << (comma ? ", " : "") << h;
            comma = true;
        }
        out << "}]";
        return out.str();
    }
};

int run(int seed, const fs::path& outPath, const std::string& faulty, const fs::path& self) {
    const Case c = caseOf(seed);
    const char* tmpRoot = std::getenv("TMPDIR"); // a runner's own short job temp; /tmp is unwritable in its sandbox
    std::string patternText = std::string(tmpRoot != nullptr && tmpRoot[0] == '/' ? tmpRoot : "/tmp") + "/nexus-bus-release-XXXXXX";
    char* pattern = patternText.data();
    require(::mkdtemp(pattern) != nullptr, "could not make the walk's home");
    const fs::path home = pattern;
    struct Cleanup {
        fs::path dir;
        ~Cleanup() {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    } cleanup{home};
    const auto bin = home / ".local/bin";
    fs::create_directories(bin);
    writeFile(bin / "nova-secrets", "#!/bin/sh\nshift 4\nexec \"$@\"\n", true);
    writeFile(bin / "nova-bus", kHook, true);
    const auto events = home / "events";
    writeFile(events, "");
    writeFile(home / "redis.up", "");

    std::map<std::string, std::string> inboxes;
    std::vector<std::string> names;
    for (int h = 1; h <= c.hooks; ++h) {
        const std::string name = "h" + std::to_string(h);
        names.push_back(name);
        inboxes[name] = "127.0.0.1:6379";
        const bool hung = c.hung && h == c.hooks;
        writeFile(home / (name + ".mode"), hung ? "hung" : "release");
        // A release that takes a while, as over a slow Redis: longer than the faulty walk's wait, well inside the real one.
        writeFile(home / (name + ".delay"), faulty == "kill-early" ? "1" : (h == 1 ? "0.3" : "0.1"));
    }

    std::vector<std::string> reports;
    BusListeners bus(home.string(), self.string(), [&](const std::string& r) { reports.push_back(r); });
    if (c.hung) bus.setReleaseWait(400ms);
    if (faulty == "kill-early") bus.setReleaseWait(200ms);
    bus.configure(inboxes);
    const auto accept = [](const std::string&, const BusMessage&) { return BusAccept::Wait; };
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    for (;;) {
        bool ready = true;
        for (const auto& name : names) ready = ready && fs::exists(home / (name + ".ready"));
        if (ready) break;
        require(std::chrono::steady_clock::now() < deadline, "the hooks did not start");
        auto fds = bus.fds();
        ::poll(fds.data(), fds.size(), 25);
        bus.serve(accept);
    }

    // The hooks killed are the ones that never wrote their exit: the kill happened inside release, before it returned.
    const auto noteKills = [&] {
        std::set<std::string> exited;
        for (const auto& line : lines(events))
            if (line.starts_with("exit ")) exited.insert(line.substr(5));
        for (const auto& name : names)
            if (!exited.contains(name)) appendEvent(events, "kill " + name);
    };
    const auto stopServices = [&] {
        fs::remove(home / "redis.up");
        appendEvent(events, "services");
    };
    if (c.kind == "swap") {
        bus.release();
        noteKills();
        appendEvent(events, "exit-server");
    } else if (faulty == "services-first") {
        stopServices();
        bus.release();
        noteKills();
        appendEvent(events, "exit-server");
    } else {
        nexus::server::endBusThenServices(bus, [&] {
            noteKills();
            stopServices();
        });
        appendEvent(events, "exit-server");
    }
    if (c.hung && faulty.empty())
        require(reports.size() == 1 && reports[0].find("did not exit within") != std::string::npos,
                "the hook killed past the wait was not reported");

    State s;
    s.kind = c.kind;
    s.hook.assign(names.size(), "up");
    s.key.assign(names.size(), "held");
    const auto index = [&](const std::string& name) {
        for (std::size_t i = 0; i < names.size(); ++i)
            if (names[i] == name) return i;
        throw std::runtime_error("an event names no hook: " + name);
    };
    std::ostringstream trace;
    trace << "  " << s.tla();
    for (const auto& line : lines(events)) {
        std::istringstream words(line);
        std::string op, name, how;
        words >> op >> name >> how;
        if (op == "term") {
            s.hook[index(name)] = "term";
            s.phase = "releasing";
        } else if (op == "release") {
            const bool up = how == "up";
            s.hook[index(name)] = up ? "released" : "lost";
            s.key[index(name)] = up ? "free" : "stale";
        } else if (op == "exit") {
            s.hook[index(name)] = "gone";
        } else if (op == "hang") {
            s.hook[index(name)] = "hung";
            s.hungEver.insert(static_cast<int>(index(name)) + 1);
        } else if (op == "kill") {
            s.hook[index(name)] = "gone";
            s.key[index(name)] = "stale";
        } else if (op == "services") {
            s.phase = "stopped";
            s.redis = false;
        } else if (op == "exit-server") {
            s.phase = "exited";
        } else {
            throw std::runtime_error("an unknown event: " + line);
        }
        trace << ",\n  " << s.tla();
    }

    std::ofstream out(outPath);
    out << "---- MODULE BusReleaseTraceData ----\nEXTENDS Naturals\n";
    out << "\\* Written by tests/server/bus_release_walk (seed " << seed
        << (faulty.empty() ? "" : ", faulty " + faulty) << ").\n";
    out << "TraceHooks == 1.." << names.size() << "\n";
    out << "Trace == <<\n" << trace.str() << "\n>>\n====\n";
    out.close();
    require(out.good(), "could not write the trace");
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    // The server starts its own processes as `<program> server <verb>`: the hook's --exec names this program, which
    // the fake hook never runs.
    if (argc < 4 || argc > 5) {
        std::fprintf(stderr, "usage: bus_release_walk SEED STEPS OUT.tla [--faulty-services-first|--faulty-kill-early]\n");
        return 2;
    }
    std::string faulty;
    if (argc == 5) {
        const std::string flag = argv[4];
        if (flag == "--faulty-services-first") faulty = "services-first";
        else if (flag == "--faulty-kill-early") faulty = "kill-early";
        else {
            std::fprintf(stderr, "bus_release_walk: unknown flag %s\n", flag.c_str());
            return 2;
        }
    }
    try {
        return run(std::atoi(argv[1]), argv[3], faulty, fs::canonical(argv[0]).string());
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "bus_release_walk: %s\n", ex.what());
        return 1;
    }
}
