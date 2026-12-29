// Claude's sign-in reaches it as v1.0.80 hands it: the account's token on a descriptor, from the vault, never in the
// environment, the arguments or memory left behind (app/engine/claude_token.h; v1 drivers/claude/src/wall.ts
// spawnWithToken and account.ts readAccount; v1's tests: drivers/claude/test/wall.test.ts, account.test.ts).
//
// Every case goes through the engine's real start path: UnifiedServerEngine::open sets the token source on its driver
// manager, and DriverSessionManager::start_driver asks it, builds the launch, wraps a non-admin seat in the platform
// wall and spawns. Only the spawn is a stand-in (a MockProcessHost that, at spawn, reads the descriptor it was handed as
// the child would), so no process runs, no network is used and nothing waits: the descriptor is read non-blocking.
//
// The freed-memory scan: this program's operator delete looks through every block it frees, while a start runs, for
// the token's bytes. A copy of the token left in freed memory (a std::string, a vector that grew) is counted; wiped
// memory (vault::SecretBytes) is not. Off under a sanitizer, which brings its own allocator.
//
// Every value here is made up and could never be a real sign-in.
#include "app/engine/claude_token.h"
#include "app/engine/engine.h"
#include "app/migration/v1_json.h"
#include "app/wall/wall.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <new>
#include <string>
#include <string_view>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define NEXUS_TOKEN_TEST_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define NEXUS_TOKEN_TEST_SANITIZER 1
#else
#define NEXUS_TOKEN_TEST_SANITIZER 0
#endif
#else
#define NEXUS_TOKEN_TEST_SANITIZER 0
#endif

namespace {

// The freed-memory scan's state. The needle is a constant array, never a heap copy, so the scan cannot find itself.
std::atomic<bool> g_scan{false};
const char* g_needle = nullptr;
std::size_t g_needle_size = 0;
std::atomic<unsigned> g_freed_copies{0};

#if !NEXUS_TOKEN_TEST_SANITIZER
constexpr std::size_t kHeader = alignof(std::max_align_t) > sizeof(std::size_t) ? alignof(std::max_align_t)
                                                                                 : sizeof(std::size_t);

bool block_holds_needle(const unsigned char* p, std::size_t size) {
    if (g_needle == nullptr || g_needle_size == 0 || size < g_needle_size) return false;
    for (std::size_t i = 0; i + g_needle_size <= size; ++i) {
        if (std::memcmp(p + i, g_needle, g_needle_size) == 0) return true;
    }
    return false;
}
#endif

} // namespace

#if !NEXUS_TOKEN_TEST_SANITIZER
#if defined(__GNUC__) && !defined(__clang__)
#define NEXUS_TEST_NOINLINE __attribute__((noinline))
#else
#define NEXUS_TEST_NOINLINE
#endif
// Each block carries its size in a header, so the scan reads exactly the bytes that were handed out.
NEXUS_TEST_NOINLINE void* operator new(std::size_t size) {
    void* raw = std::malloc(size + kHeader);
    if (raw == nullptr) throw std::bad_alloc();
    *static_cast<std::size_t*>(raw) = size;
    return static_cast<unsigned char*>(raw) + kHeader;
}
NEXUS_TEST_NOINLINE void operator delete(void* p) noexcept {
    if (p == nullptr) return;
    unsigned char* raw = static_cast<unsigned char*>(p) - kHeader;
    const std::size_t size = *reinterpret_cast<std::size_t*>(raw);
    if (g_scan.load(std::memory_order_relaxed) && block_holds_needle(static_cast<unsigned char*>(p), size)) {
        g_freed_copies.fetch_add(1, std::memory_order_relaxed);
    }
    std::free(raw);
}
NEXUS_TEST_NOINLINE void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
NEXUS_TEST_NOINLINE void* operator new[](std::size_t size) { return ::operator new(size); }
NEXUS_TEST_NOINLINE void operator delete[](void* p) noexcept { ::operator delete(p); }
NEXUS_TEST_NOINLINE void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }
NEXUS_TEST_NOINLINE void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try {
        return ::operator new(size);
    } catch (...) {
        return nullptr;
    }
}
NEXUS_TEST_NOINLINE void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    return ::operator new(size, std::nothrow);
}
NEXUS_TEST_NOINLINE void operator delete(void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }
NEXUS_TEST_NOINLINE void operator delete[](void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }
#undef NEXUS_TEST_NOINLINE
#endif

namespace {

using namespace nexus::app;
namespace drv = nexus::app::drivers;
namespace fs = std::filesystem;

int g_failures = 0;
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            ++g_failures;                                                                 \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                                 \
    } while (0)

// Made-up sign-ins, as constant arrays (never on the heap: see the scan above).
constexpr char kToken[] = "made-up-claude-sign-in-for-a-test-only-5d2e71";
constexpr char kSharedToken[] = "made-up-shared-account-sign-in-not-real-904c";
constexpr char kPaddedStored[] = "  made-up-padded-sign-in-not-real-1b3a\r\n\n";
constexpr char kPaddedToken[] = "made-up-padded-sign-in-not-real-1b3a";
constexpr char kTwoWords[] = "made-up-sign-in two-words";
constexpr char kTwoLines[] = "made-up-line-one\nmade-up-line-two\n";
constexpr char kVar[] = "CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR";

