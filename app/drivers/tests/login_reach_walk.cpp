// The trace walk of models/AppDriversLoginReach.tla: one Antigravity session of the real DriverSessionManager whose harness
// refuses its login at its session's request, the provider's host answering or not as the walk says. A login believed lost,
// and a session that opened well, begin all again.
//   login_reach_walk SEED STEPS OUT.tla [--faulty-believe]
// --faulty-believe: the refusal is believed with nobody asked (no login reach set). The model must refuse that trace.
#include "sessions.h"

#include "json.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

// The mock host, with a line said to one driver (the plain mock says it to all).
class Router final : public ProcessHost {
public:
    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                 std::unique_ptr<ProcessHandle>& out) override {
        std::unique_ptr<ProcessHandle> h;
        Status s = inner_.spawn(spec, preserve_fds, h);
        if (s.is_ok()) out = std::make_unique<Handle>(*this, std::move(h));
        return s;
    }
    std::uint64_t open_id = 0;    // the session's request not yet answered
    std::uint64_t prompt_id = 0;
    void say(std::int64_t pid, std::string line) { pending_[pid].push_back(std::move(line)); }

private:
    class Handle final : public ProcessHandle {
    public:
        Handle(Router& r, std::unique_ptr<ProcessHandle> h) : r_(r), h_(std::move(h)) {}
        Status write_line(std::string_view line) override {
            JsonValue doc;
            if (parse_json(line, doc).is_ok()) {
                const std::string method = doc.get_str("method").value_or("");
                const std::uint64_t id = doc.get_u64("id").value_or(0);
                if (method == "initialize") {
                    r_.say(h_->pid(), R"({"jsonrpc":"2.0","id":)" + std::to_string(id) + R"(,"result":{"protocolVersion":1,"authMethods":[]}})");
                }
                if (method == "session/new" || method == "session/load") r_.open_id = id;
                if (method == "session/prompt") r_.prompt_id = id;
            }
            return h_->write_line(line);
        }
        Status close_stdin() override { return h_->close_stdin(); }
        Status read_lines(int t, std::vector<std::string>& lines, bool& eof) override {
            Status s = h_->read_lines(t, lines, eof);
            auto& q = r_.pending_[h_->pid()];
            while (!q.empty()) {
                lines.push_back(std::move(q.front()));
                q.pop_front();
            }
            return s;
        }
        ProcessExit poll_exit() override { return h_->poll_exit(); }
        Status terminate(bool force) override { return h_->terminate(force); }
        std::int64_t pid() const override { return h_->pid(); }

    private:
        Router& r_;
        std::unique_ptr<ProcessHandle> h_;
    };
    MockProcessHost inner_;
    std::map<std::int64_t, std::deque<std::string>> pending_;
};

struct World {
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    Router host;
    std::unique_ptr<DriverSessionManager> mgr;
    std::uint64_t now = 1'800'000'000'000ULL;
    std::uint64_t asked = 0;

