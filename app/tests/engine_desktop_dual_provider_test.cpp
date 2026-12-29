#include "desktop_test_harness.h"

#include <cerrno>
#include <csignal>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace {
using namespace nexus::app;
using test::require;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

struct Seat {
    const char* tab;
    const char* provider;
    const char* first;
    const char* resumed;
};

constexpr Seat claude{"claude-seat", "claude", "claude first turn", "claude after restart"};
constexpr Seat codex{"codex-seat", "codex", "codex first turn", "codex after restart"};

bool has_transcript(const test::Desktop& desktop, std::uint64_t id, const Seat& seat, bool resumed) {
    const auto* view = desktop.transcript(id);
    if (!view || !view->streaming_text().empty()) return false;
    const auto& entries = view->committed_entries();
    if (entries.size() != (resumed ? 4U : 2U)) return false;
    const auto has_turn = [&](std::size_t pos, const char* prompt) {
        const auto response = std::string(seat.provider) + " desktop fixture: " + prompt;
        return entries[pos].kind == window::TranscriptEntryKind::Person && entries[pos].text == prompt &&
               entries[pos + 1].kind == window::TranscriptEntryKind::Ai && entries[pos + 1].closed &&
               entries[pos + 1].text == response;
    };
    return has_turn(0, seat.first) && (!resumed || has_turn(2, seat.resumed));
}

fs::path install_fixture(const fs::path& dir, const fs::path& repo, const std::string& python,
                         const Seat& seat) {
    const auto name = std::string("desktop_dual_") + seat.provider + "_fixture.py";
    std::ifstream source(repo / "app/tests" / name);
    std::string shebang;
    require(static_cast<bool>(std::getline(source, shebang)) && shebang.rfind("#!", 0) == 0,
            "read local provider fixture shebang");
    const auto fixture = dir / name;
    std::ofstream installed(fixture);
    installed << "#!" << python << " -I\n" << source.rdbuf();
    installed.close();
    require(static_cast<bool>(installed), "write local provider fixture");
    fs::permissions(fixture, fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec);
    return fixture;
}

void configure(const fs::path& state, const fs::path& repo, const std::string& python) {
    require(fs::path(python).is_absolute() && python.find_first_of(" \t\r\n") == std::string::npos,
            "fixture Python path must be absolute and contain no whitespace");
    const auto dir = state / "nexus-config";
    fs::create_directory(dir);
    fs::create_directories(state / "harness/claude/claude-seat");
    fs::create_directories(state / "harness/codex/codex-seat");
    fs::create_directory(state / "login-home");
    test::write_fixture(dir / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"claude-fixture","provider":"claude","billing":"subscription"},{"name":"codex-fixture","provider":"codex","billing":"subscription"}]})");
    // Both synthetic seats use direct launch, avoiding a dependency on the platform wall helper.
    test::write_fixture(dir / "ais.json",
        R"({"version":2,"ais":[{"name":"claude-seat","accounts":["claude-fixture"],"admin":true},{"name":"codex-seat","accounts":["codex-fixture"],"admin":true}]})");
    std::ostringstream launch;
    launch << R"({"version":1,"binaries":{"claude":)"
           << std::quoted(install_fixture(dir, repo, python, claude).string())
           << R"(,"codex":)" << std::quoted(install_fixture(dir, repo, python, codex).string()) << "}}";
    test::write_fixture(dir / "driver-launch.json", launch.str());
    nexus::app::test::store_claude_fixture_tokens(dir);
}

const drivers::SessionSnapshot& driver_session(engine::UnifiedServerEngine& server, std::uint64_t id) {
    const auto* session = server.drivers().session(std::to_string(id));
    require(session, "desktop primary missing from driver store");
    return *session;
}

// What a seat's driver says of itself, for a transcript that did not settle: a spawn that failed (macOS setpgid EPERM
// made the child exit 126 before exec, or the parent refuse the spawn) shows here as an exit status, a startup error or
// a driver that never came up, rather than as a bare timeout.
std::string driver_state(engine::UnifiedServerEngine& server, const test::Desktop& desktop, std::uint64_t id,
                         const Seat& seat) {
    std::ostringstream out;
    out << seat.provider << " session " << id << ":";
    const auto* session = server.drivers().session(std::to_string(id));
    if (!session) {
        out << " no driver session";
    } else {
        out << " driver_alive=" << session->driver_alive << " driver_down=" << session->driver_down
            << " open_turn=" << session->open_turn << " next_turn=" << session->next_turn
            << " queued=" << session->queue.size() << " last_turn_errored=" << session->last_turn_errored;
        if (session->last_exit_status) out << " last_exit_status=" << *session->last_exit_status;
        if (!session->last_error_code.empty() || !session->last_error_message.empty()) {
            out << " last_error=" << session->last_error_code << ": " << session->last_error_message;
        }
        out << " driver_transcript=" << session->transcript.size();
    }
    const auto* view = desktop.transcript(id);
    out << " window_entries=" << (view ? view->committed_entries().size() : 0U)
        << " window_streaming=" << (view ? view->streaming_text().size() : 0U);
    return out.str();
}

void require_settled(engine::UnifiedServerEngine& server, const test::Desktop& desktop, std::uint64_t id,
                     const Seat& seat, bool resumed, const char* message) {
    if (has_transcript(desktop, id, seat, resumed)) return;
    throw std::runtime_error(std::string(message) + " (" + driver_state(server, desktop, id, seat) + ")");
}

