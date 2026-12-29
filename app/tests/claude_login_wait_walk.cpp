// The trace walk of models/ClaudeLoginWait.tla: two Claude sessions of one account on the real DriverSessionManager,
// under the real book of renewals (app/engine/claude_renewals.h), with seeded prompts, messages, refusals, restarts,
// looks and runs' ends. A login lost begins all again.
//   claude_login_wait_walk SEED STEPS OUT.tla [--faulty-forget-queue]
#include "app/drivers/hook_calls.h"
#include "app/drivers/sessions.h"
#include "app/engine/claude_renewals.h"
#include "app/outbound/tests/walk.h"

#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;
using nexus::app::engine::ClaudeRenewals;
using nexus::app::engine::RenewalOutcome;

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
    void say(std::int64_t pid, std::string line) { pending_[pid].push_back(std::move(line)); }

private:
    class Handle final : public ProcessHandle {
    public:
        Handle(Router& r, std::unique_ptr<ProcessHandle> h) : r_(r), h_(std::move(h)) {}
        Status write_line(std::string_view line) override {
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

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                         std::vector<int>&) {
    return Status::ok();
}

const std::string kAccount = "work";
const char* const kIds[] = {"s1", "s2"};

// The two sessions, their account's book and its stored token.
struct World {
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    Router host;
    std::unique_ptr<DriverSessionManager> mgr;
    ClaudeRenewals book;
    bool token_ended = false;
    std::size_t looks = 0;  // at the stored token: the vault, in the engine
    std::uint64_t now = 1'800'000'000'000ULL;
    std::set<std::int64_t> spoke;  // the drivers that have said their first line

    World() {
        if (!st::Store::open(fs, "login-wait", st::OpenOptions{}, store).is_ok() ||
            !DriverSessionManager::open(*store, host, "srv-guid", "/srv", mgr).is_ok()) {
            throw std::runtime_error("no manager");
        }
        mgr->set_wall_wrapper(pass_through_wall);
        mgr->set_admin_authority([](const std::string&) { return true; });
        mgr->set_driver_log([](std::string_view) {});
        // As the engine wires them (claude_renewals_engine.cpp), with the stored token a flag.
        mgr->set_claude_token_source([this](const SessionConfig&, int&) {
            return token_ended ? Status::refused("a start went on an ended token") : Status::ok();
        });
        mgr->set_login_gate([this](const SessionConfig& cfg, std::string&) {
            const bool may = book.may_start(cfg.account, mgr->owes_go_on(cfg.session_id), [this] {
                ++looks;
                return token_ended;
            });
            return may ? DriverSessionManager::StartAnswer::Ready : DriverSessionManager::StartAnswer::Waits;
        });
        mgr->set_login_changing([this](const std::string& account) { return book.waits(account); });
        mgr->set_login_refused([this](const std::string& account) { return book.refused(account, now); });
        for (const char* id : kIds) {
            SessionConfig cfg;
            cfg.session_id = id;
            cfg.ai_name = std::string("ai-") + id;
            cfg.harness = Harness::Claude;
            cfg.account = kAccount;
            cfg.binary = "/opt/fixture/claude";
            cfg.project_dir = "/srv/project";
            cfg.include_project_tools = false;
            if (!mgr->create_or_update_session(cfg).is_ok()) throw std::runtime_error("no session");
        }
    }
    const SessionSnapshot& snap(const std::string& id) const { return *mgr->session(id); }
    std::int64_t pid(const std::string& id) const { return mgr->driver_pid(id); }
    // The drivers of restarts whose starts waited speak too.
    void started() {
        for (const char* id : kIds) {
            if (snap(id).stopped_by_person) speaks(id);
        }
    }
    // A restart's fresh driver is seen alive (else it is ended after 45 s: AppRestart.tla's).
    void speaks(const std::string& id) {
        if (snap(id).driver_alive) say(id, {});
    }
    // A driver's first line is its session's, with a version the guards accept, as the CLI's is.
    void say(const std::string& id, std::vector<std::string> lines) {
        if (spoke.insert(pid(id)).second) {
            host.say(pid(id), R"({"type":"system","subtype":"init","claude_code_version":")" +
                                  std::string(kGuardHookMinClaudeVersion) + R"(","session_id":"v"})");
        }
        for (auto& l : lines) host.say(pid(id), std::move(l));
        (void)mgr->poll_session(id, 0, now);
    }
};

