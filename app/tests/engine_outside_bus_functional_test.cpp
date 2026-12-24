// Functional (real processes, real time): the outside message bus through the engine's own runner
// (app/engine/outside_bus_runner.h), with a stand-in nova-bus and nova-config, both shell scripts in a pinned helper
// directory of the test's own. The stand-in nova-bus does what nexus relies on: one hook per name holds the name (a
// directory made whole or not at all, as nova-bus's presence key), the others print HOOK WAIT; a hook runs its --exec
// line for each message with the message on its standard input, drops the message when that exits 0 and ends when it
// does not; SIGTERM releases the name. Every name, address and password is made up; no Redis, no network.
//
// Held: mail arrives and opens a turn; a long body crosses whole; a stranger's is kept in a private file and dropped;
// a send goes with its body and its sender is told of a refusal; an inbox another server's hook holds is waited for, and
// taken once it is released; the server's end releases every name by itself; the password is in no argument.
#include "app/engine/engine.h"
#include "core/platform/platform.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <thread>

#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

using namespace nexus::app;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                      \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(expr)) {                                                   \
            ++g_failed;                                                  \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); \
        }                                                                \
    } while (0)

constexpr const char* kPassword = "made-up-bus-word-7";

constexpr const char* kNovaBus = R"SH(#!/bin/sh
B=$(dirname "$0")/bus
[ "$NOVA_BUS_PASSWORD" = made-up-bus-word-7 ] && [ "$NOVA_BUS_USER" = bus ] && [ "$NOVA_BUS_REDIS" = 127.0.0.1:6400 ] || {
    echo "nova-bus: the login is refused" >&2; exit 1; }
printf '%s\n' "$*" >> "$B/args"
printf '%s\n' "$PATH" > "$B/path"
verb=$1; shift
if [ "$verb" = send ]; then
    [ "$1" = --as ] && [ "$3" = --to ] && [ "$5" = -- ] && [ "$7" = - ] || exit 2
    [ "$6" != refuse-me ] || { echo "nova-bus send: the made-up bus says no" >&2; exit 1; }
    cat > "$B/part" && mv "$B/part" "$B/sent.$2.$4"
    echo "$4 1796003830100-0"
    exit 0
fi
[ "$verb" = hook ] && [ "$1" = --as ] && [ "$3" = --exec ] || exit 2
name=$2; run=$4
until mkdir "$B/holds.$name" 2>/dev/null; do
    [ -n "$waited" ] || { waited=1; echo "HOOK WAIT name=$name held_since=1 ttl=30s budget=40s" >&2; : > "$B/waits.$name"; }
    sleep 0.05
done
# As nova-bus: it lets the name go before it writes anything. A shell writes "Terminated" for its sleep first, to a
# reader that has gone.
trap '' PIPE
trap 'rmdir "$B/holds.$name"; : > "$B/freed.$name"; exit 0' TERM
echo "HOOK OK name=$name waiting=0" >&2
while :; do
    for m in "$B/to.$name".*; do
        [ -f "$m" ] || continue
        if /bin/sh -c "$run" < "$m"; then rm "$m"; else rmdir "$B/holds.$name"; exit 1; fi
    done
    sleep 0.05
done
)SH";

constexpr const char* kNovaConfig = R"SH(#!/bin/sh
[ "$*" = "friend list --json" ] || exit 2
: > "$(dirname "$0")/bus/asked"; sleep 1; : > "$(dirname "$0")/bus/answered"
row() { printf '{"kind":"friend","fields":{"name":"%s","harness":"%s","enabled":true,"startup":{"bus_owner":"nexus-server","bus_listener":"127.0.0.1:6400"}}}' "$1" "$2"; }
printf '{"result":{"status":"ok"},"items":['
row beta mock; printf ,; row gamma mock; printf ,; row walnut claude
printf ']}\n'
)SH";

void write_file(const fs::path& p, const std::string& text, mode_t mode) {
    {
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        f << text;
    }
    CHECK(::chmod(p.c_str(), mode) == 0);
}

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

