// Row 1.11 with row 3.8: one AI's many nexus_mail calls, on a server that may open few files. Each call holds a
// descriptor while it runs, a store commit needs one of its own, and a store that fails stops the server for everybody.
// So the calls wait for a slot (descriptor_slots.h) and the store keeps spare descriptors (store/posix_fs.cpp).
// What each part catches:
//   - calls that all run at once: more held than the slots, one refused a descriptor, or a call refused for waiting
//   - a commit refused or a store that failed, with the calls in flight and with not one descriptor left
//   - an AI whose one call waits behind all of another's
// Real threads, files and descriptors, in this test's own directory and process (it lowers its own limit); no network:
// the backend holds /dev/null in place of a socket until it is told to end. Every wait has a bound.
#include "app/bus/traits.h"
#include "app/drivers/process.h"
#include "app/engine/engine.h"
#include "app/engine/open_files.h"
#include "app/engine/outbound_tools.h"
#include "app/store/store.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>

namespace eng = nexus::app::engine;
namespace ob = nexus::app::outbound;
namespace st = nexus::app::store;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;
#define CHECK_MSG(expr, msg)                                                                                   \
    do {                                                                                                       \
        if (!(expr)) {                                                                                         \
            ++g_failures;                                                                                      \
            std::fprintf(stderr, "%s:%d: FAILED: %s: %s\n", __FILE__, __LINE__, #expr, std::string(msg).c_str()); \
        }                                                                                                      \
    } while (0)
#define CHECK(expr) CHECK_MSG(expr, "")

constexpr rlim_t kLimit = 256;
constexpr int kCalls = 300;
constexpr auto kBound = std::chrono::seconds(20);

class HoldingBackend final : public ob::TlsBackend {
public:
    const char* name() const override { return "holding"; }
    std::unique_ptr<ob::TlsStream> connect(const ob::TlsDial& dial, std::string& why) override {
        const int fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
        {
            std::unique_lock<std::mutex> lock(mu);
            if (fd < 0) ++without_descriptor;
            most = std::max(most, ++holding);
            hosts.push_back(dial.host);
            changed.notify_all();
            (void)changed.wait_for(lock, kBound, [&] { return permits > 0; });
            --permits;
            --holding;
        }
        if (fd >= 0) ::close(fd);
        why = "ended by the test";
        return nullptr;
    }
    std::unique_ptr<ob::TlsStream> connect_plain(const ob::TlsDial& dial, std::string& why) override {
        return connect(dial, why);
    }
    // Waits until `n` calls have dialled.
    bool dialled(std::size_t n) {
        std::unique_lock<std::mutex> lock(mu);
        return changed.wait_for(lock, kBound, [&] { return hosts.size() >= n; });
    }
    void end(int n) {
        std::lock_guard<std::mutex> lock(mu);
        permits += n;
        changed.notify_all();
    }

    std::mutex mu;
    std::condition_variable changed;
    int permits = 0, holding = 0, most = 0, without_descriptor = 0;
    std::vector<std::string> hosts;
};

// The backend answers before any secret is wanted.
class NoSecret final : public ob::SecretSource {
public:
    bool lease(std::string_view, std::string_view, nexus::app::vault::SecretBytes&, std::string& why) override {
        why = "none in this test";
        return false;
    }
};

std::string mail_call(int id) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
           ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_mail\",\"arguments\":{\"action\":\"list\"}}}";
}

}  // namespace