std::string shown(const World& w, const std::string& id) {
    const SessionSnapshot& s = w.snap(id);
    const char* open = s.open_turn == 0 ? "none" : s.open_turn_is_wake ? "g" : s.open_turn_is_peer ? "m" : "p";
    std::string q;
    // The person's older prompt is "p", any later one "q": told apart by the number each was given.
    int oldest = 0;
    const auto number = [](const std::string& text) { return std::atoi(text.c_str() + std::string("prompt ").size()); };
    for (const auto& p : s.queue) {
        if (!p.is_peer && (oldest == 0 || number(p.text) < oldest)) oldest = number(p.text);
    }
    for (const auto& p : s.queue)
        q += (q.empty() ? "" : ", ") + std::string(p.is_peer ? "\"m\"" : number(p.text) == oldest ? "\"p\"" : "\"q\"");
    return std::string("[open |-> \"") + open + "\", q |-> <<" + q + ">>, alive |-> " + walk::boolean(s.driver_alive) + ", stopped |-> " +
           walk::boolean(s.stopped_by_person || s.await_person) + ", waits |-> " + walk::boolean(w.mgr->start_waits(id)) + "]";
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    walk::Random random(args.seed);
    std::vector<std::string> records;
    int prompts = 0;
    try {
        auto w = std::make_unique<World>();
        const auto emit = [&](const std::string& op, const std::string& more = {}) {
            records.push_back("[op |-> \"" + op + "\", s1 |-> " + shown(*w, "s1") + ", s2 |-> " + shown(*w, "s2") +
                              ", w |-> " + walk::boolean(w->book.waits(kAccount)) + ", o |-> " +
                              walk::boolean(w->book.owes_refusal(kAccount)) + ", b |-> " +
                              walk::boolean(w->book.owes_start(kAccount)) + ", tok |-> \"" +
                              (w->token_ended ? "ended" : "live") + "\"" + more + "]");
        };
        const auto lost = [&] {
            w = std::make_unique<World>();
            emit("reset");
        };
        emit("init");
        while (static_cast<int>(records.size()) <= args.steps) {
            const std::string s = kIds[random.below(2)];
            const std::string on = ", s |-> \"" + s + "\"";
            const SessionSnapshot& snap = w->snap(s);
            switch (random.below(10)) {
                case 0:
                case 1:
                case 2: {
                    if (snap.queue.size() >= 3) break;
                    const bool peer = random.below(2) == 0;
                    const Status ps = w->mgr->submit_prompt(s, peer ? "mail" : "prompt " + std::to_string(++prompts), nullptr, peer, w->now);
                    if (!ps.is_ok()) throw std::runtime_error("a prompt was refused: " + ps.message());
                    emit(peer ? "mail" : "person", on);
                    break;
                }
                case 3: {
                    if (snap.open_turn == 0) break;
                    w->say(s, {R"({"type":"assistant","error":"authentication_failed","message":{"role":"assistant","content":[{"type":"text","text":"Please run /login"}]},"session_id":"v"})",
                               R"({"type":"result","subtype":"success","is_error":true,"result":"Please run /login","session_id":"v"})"});
                    if (w->snap(s).sign_in_held) {
                        lost();  // refused again and again: the login's end
                    } else {
                        emit("refused", on);
                    }
                    break;
                }
                case 4:
                case 5: {
                    if (snap.open_turn == 0) break;
                    const bool faulty = args.faulty == "forget-queue" && snap.queue.size() > 1;
                    w->say(s, {R"({"type":"assistant","message":{"role":"assistant","content":[{"type":"text","text":"done"}],"usage":{"input_tokens":1,"output_tokens":3}},"session_id":"v"})",
                               R"({"type":"result","subtype":"success","is_error":false,"result":"done","session_id":"v","usage":{"input_tokens":1,"output_tokens":3}})"});
                    if (faulty) (void)w->mgr->stop_and_clear_queue(s);
                    emit("done", on);
                    break;
                }
                case 6: {
                    // The timed check: only a session with a go-on owed and nothing waiting shows a step.
                    const std::string before = shown(*w, s) + walk::boolean(w->book.waits(kAccount));
                    w->now += 6000;
                    const std::size_t looks = w->looks;
                    for (int i = 0; i < 5; ++i) (void)w->mgr->poll_session(s, 0, w->now);
                    // However often it is polled, a session that cannot go on does not read the vault each time (a turn that opens looks twice).
                    if (w->looks > looks + 2) throw std::runtime_error("the stored token was read at every poll");
                    if (shown(*w, s) + walk::boolean(w->book.waits(kAccount)) != before) emit("go-on", on);
                    break;
                }
                case 7: {
                    if (snap.open_turn != 0 || random.below(3) != 0) break;
                    std::string answer;
                    if (!w->mgr->restart_driver(s, w->now, &answer).is_ok()) throw std::runtime_error("no restart");
                    w->speaks(s);
                    emit("restart", on);
                    break;
                }
                case 8: {
                    if (random.below(4) == 0 && !w->token_ended) {
                        w->token_ended = true;
                        emit("ends");
                        break;
                    }
                    if (w->book.view(kAccount, w->now).running) break;
                    w->now += random.below(2) * ClaudeRenewals::kLookMs;
                    std::vector<ClaudeRenewals::Use> uses;
                    for (const auto& u : w->mgr->claude_login_uses()) if (u.alive) uses.push_back({u.account, u.busy});
                    if (w->book.due(uses, w->now).empty()) break;
                    emit("look");
                    break;
                }
                case 9: {
                    if (!w->book.view(kAccount, w->now).running) break;
                    static constexpr RenewalOutcome kEnds[] = {RenewalOutcome::renewed, RenewalOutcome::renewed,
                                                               RenewalOutcome::not_due, RenewalOutcome::deferred,
                                                               RenewalOutcome::no_settings, RenewalOutcome::revoked};
                    RenewalOutcome outcome = kEnds[random.below(6)];
                    if (outcome == RenewalOutcome::not_due && w->token_ended) outcome = RenewalOutcome::deferred;
                    if (outcome == RenewalOutcome::renewed) w->token_ended = false;
                    const auto end = w->book.ended(kAccount, outcome, w->now);
                    const std::string words = ", w1 |-> " + walk::boolean(w->book.waits(kAccount)) + ", o1 |-> " +
                                              walk::boolean(w->book.owes_refusal(kAccount)) + ", b1 |-> " +
                                              walk::boolean(w->book.owes_start(kAccount));
                    switch (end.then) {
                        case ClaudeRenewals::Then::nothing: throw std::runtime_error("a run's end told nothing");
                        case ClaudeRenewals::Then::sign_in: lost(); break;
                        case ClaudeRenewals::Then::go_on:
                            (void)w->mgr->login_answered(kAccount, w->now);
                            w->started();
                            emit("free", words);
                            break;
                        case ClaudeRenewals::Then::release: {
                            const bool renewed = outcome == RenewalOutcome::renewed;
                            (void)w->mgr->login_renewed(kAccount, renewed, w->now);
                            w->started();
                            emit(renewed ? "renewed" : "live");
                            break;
                        }
                    }
                    break;
                }
            }
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "claude_login_wait_walk: after %zu records: %s\n", records.size(), e.what());
        return 1;
    }
    return walk::write(args.out, "ClaudeLoginWaitTraceData", records) ? 0 : 1;
}