struct Scratch {
    fs::path path;
    explicit Scratch(const char* prefix) {
        std::string tmpl = (fs::temp_directory_path() / (std::string(prefix) + "-XXXXXX")).string();
        if (char* made = ::mkdtemp(tmpl.data())) path = made;
    }
    ~Scratch() {
        std::error_code ec;
        if (!path.empty()) fs::remove_all(path, ec);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
};

// What one spawn was handed, read as the child would read it.
struct Handed {
    bool spawned = false;
    int env_fd = -1;             // the number CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR names, or -1
    bool fd_kept = false;        // that number is among the descriptors the child keeps
    bool cloexec_in_parent = false;
    bool matches = false;        // its bytes are exactly the expected token and a newline
    bool eof = false;            // and then end of file: no write end left open anywhere
    bool token_in_argv = false;
    bool token_in_env = false;
    bool kept_by_wall_plan = false;  // Linux: nexus-wall-exec's plan keeps it (not looked at elsewhere)
    dev_t dev = 0;
    ino_t ino = 0;
    std::size_t kept_fds = 0;
};

class HandingHost final : public drv::MockProcessHost {
public:
    std::string_view expect;
    Handed last;
    bool fail_spawn = false;  // the spawn fails after it has looked at what it was handed

    drv::Status spawn(const drv::HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                      std::unique_ptr<drv::ProcessHandle>& out) override {
        last = Handed{};
        last.spawned = true;
        last.kept_fds = preserve_fds.size();
        if (!expect.empty()) {
            for (const auto& a : spec.argv) last.token_in_argv = last.token_in_argv || a.find(expect) != std::string::npos;
            for (const auto& [k, v] : spec.env) {
                last.token_in_env = last.token_in_env || v.find(expect) != std::string::npos ||
                                    k.find(expect) != std::string::npos;
            }
        }
        const auto var = spec.env.find(kVar);
        if (var != spec.env.end()) {
            last.env_fd = std::atoi(var->second.c_str());
            read_handed(preserve_fds);
        }
#if defined(__linux__)
        if (last.env_fd >= 0) last.kept_by_wall_plan = plan_keeps(spec.argv, last.env_fd);
#endif
        if (fail_spawn) return drv::Status::failed("stand-in spawn failure");
        return drv::MockProcessHost::spawn(spec, preserve_fds, out);
    }

private:
    void read_handed(const std::vector<int>& preserve_fds) {
        const int fd = last.env_fd;
        last.fd_kept = std::find(preserve_fds.begin(), preserve_fds.end(), fd) != preserve_fds.end();
        const int fdflags = ::fcntl(fd, F_GETFD);
        last.cloexec_in_parent = fdflags >= 0 && (fdflags & FD_CLOEXEC) != 0;
        struct stat st {};
        if (::fstat(fd, &st) == 0) {
            last.dev = st.st_dev;
            last.ino = st.st_ino;
        }
        // Non-blocking, so a write end left open reads as "would block" rather than a wait.
        const int flflags = ::fcntl(fd, F_GETFL);
        if (flflags < 0 || ::fcntl(fd, F_SETFL, flflags | O_NONBLOCK) != 0) return;
        char buf[512];
        std::size_t got = 0;
        for (;;) {
            if (got == sizeof(buf)) break;
            const ssize_t n = ::read(fd, buf + got, sizeof(buf) - got);
            if (n > 0) {
                got += static_cast<std::size_t>(n);
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            last.eof = n == 0;
            break;
        }
        last.matches = got == expect.size() + 1 && std::memcmp(buf, expect.data(), expect.size()) == 0 &&
                       buf[expect.size()] == '\n';
        volatile char* wipe = buf;
        for (std::size_t i = 0; i < sizeof(buf); ++i) wipe[i] = 0;
    }

#if defined(__linux__)
    // The plan nexus-wall-exec is handed (--plan-fd N, a memfd), read back: its keep_fds are the descriptors it leaves
    // open when it closes every other one above stderr.
    static bool plan_keeps(const std::vector<std::string>& argv, int fd) {
        const auto it = std::find(argv.begin(), argv.end(), std::string("--plan-fd"));
        if (it == argv.end() || it + 1 == argv.end()) return false;
        const int plan_fd = std::atoi((it + 1)->c_str());
        struct stat st {};
        if (::fstat(plan_fd, &st) != 0 || st.st_size <= 0) return false;
        std::string encoded(static_cast<std::size_t>(st.st_size), '\0');
        if (::pread(plan_fd, encoded.data(), encoded.size(), 0) != static_cast<ssize_t>(encoded.size())) return false;
        wall::LinuxWallPlan plan;
        if (!wall::deserialize_linux_plan(encoded, plan)) return false;
        return std::find(plan.keep_fds.begin(), plan.keep_fds.end(), fd) != plan.keep_fds.end();
    }
#endif
};

// The parent's copy of the handed descriptor is gone: the number is closed, or names another file now.
bool parent_copy_closed(const Handed& h) {
    if (h.env_fd < 0) return true;
    struct stat st {};
    if (::fstat(h.env_fd, &st) != 0) return errno == EBADF;
    return st.st_dev != h.dev || st.st_ino != h.ino;
}

vault::SecretBytes secret(std::string_view text) { return vault::SecretBytes(text); }

struct Seat {
    const char* name;
    bool admin;
    std::vector<std::string> accounts;  // the AI's accounts in ais.json
};

// A state directory with a roster (nexus-config/accounts.json and ais.json: these AIs, their accounts, every one a
// Claude account, but one named codex-<x>) and a vault with each AI's own seat, before the engine opens it.
std::vector<vault::PqIdentity> make_seats(const fs::path& base, const std::vector<Seat>& seats) {
    std::vector<std::string> names;
    std::string ais;
    for (const Seat& seat : seats) {
        std::string list;
        for (const std::string& a : seat.accounts) {
            list += (list.empty() ? "\"" : ",\"") + a + "\"";
            if (std::find(names.begin(), names.end(), a) == names.end()) names.push_back(a);
        }
        ais += std::string(ais.empty() ? "" : ",") + "{\"name\":\"" + seat.name + "\",\"accounts\":[" + list +
               "],\"admin\":" + (seat.admin ? "true" : "false") + "}";
    }
    std::string accounts;
    for (const std::string& a : names) {
        accounts += std::string(accounts.empty() ? "" : ",") + "{\"name\":\"" + a +
                    "\",\"provider\":\"" + (a.rfind("codex-", 0) == 0 ? "codex" : "claude") +
                    "\",\"billing\":\"subscription\"}";
    }
    std::error_code ec;
    fs::create_directories(base / "nexus-config", ec);
    if (FILE* f = std::fopen((base / "nexus-config" / "accounts.json").c_str(), "w")) {
        std::fputs(("{\"version\":3,\"owner\":\"pat\",\"accounts\":[" + accounts + "]}").c_str(), f);
        std::fclose(f);
    }
    if (FILE* f = std::fopen((base / "nexus-config" / "ais.json").c_str(), "w")) {
        std::fputs(("{\"version\":2,\"ais\":[" + ais + "]}").c_str(), f);
        std::fclose(f);
    }
    std::vector<vault::PqIdentity> ids(seats.size());
    vault::VaultStore pre((base / "vault").string());
    CHECK(pre.load().ok());
    for (std::size_t i = 0; i < seats.size(); ++i) {
        CHECK(pre.create_seat_identity(seats[i].name, seats[i].name, vault::Owner{"made-up-owner"}, ids[i], seats[i].admin,
                                       false).ok());
    }
    return ids;
}

void store_token(const fs::path& base, const char* seat, const vault::PqIdentity& id, std::string_view account,
                 std::string_view value) {
    vault::VaultStore pre((base / "vault").string());
    CHECK(pre.load().ok());
    CHECK(pre.accept_secret(seat, engine::claude_token_secret_name(account), secret(value), id).ok());
}

drv::SessionConfig session(const fs::path& base, const char* id, const char* ai, drv::Harness harness,
                           const char* account) {
    drv::SessionConfig scfg;
    scfg.session_id = id;
    scfg.ai_name = ai;
    scfg.harness = harness;
    scfg.account = account;
    // A program that exists, as the wall resolves the command it wraps; the stand-in spawn never runs it.
    scfg.binary = fs::exists("/usr/bin/true") ? "/usr/bin/true" : "/bin/true";
    // The AI's own harness home, the only account home a walled seat may be given.
    scfg.account_home = (base / "harness" / (harness == drv::Harness::Codex ? "codex" : "claude") / ai).string();
    scfg.project_dir = (base / "work" / ai).string();
    std::error_code ec;
    fs::create_directories(scfg.account_home, ec);
    fs::permissions(scfg.account_home, fs::perms::owner_all, fs::perm_options::replace, ec);
    fs::create_directories(scfg.project_dir, ec);
    return scfg;
}

// Starts `scfg` through the engine with the freed-memory scan on for `expect`, and says what the spawn was handed.
drv::Status start(engine::UnifiedServerEngine& eng, HandingHost& host, const drv::SessionConfig& scfg,
                  std::string_view expect, unsigned& freed_copies) {
    host.expect = expect;
    host.last = Handed{};
    CHECK(eng.drivers().create_or_update_session(scfg).is_ok());
    g_needle = expect.empty() ? nullptr : expect.data();
    g_needle_size = expect.size();
    g_freed_copies.store(0);
    g_scan.store(true);
    const drv::Status st = eng.drivers().start_driver(scfg.session_id);
    g_scan.store(false);
    freed_copies = g_freed_copies.load();
    g_needle = nullptr;
    g_needle_size = 0;
    return st;
}

engine::EngineConfig engine_config(const fs::path& base, HandingHost& host) {
    engine::EngineConfig cfg;
    cfg.state_dir = base.string();
    cfg.driver_process_host_override = &host;
    // A stand-in wall program for Linux (the plan is built and handed to it, nothing runs it): the platform wall still
    // decides the wrapped command and the descriptors the child keeps.
    const fs::path wall_exec = base / "bin" / "nexus-wall-exec";
    std::error_code ec;
    fs::create_directories(wall_exec.parent_path(), ec);
    if (FILE* f = std::fopen(wall_exec.c_str(), "w")) {
        std::fputs("#!/bin/sh\nexit 0\n", f);
        std::fclose(f);
    }
    fs::permissions(wall_exec, fs::perms::owner_all | fs::perms::group_exec | fs::perms::others_exec,
                    fs::perm_options::replace, ec);
    cfg.wall_exec_bin = wall_exec.string();
    return cfg;
}

#if !NEXUS_TOKEN_TEST_SANITIZER
std::string* volatile g_kept_copy = nullptr;

// The scan is not empty: a heap copy of the token, freed while it is on, is found, and one freed with it off is not.
void test_scan_finds_a_freed_copy() {
    g_needle = kToken;
    g_needle_size = sizeof(kToken) - 1;
    g_freed_copies.store(0);
    g_scan.store(true);
    g_kept_copy = new std::string(kToken);
    delete g_kept_copy;
    g_scan.store(false);
    CHECK(g_freed_copies.load() == 1);
    g_kept_copy = new std::string(kToken);
    delete g_kept_copy;
    CHECK(g_freed_copies.load() == 1);
    g_kept_copy = nullptr;
    g_needle = nullptr;
    g_needle_size = 0;
}
#endif

// The name the migration imports v1's accounts/<account>/oauth-token under is the name the start reads.
void test_secret_name_is_the_migrations() {
    CHECK(engine::claude_token_secret_name("acct-a") == "ACCT_ACCT_A_OAUTH_TOKEN");
    CHECK(engine::claude_token_secret_name("acct-a") ==
          nexus::app::migration::canonical_vault_secret_name("acct-a", "oauth-token"));
}

// v1 account.ts readAccount: the file's text, whitespace off both ends, must be one token on one line.
void test_token_text_as_v1_reads_it() {
    CHECK(engine::claude_token_of(secret(kToken)) == kToken);
    CHECK(engine::claude_token_of(secret(kPaddedStored)) == kPaddedToken);
    CHECK(engine::claude_token_of(secret(kTwoWords)).empty());
    CHECK(engine::claude_token_of(secret(kTwoLines)).empty());
    CHECK(engine::claude_token_of(secret(" \n\t\r\n")).empty());
    CHECK(engine::claude_token_of(vault::SecretBytes()).empty());
    const vault::SecretBytes stored(kPaddedStored);
    const std::string_view view = engine::claude_token_of(stored);
    // A view into the wiped buffer, never a copy of it.
    CHECK(!view.empty() && view.data() >= stored.view_utf8().data() &&
          view.data() + view.size() <= stored.view_utf8().data() + stored.size());
}

// The admin seat's Claude: the token from its own seat, on a descriptor the child keeps and the parent no longer
// holds, named by number only; in no argument and no environment value; no copy of it left in freed memory.
void test_admin_start_hands_the_token_on_a_descriptor() {
    Scratch base("nexus-claude-token-admin");
    CHECK(!base.path.empty());
    const auto ids = make_seats(base.path, {{"emma", true, {"acct-a"}}});
    store_token(base.path, "emma", ids[0], "acct-a", kToken);
    HandingHost host;
    engine::UnifiedServerEngine eng(engine_config(base.path, host));
    CHECK(eng.open().ok());
    CHECK(eng.seat_is_admin("emma"));

    unsigned freed = 0;
    const auto scfg = session(base.path, "s-admin", "emma", drv::Harness::Claude, "acct-a");
    CHECK(start(eng, host, scfg, kToken, freed).is_ok());
    const Handed h = host.last;
    CHECK(h.spawned);
    CHECK(h.env_fd >= 3);
    CHECK(h.fd_kept);
    CHECK(h.cloexec_in_parent);
    CHECK(h.matches);
    CHECK(h.eof);
    CHECK(!h.token_in_argv);
    CHECK(!h.token_in_env);
    CHECK(parent_copy_closed(h));
#if !NEXUS_TOKEN_TEST_SANITIZER
    if (freed != 0) std::fprintf(stderr, "freed blocks holding the token: %u\n", freed);
    CHECK(freed == 0);
#endif
    const auto* snap = eng.drivers().session("s-admin");
    CHECK(snap != nullptr && snap->driver_alive);
    eng.close();
}

// A non-admin seat's Claude, inside the platform wall: the descriptor survives the wrapping (on Linux, in the plan's
// kept descriptors, so nexus-wall-exec does not close it). The account is shared and its token sits in the seat the
// migration put it in, the first AI that uses it (emma's): the start finds it there and hands noor that token only.
void test_walled_start_keeps_the_descriptor() {
    Scratch base("nexus-claude-token-walled");
    CHECK(!base.path.empty());
    const auto ids = make_seats(base.path, {{"emma", true, {"acct-shared", "acct-other"}},
                                            {"noor", false, {"acct-shared"}}});
    store_token(base.path, "emma", ids[0], "acct-shared", kSharedToken);
    store_token(base.path, "emma", ids[0], "acct-other", kToken);
    HandingHost host;
    engine::UnifiedServerEngine eng(engine_config(base.path, host));
    CHECK(eng.open().ok());
    CHECK(!eng.seat_is_admin("noor"));
    // v1 hooked a limited Claude too (wall.ts wallHooks). Here its hook is for the two tools whose work would outlive the
    // person's stop, and no other: its wall holds the rest.
    std::string registered;
    std::vector<std::string> answers;
    host.set_reply_handler([&](std::string_view line) {
        if (line.find("\"PreToolUse\":[") != std::string_view::npos) registered = line;
        if (line.find("\"control_response\"") != std::string_view::npos) answers.emplace_back(line);
        return std::vector<std::string>{};
    });

    unsigned freed = 0;
    const auto scfg = session(base.path, "s-walled", "noor", drv::Harness::Claude, "acct-shared");
    const drv::Status st = start(eng, host, scfg, kSharedToken, freed);
    if (!st.is_ok()) std::fprintf(stderr, "walled start: %s\n", st.message().c_str());
    CHECK(st.is_ok());
    CHECK(registered.find("nexus_admin_guards") != std::string::npos);
    CHECK(registered.find("\"matcher\":\"CronCreate|RemoteTrigger\"") != std::string::npos);
    CHECK(registered.find("\"onFailure\":\"block\"") != std::string::npos);
    const Handed h = host.last;
    CHECK(h.spawned);
    CHECK(h.env_fd >= 3);
    CHECK(h.fd_kept);
    CHECK(h.matches);
    CHECK(h.eof);
    CHECK(!h.token_in_argv);
    CHECK(!h.token_in_env);
#if defined(__linux__)
    CHECK(h.kept_by_wall_plan);
#endif
    CHECK(parent_copy_closed(h));
#if !NEXUS_TOKEN_TEST_SANITIZER
    if (freed != 0) std::fprintf(stderr, "freed blocks holding the token: %u\n", freed);
    CHECK(freed == 0);
#endif
    // A cron that outlives the session and a remote trigger are refused; a session's own cron goes.
    const auto asked = [&](const std::string& id, const std::string& tool, const std::string& input) {
        answers.clear();
        host.enqueue_stdout_all(R"({"type":"control_request","request_id":")" + id +
                                R"(","request":{"subtype":"hook_callback","callback_id":"nexus_admin_guards","input":{"tool_name":")" +
                                tool + R"(","tool_input":)" + input + "}}}");
        CHECK(eng.drivers().poll_session("s-walled", 0, 1).is_ok());
        CHECK(answers.size() == 1 && answers.front().find("\"" + id + "\"") != std::string::npos);
        return answers.empty() ? std::string() : answers.front();
    };
    CHECK(asked("h-1", "CronCreate", R"({"cron":"0 8 * * *","durable":true})").find("\"permissionDecision\":\"deny\"") != std::string::npos);
    CHECK(asked("h-2", "RemoteTrigger", "{}").find("\"permissionDecision\":\"deny\"") != std::string::npos);
    CHECK(asked("h-3", "CronCreate", R"({"cron":"0 8 * * *"})").find("deny") == std::string::npos);
    eng.close();
}