    explicit World(bool believe) {
        if (!st::Store::open(fs, "login-reach", st::OpenOptions{}, store).is_ok() ||
            !DriverSessionManager::open(*store, host, "srv-guid", "/srv", mgr).is_ok()) {
            throw std::runtime_error("no manager");
        }
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                 std::vector<int>&) {
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        mgr->set_admin_authority([](const std::string&) { return true; });
        mgr->set_driver_log([](std::string_view) {});
        if (!believe) {
            mgr->set_login_reach([this](const SessionConfig&, std::uint64_t check, std::uint64_t) {
                asked = check;
                return true;
            });
        }
        SessionConfig cfg;
        cfg.session_id = "s";
        cfg.ai_name = "ada";
        cfg.harness = Harness::Antigravity;
        cfg.account = "a";
        cfg.binary = "/opt/fixture/agy";
        cfg.project_dir = "/srv/project";
        cfg.account_home = std::filesystem::absolute("login-reach-home").string();
        cfg.include_project_tools = false;
        if (!mgr->create_or_update_session(cfg).is_ok()) throw std::runtime_error("no session");
    }
    const SessionSnapshot& snap() const { return *mgr->session("s"); }
    void poll() { (void)mgr->poll_session("s", 0, now); }
    void answer(std::uint64_t id, const std::string& rest) {
        host.say(mgr->driver_pid("s"), R"({"jsonrpc":"2.0","id":)" + std::to_string(id) + "," + rest + "}");
        for (int i = 0; i < 3; ++i) poll();
    }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "Usage: %s SEED STEPS OUT.tla [--faulty-believe]\n", argv[0]);
        return 2;
    }
    std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const bool believe = argc >= 5 && std::strcmp(argv[4], "--faulty-believe") == 0;
    const auto below = [&seed](std::uint32_t n) {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<std::uint32_t>(seed >> 32) % n;
    };
    std::vector<std::string> records;
    try {
        auto w = std::make_unique<World>(believe);
        const auto emit = [&](const char* op) {
            const SessionSnapshot& s = w->snap();
            const char* open = s.open_turn == 0 ? "none" : s.open_turn_is_peer ? "m" : "p";
            std::string q;
            for (const auto& p : s.queue) q += (q.empty() ? "" : ", ") + std::string(p.is_peer ? "\"m\"" : "\"p\"");
            const std::string_view boot = w->mgr->codex_boot_state("s");
            const bool booting = s.driver_alive && boot != "ready" && boot != "none";
            records.push_back(std::string("[op |-> \"") + op + "\", boot |-> " + (booting ? "TRUE" : "FALSE") + ", st |-> \"" + std::string(w->mgr->login_reach_state("s")) +
                              "\", open |-> \"" + open + "\", q |-> <<" + q + ">>, held |-> " +
                              (s.sign_in_held ? "TRUE" : "FALSE") + "]");
        };
        const auto reset = [&] {
            w = std::make_unique<World>(believe);
            emit("reset");
        };
        emit("init");
        while (records.size() <= steps) {
            const SessionSnapshot& s = w->snap();
            const std::string state(w->mgr->login_reach_state("s"));
            const std::string_view now_boots = w->mgr->codex_boot_state("s");
            if (s.queue.size() >= 4 && state == "ok" && s.open_turn == 0 && (now_boots == "none" || !s.driver_alive)) {
                if (!s.driver_down) throw std::runtime_error("four prompts wait, and nothing starts for them");
                // The harness said it was the network once too often (kMaxCutsSaid): only the next prompt tries again, and
                // the queue is as long as this walk lets it grow.
                reset();
                continue;
            }
            switch (below(8)) {
                case 0:
                case 1: {
                    if (s.queue.size() >= 4 || s.sign_in_held) break;
                    const bool peer = below(2) == 0;
                    const Status ps = w->mgr->submit_prompt("s", peer ? "mail" : "prompt", nullptr, peer, w->now);
                    if (!ps.is_ok()) throw std::runtime_error("a prompt was refused: " + ps.message());
                    emit(peer ? "mail" : "person");
                    break;
                }
                case 2:
                case 3: {
                    const std::string_view boot = w->mgr->codex_boot_state("s");
                    if (!s.driver_alive || boot == "ready" || boot == "none") break;
                    w->poll();  // the harness's first answer, and its session's request
                    if (w->host.open_id == 0) throw std::runtime_error("no session was asked for");
                    const std::uint64_t id = std::exchange(w->host.open_id, 0);
                    const bool cut = below(2) == 0;
                    w->answer(id, cut ? R"("error":{"code":-32000,"message":"Authentication required","data":{"cause":"dial tcp: no such host"}})"
                                      : R"("error":{"code":-32000,"message":"Authentication required"})");
                    emit(cut ? "cut" : "refused");
                    if (w->snap().sign_in_held) reset();
                    break;
                }
                case 4: {
                    if (state != "asking" && state != "recheck") break;
                    const bool reaches = below(2) == 0;
                    if (!w->mgr->login_reach_answer("s", w->asked, reaches ? "" : "no DNS answer", w->now).is_ok())
                        throw std::runtime_error("the answer was not taken");
                    emit(reaches ? "reachable" : "unreachable");
                    if (w->snap().sign_in_held) reset();
                    break;
                }
                case 5:
                case 6: {
                    if (state != "cut") break;
                    // The backoff passes, and the poll asks again when something waits.
                    w->now += 120000;
                    emit("time");
                    w->poll();
                    if (w->mgr->login_reach_state("s") == "recheck") emit("retry");
                    break;
                }
                case 7: {
                    const std::string_view boot = w->mgr->codex_boot_state("s");
                    if (!s.driver_alive || boot == "ready" || boot == "none" || below(3) != 0) break;
                    w->poll();
                    w->answer(std::exchange(w->host.open_id, 0), R"("result":{"sessionId":"vend"})");
                    emit("opened");
                    w->answer(w->host.prompt_id, R"("result":{"stopReason":"end_turn"})");
                    emit("done");
                    reset();  // its session is open now: nothing is refused on it any more
                    break;
                }
            }
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "login_reach_walk: after %zu records: %s\n", records.size(), e.what());
        return 1;
    }
    std::ofstream out(argv[3]);
    out << "---- MODULE AppDriversLoginReachTraceData ----\nEXTENDS Sequences, Integers\nTrace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) out << "  " << records[i] << (i + 1 < records.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    std::printf("records %zu\n", records.size() - 1);
    return out ? 0 : 1;
}