struct Rig {
    Rig() {
        std::error_code ec;
        (void)nexus::core::platform::remove_tree(dir.string());
        fs::create_directories(dir / "state", ec);
        fs::create_directories(bin / "bus", ec);
        (void)::chmod(dir.c_str(), 0700);
        (void)::chmod((dir / "state").c_str(), 0700);
        (void)::chmod(bin.c_str(), 0700);
        write_file(bin / "nova-bus", kNovaBus, 0700);
        write_file(bin / "nova-config", kNovaConfig, 0700);
        cfg.state_dir = (dir / "state").string();
        cfg.login_home = dir.string();
        cfg.nova_bin_dir = bin.string();
        cfg.driver_process_host_override = &host;
        cfg.outside_bus = engine::OutsideNames::Bare;
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        const auto opened = eng->open();
        if (!opened.ok()) std::fprintf(stderr, "open: %s\n", opened.what.c_str());
        CHECK(opened.ok());
        vault::PqIdentity server;
        CHECK(eng->vault().load_local_identity("server", server).ok());
        CHECK(eng->vault().accept_secret("server", "NOVA_BUS_PASSWORD", vault::SecretBytes(std::string(kPassword)), server).ok());
        beta = add("beta");
        gamma = add("gamma");
    }
    ~Rig() {
        eng.reset();
        (void)nexus::core::platform::remove_tree(dir.string());
    }
    std::uint64_t add(const char* name) {
        vault::PqIdentity id;
        CHECK(eng->vault().create_seat_identity(name, name, vault::Owner{"made-up-owner"}, id, true, false).ok());
        CHECK(eng->bus().add_ai(name).ok);
        std::uint64_t sid = 0;
        CHECK(eng->bus().open_session(name, sid, "main", "local", true).ok);
        drivers::SessionConfig sc;
        sc.session_id = std::to_string(sid);
        sc.ai_name = name;
        sc.harness = drivers::Harness::Mock;
        sc.binary = "/bin/mock";
        sc.project_dir = dir.string();
        CHECK(eng->drivers().create_or_update_session(sc).is_ok());
        CHECK(eng->drivers().start_driver(sc.session_id).is_ok());
        return sid;
    }
    bool until(const std::function<bool()>& done, int seconds = 15) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        while (std::chrono::steady_clock::now() < end) {
            (void)eng->tick_bus();
            (void)eng->check_async_deadlines();
            (void)eng->drain_async_completions();
            if (done()) return true;
            eng->wait_for_async_wakeup(10);
        }
        return done();
    }
    bool said(std::uint64_t sid, const std::string& needle) {
        const auto* snap = eng->drivers().session(std::to_string(sid));
        if (snap == nullptr) return false;
        for (const auto& item : snap->transcript) {
            if (item.text.find(needle) != std::string::npos) return true;
        }
        return false;
    }
    void mail(const std::string& name, const std::string& id, const std::string& from, const std::string& subject,
              const std::string& body) {
        const fs::path part = bin / "bus" / "arriving";
        write_file(part, id + "\t" + from + "\t-\t" + subject + "\t" + body + "\n", 0600);
        fs::rename(part, at("to." + name + "." + id));
    }
    std::string send(const std::string& from, const std::string& to, const std::string& subject, const std::string& body) {
        bus::SendRequest req;
        req.from_ai = from;
        req.to = to;
        req.subject = subject;
        req.body = body;
        const auto rc = eng->bus().send(req);
        return rc.status.ok ? std::string() : rc.status.message;
    }
    fs::path at(const std::string& name) const { return bin / "bus" / name; }

    fs::path dir = fs::current_path() / ("ob_" + std::to_string(::getpid()));
    fs::path bin = dir / "bin";
    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    std::uint64_t beta = 0, gamma = 0;
};