// v1 trims the file's text; the descriptor carries the token alone and one newline.
void test_padded_token_is_handed_trimmed() {
    Scratch base("nexus-claude-token-padded");
    CHECK(!base.path.empty());
    const auto ids = make_seats(base.path, {{"emma", true, {"acct-a"}}});
    store_token(base.path, "emma", ids[0], "acct-a", kPaddedStored);
    HandingHost host;
    engine::UnifiedServerEngine eng(engine_config(base.path, host));
    CHECK(eng.open().ok());
    unsigned freed = 0;
    CHECK(start(eng, host, session(base.path, "s-padded", "emma", drv::Harness::Claude, "acct-a"), kPaddedToken,
                freed).is_ok());
    CHECK(host.last.matches && host.last.eof);
    CHECK(parent_copy_closed(host.last));
#if !NEXUS_TOKEN_TEST_SANITIZER
    if (freed != 0) std::fprintf(stderr, "freed blocks holding the token: %u\n", freed);
    CHECK(freed == 0);
#endif
    // The redactor had the stored, padded value from the vault; the token alone is now listed too.
    CHECK(eng.shared_redactor() != nullptr &&
          eng.shared_redactor()->scrub(std::string("said ") + kPaddedToken + " aloud").find(kPaddedToken) ==
              std::string::npos);
    // The control: a value of the same shape that nothing registered is left as it is.
    CHECK(eng.shared_redactor() != nullptr &&
          eng.shared_redactor()->scrub("said made-up-control-value-never-registered-7f aloud")
                  .find("made-up-control-value-never-registered-7f") != std::string::npos);
    eng.close();
}