void run_phase(const fs::path& state, const char* repo, bool resumed) {
    engine::EngineConfig config;
    config.state_dir = state.string();
    config.roster_selection_path = (state / "desktop-selection.bin").string();
    config.game_dir = repo;
    config.day1_bridge_nova_clis = false;
    config.local_roster_window = true;
    const std::map<std::string, std::string> driver_env{{"HOME", (state / "login-home").string()}};
    config.driver_env_override = &driver_env;

    // The engine uses the real process host, and Desktop drives the composer and WindowSync.
    engine::UnifiedServerEngine server(config);
    const auto opened = server.open();
    if (!opened.ok()) throw std::runtime_error("open desktop server: " + opened.what);
    test::Desktop desktop(server, config);
    const auto a = desktop.tab(claude.tab);
    const auto b = desktop.tab(codex.tab);
    require(a.session_id && b.session_id && a.session_id != b.session_id,
            "expected two distinct roster primary sessions");
    const auto checkpoint = state / "initial-sessions.txt";

    if (resumed) {
        std::ifstream input(checkpoint);
        std::uint64_t old_a = 0, old_b = 0;
        std::string vendor_a, vendor_b;
        require(static_cast<bool>(input >> old_a >> old_b >> vendor_a >> vendor_b),
                "read first server's session identities");
        require(a.session_id == old_a && b.session_id == old_b, "persist both primary IDs across restart");
        const auto& saved_a = driver_session(server, a.session_id);
        const auto& saved_b = driver_session(server, b.session_id);
        require(saved_a.vendor_session_id == vendor_a && saved_b.vendor_session_id == vendor_b,
                "restore both provider session IDs from disk");
        require(!saved_a.driver_alive && !saved_b.driver_alive, "restart opened both settled sessions without replay");
        desktop.select(a);
        require(has_transcript(desktop, a.session_id, claude, false), "restore Claude transcript without replay");
        desktop.select(b);
        require(has_transcript(desktop, b.session_id, codex, false), "restore Codex transcript without replay");
        desktop.type_and_submit(b, codex.resumed);
        desktop.type_and_submit(a, claude.resumed);
    } else {
        desktop.type_and_submit(a, claude.first);
        desktop.type_and_submit(b, codex.first);
    }
    const auto deadline = std::chrono::steady_clock::now() + 12s;
    while (std::chrono::steady_clock::now() < deadline) {
        desktop.pump(1);
        if (has_transcript(desktop, a.session_id, claude, resumed) &&
            has_transcript(desktop, b.session_id, codex, resumed)) break;
        std::this_thread::sleep_for(10ms);
    }

    require_settled(server, desktop, a.session_id, claude, resumed, "Claude desktop transcript did not settle");
    require_settled(server, desktop, b.session_id, codex, resumed, "Codex desktop transcript did not settle");
    const auto& finished_a = driver_session(server, a.session_id);
    const auto& finished_b = driver_session(server, b.session_id);
    require(finished_a.open_turn == 0 && finished_b.open_turn == 0 &&
            !finished_a.last_turn_errored && !finished_b.last_turn_errored,
            "both native driver turns settled successfully");
    require(!finished_a.vendor_session_id.empty() && !finished_b.vendor_session_id.empty() &&
            finished_a.vendor_session_id != finished_b.vendor_session_id,
            "both native providers returned distinct resume identities");
    if (!resumed) {
        test::write_fixture(checkpoint, std::to_string(a.session_id) + " " + std::to_string(b.session_id) +
                            " " + finished_a.vendor_session_id + " " + finished_b.vendor_session_id + "\n");
    }
}

void launch_phase(char* executable, char* repo, const fs::path& state, char* phase) {
    auto state_string = state.string();
    char* const args[]{executable, phase, state_string.data(), repo, nullptr};
    const auto pid = ::fork();
    require(pid >= 0, "fork desktop phase");
    if (pid == 0) {
        ::execv(executable, args);
        ::_exit(127);
    }

    const auto deadline = std::chrono::steady_clock::now() + 20s;
    int status = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto waited = ::waitpid(pid, &status, WNOHANG);
        if (waited == pid) {
            if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return;
            throw std::runtime_error(std::string("desktop child failed in phase ") + phase);
        }
        require(waited == 0 || errno == EINTR, "wait for desktop phase");
        std::this_thread::sleep_for(10ms);
    }
    ::kill(pid, SIGKILL);
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    throw std::runtime_error(std::string("desktop child timed out in phase ") + phase);
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 4 && (std::string_view(argv[1]) == "--first" || std::string_view(argv[1]) == "--resumed")) {
            run_phase(argv[2], argv[3], std::string_view(argv[1]) == "--resumed");
        } else {
            require(argc == 3, "expected Nexus source root and absolute Python interpreter");
            const test::Scratch state("nexus-dual-provider");
            configure(state.path, argv[1], argv[2]);
            auto executable = fs::absolute(argv[0]).string();
            char first[] = "--first";
            char resumed[] = "--resumed";
            launch_phase(executable.data(), argv[1], state.path, first);
            launch_phase(executable.data(), argv[1], state.path, resumed);
            std::cout << "Claude and Codex desktop turns persisted and resumed after restart\n";
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