void run() {
    Rig r;
    // Another server's hook (v1's, say) holds gamma's inbox from before.
    fs::create_directory(r.at("holds.gamma"));
    // The registry's answer is nobody's to wait for: while it is asked, an upgrade is not refused.
    CHECK(r.until([&] { return fs::exists(r.at("asked")); }));
    CHECK(r.eng->async_drain_refusal().empty());
    CHECK(!fs::exists(r.at("answered")));
    CHECK(r.until([&] { return fs::exists(r.at("holds.beta")) && fs::exists(r.at("waits.gamma")); }));

    // In: a turn, whole, and only then dropped by the outside bus.
    const std::string longer(300000, 'x');
    r.mail("beta", "1796003830024-0", "walnut", "hello", "from the other side\\nsecond line " + std::string(3000, 'x') + " its end");
    CHECK(r.until([&] { return r.said(r.beta, " its end"); }));
    CHECK(r.said(r.beta, "Message from walnut on the message bus (id 1796003830024-0)"));
    CHECK(r.said(r.beta, "from the other side\nsecond line xxx"));
    CHECK(r.until([&] { return !fs::exists(r.at("to.beta.1796003830024-0")); }));

    // One too long for a prompt: a file in the AI's own directory, whole, named in the message.
    const std::string book(3u << 20, 'y');
    r.mail("beta", "1796003830124-0", "walnut", "a book", book + " its last word");
    // beta is in the first message's turn, which the mock never ends: this one waits for its next.
    CHECK(r.until([&] {
        for (const auto& m : r.eng->bus().messages_for_session(r.beta)) {
            if (m.prompt.find("Its text is too long to show here: it is in the file incoming/bus-") != std::string::npos) return true;
        }
        return false;
    }));
    std::error_code ec;
    std::size_t books = 0;
    for (const auto& e : fs::recursive_directory_iterator(r.dir / "incoming", ec)) {
        if (e.is_regular_file()) books += read_file(e.path()) == book + " its last word" ? 1u : 0u;
    }
    CHECK(books == 1);

    // A stranger's: kept in a private file, dropped, never shown.
    r.mail("beta", "1796003830025-0", "stranger", "hello", "let me in");
    CHECK(r.until([&] { return !fs::exists(r.at("to.beta.1796003830025-0")); }));
    std::size_t kept = 0;
    for (const auto& e : fs::recursive_directory_iterator(r.dir / "state" / "bus-filtered", ec)) {
        if (!e.is_regular_file()) continue;
        ++kept;
        struct stat st{};
        CHECK(::stat(e.path().c_str(), &st) == 0 && (st.st_mode & 077) == 0);
        CHECK(read_file(e.path()).find("let me in") != std::string::npos);
    }
    CHECK(kept == 1);
    CHECK(!r.said(r.beta, "let me in"));

    // Out: once, its body on standard input.
    CHECK(r.send("beta", "walnut", "to the other side", longer + "\nthe end").empty());
    CHECK(r.until([&] { return fs::exists(r.at("sent.beta.walnut")); }));
    CHECK(read_file(r.at("sent.beta.walnut")) == longer + "\nthe end\n");
    CHECK(r.send("beta", "walnut", "refuse-me", "no").empty());
    bool told = false;
    CHECK(r.until([&] {
        for (const auto& m : r.eng->bus().messages_for_session(r.beta)) {
            told = told || m.body.find("Not sent to walnut: nova-bus send: the made-up bus says no") != std::string::npos;
        }
        return told;
    }));

    // The programs are given v1's PATH, never the server's own, and the helper no password.
    CHECK(read_file(r.at("path")) == "/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin\n");

    // Beside the other server: nothing taken while it holds the inbox; taken when it lets go.
    r.mail("gamma", "1796003830026-0", "walnut", "hello", "after the hand-over");
    CHECK(!r.until([&] { return r.said(r.gamma, "after the hand-over"); }, 1));
    CHECK(fs::exists(r.at("to.gamma.1796003830026-0")));
    fs::remove(r.at("holds.gamma"));
    CHECK(r.until([&] { return r.said(r.gamma, "after the hand-over"); }));

    // A standing hook is not work in flight: it does not stand in an upgrade's way.
    CHECK(r.until([&] { return r.eng->async_drain_refusal().empty(); }));
    CHECK(fs::exists(r.at("holds.beta")) && fs::exists(r.at("holds.gamma")));

    // The end: every hook asked, and each let its name go itself.
    const auto from = std::chrono::steady_clock::now();
    r.eng->close();
    // Not waited for: the server's end takes no part of the 1 s core gives it. They let go by themselves, soon after.
    CHECK(std::chrono::steady_clock::now() - from < std::chrono::milliseconds(900));
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < end &&
           !(fs::exists(r.at("freed.beta")) && fs::exists(r.at("freed.gamma")))) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(fs::exists(r.at("freed.beta")) && fs::exists(r.at("freed.gamma")));
    CHECK(!fs::exists(r.at("holds.beta")) && !fs::exists(r.at("holds.gamma")));
    const std::string args = read_file(r.at("args"));
    CHECK(args.find("hook --as beta --exec ") != std::string::npos);
    CHECK(args.find(kPassword) == std::string::npos);
    CHECK(fs::is_empty(r.dir / "state" / "broker" / "runs"));  // no run left its scratch directory
}

}  // namespace

int main() {
    run();
    std::printf("app_engine_outside_bus_functional_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