// No seat holds the account's token: the start is refused, no-credential, with v1's cause and fix (account.ts
// readAccount, makeToken), before anything is spawned, so Claude never starts to look for a login of its own. A session
// with no account at all likewise.
void test_no_token_refuses_the_start() {
    Scratch base("nexus-claude-token-none");
    CHECK(!base.path.empty());
    const auto ids = make_seats(base.path, {{"emma", true, {"acct-unsigned", "acct-other"}}});
    store_token(base.path, "emma", ids[0], "acct-other", kToken);
    HandingHost host;
    engine::UnifiedServerEngine eng(engine_config(base.path, host));
    CHECK(eng.open().ok());
    unsigned freed = 0;
    const drv::Status st =
        start(eng, host, session(base.path, "s-none", "emma", drv::Harness::Claude, "acct-unsigned"), {}, freed);
    CHECK(!st.is_ok());
    CHECK(st.message().rfind("no-credential: ", 0) == 0);
    CHECK(st.message().find("the account acct-unsigned is not logged in") != std::string::npos);
    CHECK(st.message().find("ACCT_ACCT_UNSIGNED_OAUTH_TOKEN") != std::string::npos);
    CHECK(st.message().find("claude setup-token") != std::string::npos);
    CHECK(st.message().find("made-up") == std::string::npos);
    CHECK(!host.last.spawned);
    const auto* snap = eng.drivers().session("s-none");
    CHECK(snap != nullptr && !snap->driver_alive && !snap->durable_live);

    auto bare = session(base.path, "s-bare", "emma", drv::Harness::Claude, "acct-bare");
    bare.account.clear();
    const drv::Status bare_st = start(eng, host, bare, {}, freed);
    CHECK(!bare_st.is_ok());
    CHECK(bare_st.message().find("runs on no account") != std::string::npos);
    CHECK(!host.last.spawned);
    eng.close();
}