int main() {
    struct rlimit low {kLimit, kLimit};
    CHECK(::setrlimit(RLIMIT_NOFILE, &low) == 0);
    const fs::path dir = fs::current_path() / "descriptor-limit-state";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "nexus-config");
    std::ofstream(dir / "nexus-config" / "accounts.json")
        << R"({"version":3,"owner":"pat","accounts":[{"name":"work","provider":"claude","billing":"subscription"}]})";
    std::ofstream(dir / "nexus-config" / "ais.json")
        << R"({"version":2,"ais":[{"name":"emma","accounts":["work"],"admin":false},)"
           R"({"name":"ada","accounts":["work"],"admin":false},)"
           R"({"name":"rowan","accounts":["work"],"admin":true}]})";

    // nexus_mail's own plan (plan_outbound_tool), each AI's mailbox on a host of its name.
    auto tools = std::make_shared<eng::OutboundTools>();
    tools->credentials_path = (dir / "nexus-config" / "credentials.json").string();
    tools->starlark = [](const std::string&, const std::string&, const std::string& args, std::string& out, std::string&) {
        const std::string ai = args.find("\"ada\"") != std::string::npos ? "ada" : "emma";
        out = "{\"outcome\":\"ran\",\"kind\":\"mail\",\"name\":\"" + ai + "-box\",\"account\":\"" + ai +
              "@mail.example\",\"secret\":\"MOX_X\",\"from\":\"ai\",\"host\":\"" + ai +
              ".example\",\"imap_port\":\"993\",\"smtp_port\":\"465\",\"tls\":\"true\",\"why\":\"\"}";
        return true;
    };
    tools->secrets = std::make_unique<NoSecret>();
    auto backend = std::make_unique<HoldingBackend>();
    HoldingBackend& wire = *backend;
    tools->mail = std::make_shared<const ob::MailClient>(
        *backend, tools->secrets.get(), [] { return std::uint64_t{0}; },
        ob::MailEnv{[] { return std::int64_t{0}; }, [] { return std::string("t"); }});
    tools->backend = std::move(backend);

    nexus::app::bus::ManualClock clock;
    nexus::app::drivers::MockProcessHost host;
    eng::EngineConfig cfg;
    cfg.state_dir = dir.string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.async_mcp_planner = [tools](const nexus::app::broker::CallerContext& caller, const std::string& tool,
                                    const nexus::app::broker::JsonValue& args) {
        return eng::plan_outbound_tool(tools, caller, tool, args);
    };
    eng::UnifiedServerEngine engine(cfg);
    const auto opened = engine.open();
    CHECK_MSG(opened.ok(), opened.what);
    if (!opened.ok()) return 1;
    const std::size_t slots = eng::outbound_descriptor_slots(eng::open_file_soft_limit());
    CHECK(slots == kLimit / 4);

    int row = 0;
    const auto commits = [&](int n) {
        for (int i = 0; i < n; ++i) {
            const auto s = engine.store().transact([&](st::Transaction& tx) {
                return tx.put("descriptor_limit_test", "row" + std::to_string(++row), st::Bytes{1}, st::SchemaVersion{1, 1, 1});
            });
            CHECK_MSG(s.is_ok(), s.message());
        }
        CHECK(engine.fail_stop().ok());
    };

    int answered = 0, refused = 0;
    const auto on_reply = [&](std::string late) {
        ++answered;
        if (late.find("REFUSED") != std::string::npos || late.find("limit reached") != std::string::npos) ++refused;
    };
    const auto emma = engine.open_async_connection(1, false);
    const auto ada = engine.open_async_connection(2, false);
    for (int i = 0; i < kCalls; ++i) {
        const std::string now = engine.handle_rpc_async("emma", mail_call(i + 1), emma, on_reply);
        CHECK_MSG(now.empty(), now);
    }
    CHECK(wire.dialled(slots));
    {
        std::lock_guard<std::mutex> lock(wire.mu);
        CHECK(static_cast<std::size_t>(wire.holding) == slots);
        CHECK(wire.without_descriptor == 0);
    }
    commits(30);

    // Not one descriptor left in the process: the store still commits, on its spare ones.
    std::vector<int> taken;
    for (int fd; (fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC)) >= 0;) taken.push_back(fd);
    CHECK(errno == EMFILE && !taken.empty());
    commits(30);
    // Nor does a compaction built beside the commits and then published leave it failed.
    std::shared_ptr<st::Compaction> compaction;
    CHECK(engine.store().begin_compaction(compaction).is_ok() && compaction != nullptr);
    if (compaction != nullptr) {
        const auto built = compaction->run();
        CHECK_MSG(built.is_ok(), built.message());
        commits(2);
        const auto published = engine.store().finish_compaction(compaction);
        CHECK_MSG(published.is_ok(), published.message());
    }
    commits(30);
    for (const int fd : taken) ::close(fd);

    // Ada's one call, behind some 236 of emma's, is the next to run.
    CHECK(engine.handle_rpc_async("ada", mail_call(9001), ada, on_reply).empty());
    wire.end(1);
    CHECK(wire.dialled(slots + 1));
    {
        std::lock_guard<std::mutex> lock(wire.mu);
        CHECK(!wire.hosts.empty() && wire.hosts.back() == "ada.example");
        CHECK(static_cast<std::size_t>(wire.most) == slots);
    }

    wire.end(kCalls);
    const auto until = std::chrono::steady_clock::now() + kBound;
    while (answered < kCalls + 1 && std::chrono::steady_clock::now() < until) {
        engine.wait_for_async_wakeup(50);
        (void)engine.drain_async_completions();
        commits(1);
    }
    CHECK_MSG(answered == kCalls + 1, std::to_string(answered));
    CHECK(refused == 0);
    {
        std::lock_guard<std::mutex> lock(wire.mu);
        CHECK(static_cast<std::size_t>(wire.most) == slots);
        CHECK(wire.without_descriptor == 0);
    }
    engine.close();
    fs::remove_all(dir, ec);
    std::printf("engine_descriptor_limit_test: %d failed\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