// The search asks only the AI's own seat, the server's and the seats of AIs the roster assigns the account: a token
// under the account's name in another AI's seat is never handed over.
void test_token_in_an_unassigned_seat_is_not_used() {
    Scratch base("nexus-claude-token-unassigned");
    CHECK(!base.path.empty());
    const auto ids = make_seats(base.path, {{"emma", true, {"acct-a"}}, {"noor", false, {"acct-b"}},
                                            {"zed", false, {"acct-z"}}});
    store_token(base.path, "zed", ids[2], "acct-b", kToken);
    store_token(base.path, "emma", ids[0], "acct-b", kToken);
    HandingHost host;
    engine::UnifiedServerEngine eng(engine_config(base.path, host));
    CHECK(eng.open().ok());
    unsigned freed = 0;
    const drv::Status st =
        start(eng, host, session(base.path, "s-unassigned", "noor", drv::Harness::Claude, "acct-b"), kToken, freed);
    CHECK(!st.is_ok());
    CHECK(st.message().rfind("no-credential: ", 0) == 0);
    CHECK(!host.last.spawned);
    eng.close();
}

// A seat that cannot be read (here its key is gone) does not end the search: noor's start passes over noor's own
// seat and emma's, and finds the shared account's token in zed's. With no readable seat holding it, the refusal is the
// first broken seat's, by name, never "is not logged in".
void test_unreadable_seat_does_not_end_the_search() {
    for (const bool zed_holds_it : {true, false}) {
        Scratch base("nexus-claude-token-unreadable");
        CHECK(!base.path.empty());
        const auto ids = make_seats(base.path, {{"emma", true, {"acct-shared"}}, {"noor", false, {"acct-shared"}},
                                                {"zed", false, {"acct-shared"}}});
        if (zed_holds_it) store_token(base.path, "zed", ids[2], "acct-shared", kSharedToken);
        vault::VaultStore store((base.path / "vault").string());
        CHECK(store.load().ok());
        for (const char* broken : {"noor", "emma"}) {
            CHECK(fs::remove(base.path / "vault" / "keys" / (std::string(broken) + ".nxkey")));
        }
        vault::SecretBytes token;
        bool found = !zed_holds_it;
        const vault::Status fs_st =
            engine::find_claude_token(store, "noor", "acct-shared", {"emma", "noor", "zed"}, token, found);
        CHECK(found == zed_holds_it);
        CHECK(fs_st.ok() == zed_holds_it);
        CHECK(token.view_utf8() == (zed_holds_it ? std::string_view(kSharedToken) : std::string_view{}));
        if (zed_holds_it) continue;
        CHECK(fs_st.code == vault::ErrorCode::missing_key);
        CHECK(fs_st.message.find("'noor'") != std::string::npos);
        // A key damaged since the vault was read is named by its seat too.
        const fs::path zed_key = base.path / "vault" / "keys" / "zed.nxkey";
        if (FILE* f = std::fopen(zed_key.c_str(), "w")) {
            std::fputs("damaged\n", f);
            std::fclose(f);
        }
        const vault::Status damaged = engine::find_claude_token(store, "zed", "acct-shared", {}, token, found);
        CHECK(!damaged.ok());
        CHECK(!found);
        CHECK(damaged.message.find("'zed'") != std::string::npos);

        const auto source = engine::make_claude_token_source(
            store,
            [](std::string_view) {
                engine::ClaudeAccountRoster known;
                known.holders = {"emma", "noor", "zed"};
                known.accounts = {"acct-shared"};
                return known;
            },
            nullptr);
        drv::SessionConfig scfg;
        scfg.session_id = "s-unreadable";
        scfg.ai_name = "noor";
        scfg.harness = drv::Harness::Claude;
        scfg.account = "acct-shared";
        int fd = -1;
        const drv::Status st = source(scfg, fd);
        CHECK(!st.is_ok());
        CHECK(fd == -1);
        CHECK(st.message().find("could not be read from the vault") != std::string::npos);
        CHECK(st.message().find("is not logged in") == std::string::npos);
    }
}

// Account names the vault name folds together (work.1 and work-1 are both ACCT_WORK_1_OAUTH_TOKEN, by the migration's
// one fold, canonical_vault_secret_name) are refused at the start while the roster names both, whichever is started,
// so neither can be handed the other's login. The runtime guard is tried on the token source itself, with a roster
// that no open() validated (a roster check at open may refuse such names first; this guard must hold without it).
void test_colliding_accounts_are_refused_by_the_source() {
    Scratch base("nexus-claude-token-collide-source");
    CHECK(!base.path.empty());
    CHECK(engine::claude_token_secret_name("work.1") ==
          nexus::app::migration::canonical_vault_secret_name("work-1", engine::kClaudeTokenFile));
    vault::PqIdentity noor;
    {
        vault::VaultStore pre((base.path / "vault").string());
        CHECK(pre.load().ok());
        CHECK(pre.create_seat_identity("noor", "noor", vault::Owner{"made-up-owner"}, noor, false, false).ok());
        CHECK(pre.accept_secret("noor", engine::claude_token_secret_name("work.1"), secret(kToken), noor).ok());
    }
    vault::VaultStore store((base.path / "vault").string());
    CHECK(store.load().ok());
    const auto source = engine::make_claude_token_source(
        store,
        [](std::string_view) {
            engine::ClaudeAccountRoster known;
            known.holders = {"noor"};
            known.accounts = {"acct-a", "work.1", "work-1"};
            return known;
        },
        nullptr);
    for (const char* account : {"work.1", "work-1"}) {
        drv::SessionConfig scfg;
        scfg.session_id = std::string("s-") + account;
        scfg.ai_name = "noor";
        scfg.harness = drv::Harness::Claude;
        scfg.account = account;
        int fd = -1;
        const drv::Status st = source(scfg, fd);
        CHECK(!st.is_ok());
        CHECK(fd == -1);
        CHECK(st.message().find("shares its vault name ACCT_WORK_1_OAUTH_TOKEN") != std::string::npos);
        CHECK(st.message().find("made-up") == std::string::npos);
    }
    // The same source hands the token once the roster names only one of them.
    const auto single = engine::make_claude_token_source(
        store,
        [](std::string_view) {
            engine::ClaudeAccountRoster known;
            known.holders = {"noor"};
            known.accounts = {"acct-a", "work.1"};
            return known;
        },
        nullptr);
    drv::SessionConfig scfg;
    scfg.session_id = "s-single";
    scfg.ai_name = "noor";
    scfg.harness = drv::Harness::Claude;
    scfg.account = "work.1";
    int fd = -1;
    CHECK(single(scfg, fd).is_ok());
    CHECK(fd >= 3);
    if (fd >= 0) ::close(fd);
    CHECK(engine::colliding_accounts("work.1", {"acct-a", "work.1", "work-1", "WORK_1"}) ==
          std::vector<std::string>({"work-1", "WORK_1"}));
    CHECK(engine::colliding_accounts("acct-a", {"acct-a", "work.1", "work-1"}).empty());
}

// Through the engine: a roster naming both work.1 and work-1 is refused, at open (a roster check) or at the start;
// either way nothing is spawned and no token is handed.
void test_colliding_accounts_never_start() {
    Scratch base("nexus-claude-token-collide");
    CHECK(!base.path.empty());
    const auto ids = make_seats(base.path, {{"emma", true, {"acct-a"}}, {"noor", false, {"work.1", "work-1"}}});
    store_token(base.path, "noor", ids[1], "work.1", kToken);
    HandingHost host;
    engine::UnifiedServerEngine eng(engine_config(base.path, host));
    if (!eng.open().ok()) {
        CHECK(host.spawned_specs().empty());
        return;
    }
    unsigned freed = 0;
    for (const char* account : {"work.1", "work-1"}) {
        const std::string id = std::string("s-") + account;
        const drv::Status st =
            start(eng, host, session(base.path, id.c_str(), "noor", drv::Harness::Claude, account), kToken, freed);
        CHECK(!st.is_ok());
        CHECK(!host.last.spawned);
    }
    CHECK(host.spawned_specs().empty());
    eng.close();
}

// The migration refuses two v1 secrets that would import under one vault name, naming both, before it writes the
// vault (the second was dropped before).
void test_migration_refuses_colliding_names() {
    auto secret_file = [](const char* account, const char* what) {
        migration::V1SecretFile f;
        f.account = account;
        f.what = what;
        return f;
    };
    std::vector<migration::V1SecretFile> fine;
    fine.push_back(secret_file("work.1", "oauth-token"));
    fine.push_back(secret_file("acct-a", "oauth-token"));
    CHECK(migration::check_vault_secret_names_distinct(fine).ok());
    std::vector<migration::V1SecretFile> folded;
    folded.push_back(secret_file("work.1", "oauth-token"));
    folded.push_back(secret_file("work-1", "oauth-token"));
    const auto st = migration::check_vault_secret_names_distinct(folded);
    CHECK(!st.ok());
    CHECK(st.message.find("accounts/work.1/oauth-token") != std::string::npos &&
          st.message.find("accounts/work-1/oauth-token") != std::string::npos &&
          st.message.find("ACCT_WORK_1_OAUTH_TOKEN") != std::string::npos);
    std::vector<migration::V1SecretFile> across;
    across.push_back(secret_file("a_b", "c"));
    across.push_back(secret_file("a", "b_c"));
    CHECK(!migration::check_vault_secret_names_distinct(across).ok());
}

// With stdin and stdout closed, a new pipe takes 0 and 1; the spawner sets the child's own stdin and stdout up over
// them, so the read end is moved to 3 or above. Run with nothing else open in this process.
void test_read_end_is_never_a_standard_descriptor() {
    std::fflush(stdout);
    const int saved_in = ::fcntl(0, F_DUPFD_CLOEXEC, 10);
    const int saved_out = ::fcntl(1, F_DUPFD_CLOEXEC, 10);
    if (saved_in >= 0) ::close(0);
    if (saved_out >= 0) ::close(1);
    int fd = -1;
    const drv::Status st = engine::claude_token_pipe(kToken, fd);
    char buf[128];
    ssize_t got = -1;
    if (st.is_ok() && fd >= 0) got = ::read(fd, buf, sizeof(buf));
    if (fd >= 0) ::close(fd);
    if (saved_in >= 0) {
        (void)::dup2(saved_in, 0);
        ::close(saved_in);
    }
    if (saved_out >= 0) {
        (void)::dup2(saved_out, 1);
        ::close(saved_out);
    }
    CHECK(st.is_ok());
    CHECK(fd >= 3);
    CHECK(got == static_cast<ssize_t>(sizeof(kToken)) && std::memcmp(buf, kToken, sizeof(kToken) - 1) == 0 &&
          buf[sizeof(kToken) - 1] == '\n');
    volatile char* wipe = buf;
    for (std::size_t i = 0; i < sizeof(buf); ++i) wipe[i] = 0;
}

// A stored value that is not one token on one line refuses the start, as v1 refused the file: nothing is spawned and
// the session is not marked live. The refusal names the vault entry, never its value.
void test_malformed_token_refuses_the_start() {
    for (const char* bad : {kTwoWords, kTwoLines}) {
        Scratch base("nexus-claude-token-bad");
        CHECK(!base.path.empty());
        const auto ids = make_seats(base.path, {{"emma", true, {"acct-a"}}});
        store_token(base.path, "emma", ids[0], "acct-a", bad);
        HandingHost host;
        engine::UnifiedServerEngine eng(engine_config(base.path, host));
        CHECK(eng.open().ok());
        unsigned freed = 0;
        const drv::Status st = start(eng, host, session(base.path, "s-bad", "emma", drv::Harness::Claude, "acct-a"),
                                     {}, freed);
        CHECK(!st.is_ok());
        CHECK(st.message().find("ACCT_ACCT_A_OAUTH_TOKEN") != std::string::npos);
        CHECK(st.message().find("made-up") == std::string::npos);
        CHECK(!host.last.spawned);
        const auto* snap = eng.drivers().session("s-bad");
        CHECK(snap != nullptr && !snap->driver_alive && !snap->durable_live);
        eng.close();
    }
}

// A spawn that fails leaves no copy of the descriptor open in the engine, and the session is not live.
void test_failed_spawn_closes_the_descriptor() {
    Scratch base("nexus-claude-token-spawn-fails");
    CHECK(!base.path.empty());
    const auto ids = make_seats(base.path, {{"emma", true, {"acct-a"}}});
    store_token(base.path, "emma", ids[0], "acct-a", kToken);
    HandingHost host;
    host.fail_spawn = true;
    engine::UnifiedServerEngine eng(engine_config(base.path, host));
    CHECK(eng.open().ok());
    unsigned freed = 0;
    CHECK(!start(eng, host, session(base.path, "s-fails", "emma", drv::Harness::Claude, "acct-a"), kToken, freed)
               .is_ok());
    CHECK(host.last.spawned && host.last.env_fd >= 3 && host.last.matches);
    CHECK(parent_copy_closed(host.last));
    const auto* snap = eng.drivers().session("s-fails");
    CHECK(snap != nullptr && !snap->driver_alive && !snap->durable_live);
    eng.close();
}

// Only Claude reads a sign-in descriptor: a Codex session of an AI the vault holds a Claude token for gets none.
void test_other_harnesses_get_no_descriptor() {
    Scratch base("nexus-claude-token-codex");
    CHECK(!base.path.empty());
    const auto ids = make_seats(base.path, {{"emma", true, {"acct-a", "codex-a"}}});
    store_token(base.path, "emma", ids[0], "acct-a", kToken);
    HandingHost host;
    engine::UnifiedServerEngine eng(engine_config(base.path, host));
    CHECK(eng.open().ok());
    unsigned freed = 0;
    CHECK(start(eng, host, session(base.path, "s-codex", "emma", drv::Harness::Codex, "codex-a"), kToken, freed)
              .is_ok());
    CHECK(host.last.spawned);
    CHECK(host.last.env_fd == -1);
    CHECK(host.last.kept_fds == 0);
    CHECK(!host.last.token_in_env && !host.last.token_in_argv);
    eng.close();
}

} // namespace

int main() {
#if !NEXUS_TOKEN_TEST_SANITIZER
    test_scan_finds_a_freed_copy();
#endif
    test_secret_name_is_the_migrations();
    test_token_text_as_v1_reads_it();
    test_read_end_is_never_a_standard_descriptor();
    test_admin_start_hands_the_token_on_a_descriptor();
    test_walled_start_keeps_the_descriptor();
    test_padded_token_is_handed_trimmed();
    test_no_token_refuses_the_start();
    test_token_in_an_unassigned_seat_is_not_used();
    test_unreadable_seat_does_not_end_the_search();
    test_colliding_accounts_are_refused_by_the_source();
    test_colliding_accounts_never_start();
    test_migration_refuses_colliding_names();
    test_malformed_token_refuses_the_start();
    test_failed_spawn_closes_the_descriptor();
    test_other_harnesses_get_no_descriptor();
    if (g_failures != 0) {
        std::fprintf(stderr, "engine_claude_token_test: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("engine_claude_token_test: all checks passed\n");
    return 0;
}
