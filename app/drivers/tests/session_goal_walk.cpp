// A seeded walk over the real session manager and Codex adapter (app/drivers/session_goal.cpp, adapters.cpp
// CodexGoalTracker), whose trace TLC checks against models/AppSessionGoal.tla (models/AppSessionGoalTrace.tla):
//
//   app_drivers_session_goal_walk <seed> <steps> <out.tla> [--faulty-late]
//
// The walk plays Codex: the thread's goal, its notifications, and the two moments of its answer to the question a
// driver asks when it attaches. After every step it records the goal the session shows and the one its stored record
// holds. A pure function of its arguments. --faulty-late gives an overtaken answer the id of a question asked now, so
// that the code takes it: TLC must refuse that trace.
#include "store.h"
#include "json.h"
#include "sessions.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

namespace {

void need(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "session_goal_walk: %s\n", what);
    std::exit(1);
}

struct Line {
    bool notice = false;
    std::string v;
    std::string id;
};

struct Record {
    std::string op, v, shown, stored;
    bool asked = false;
};

class Walk {
public:
    Walk(std::uint64_t seed, bool faulty) : rng_(seed), faulty_(faulty) {
        host_.set_reply_handler([this](std::string_view line) { return codex(line); });
        need(st::Store::open(mem_, "goal", st::OpenOptions{}, store_).is_ok(), "store");
        open();
        SessionConfig cfg;
        cfg.session_id = "7";
        cfg.ai_name = "beta";
        cfg.harness = Harness::Codex;
        cfg.binary = "/bin/codex";
        cfg.project_dir = cfg.account_home = "/srv/beta";
        cfg.include_project_tools = false;
        need(mgr_->create_or_update_session(cfg).is_ok(), "session");
    }

    void step() {
        for (;;) {
            const auto pick = rng_() % 12;
            if (pick <= 1 && !up_) return attach();
            if (pick >= 2 && pick <= 3 && up_) return change();
            if (pick == 4 && up_ && !question_.empty()) return look();
            if (pick == 5 && up_ && answer_) return answer();
            if (pick >= 6 && pick <= 9 && up_ && !wire_.empty()) return read();
            if (pick == 10 && up_ && rng_() % 5 == 0) return die();
            if (pick == 11 && opened_ && rng_() % 8 == 0) return clear();
            if (pick == 11 && !up_) return reopen();
        }
    }
    const std::vector<Record>& records() const { return records_; }

private:
    void open() {
        need(DriverSessionManager::open(*store_, host_, "walk", "/srv", mgr_).is_ok(), "manager");
        mgr_->set_admin_authority([](const std::string&) { return true; });
    }
    std::vector<std::string> codex(std::string_view line) {
        JsonValue q;
        need(parse_json(line, q).is_ok(), "nexus wrote no JSON");
        const std::string method = q.get_str("method").value_or("");
        const std::string id = q.get("id") ? q.get("id")->dump() : "";
        if (method == "initialize") return {"{\"id\":" + id + ",\"result\":{}}"};
        // It reads its account before its thread (sign_in.cpp): a signed-in one.
        if (method == "account/read")
            return {"{\"id\":" + id + R"(,"result":{"account":{"type":"chatgpt","email":"person@example.com","planType":"plus"}}})"};
        if (method == "thread/start") thread_ = "t" + std::to_string(++threads_);
        if (method == "thread/start" || method == "thread/resume") {
            return {"{\"id\":" + id + ",\"result\":{\"thread\":{\"id\":\"" + thread_ + "\"}}}"};
        }
        if (method == "thread/goal/get") {
            need(q.get("params") && q.get("params")->get_str("threadId") == thread_, "the question names another thread");
            question_ = id;
        }
        return {};
    }
    void poll() { need(mgr_->poll_session("7", 0, ++now_).is_ok(), "poll"); }
    void driver_gone() {
        question_.clear();
        answer_.reset();
        wire_.clear();
        notices_read_ = 0;
        up_ = false;
    }
    void attach() {
        need(mgr_->start_driver("7").is_ok(), "start");
        opened_ = true;
        for (int i = 0; i < 4; ++i) poll();
        need(!question_.empty(), "a driver that attaches asks for the thread's goal");
        up_ = true;
        record("attach");
    }
    void change() {
        static const char* const kGoals[] = {"", "g1", "g2"};
        std::string v = held_;
        while (v == held_) v = kGoals[rng_() % 3];
        held_ = v;
        wire_.push_back({true, v, {}});
        record("change", v);
    }
    void look() {
        answer_ = Line{false, held_, question_};
        question_.clear();
        record("look");
    }
    void answer() {
        wire_.push_back(*answer_);
        answer_.reset();
        record("answer");
    }
    std::string goal_json(const std::string& objective, const char* status) const {
        return "{\"threadId\":\"" + thread_ + "\",\"objective\":\"" + objective + "\",\"status\":\"" + status + "\"}";
    }
    void read() {
        const Line m = wire_.front();
        wire_.pop_front();
        std::string line;
        if (!m.notice) {
            const std::string id = faulty_ ? "\"goal-get-" + std::to_string(notices_read_) + "\"" : m.id;
            line = "{\"id\":" + id + ",\"result\":{\"goal\":" + (m.v.empty() ? "null" : goal_json(m.v, "active")) + "}}";
        } else {
            ++notices_read_;
            // That there is no goal is told as cleared, or as one that no longer runs.
            const std::string head = "{\"method\":\"thread/goal/";
            const std::string params = "\",\"params\":{\"threadId\":\"" + thread_ + "\"";
            if (m.v.empty() && rng_() % 2 == 0) line = head + "cleared" + params + "}}";
            else line = head + "updated" + params + ",\"goal\":" + (m.v.empty() ? goal_json("met", "complete") : goal_json(m.v, "active")) + "}}";
        }
        host_.enqueue_stdout_all(line);
        poll();
        record("read");
    }
    void die() {
        need(mgr_->handle_driver_crash("7", "the walk ended it").is_ok(), "crash");
        driver_gone();
        record("die");
    }
    void clear() {
        need(mgr_->clear_session_context("7").is_ok(), "clear");
        driver_gone();
        held_.clear();
        opened_ = false;
        record("clear");
    }
    void reopen() {
        mgr_.reset();
        open();
        record("reopen");
    }
    void record(std::string op, std::string v = {}) {
        Record r{std::move(op), std::move(v), mgr_->session("7")->goal, {}, !question_.empty()};
        const auto rec = store_->get(std::string(DriverSessionManager::kSessionKind), "7");
        need(rec.has_value(), "no stored session");
        JsonValue doc;
        need(parse_json(std::string(rec->value.begin(), rec->value.end()), doc).is_ok(), "stored session unreadable");
        r.stored = doc.get_str("goal").value_or("");
        records_.push_back(std::move(r));
    }

    std::mt19937_64 rng_;
    bool faulty_;
    st::MemFs mem_;
    std::unique_ptr<st::Store> store_;
    MockProcessHost host_;
    std::unique_ptr<DriverSessionManager> mgr_;
    std::uint64_t now_ = 1000;
    bool up_ = false;
    bool opened_ = false;   // the conversation has had a driver
    int threads_ = 0;
    std::string thread_, held_, question_;
    std::optional<Line> answer_;
    std::deque<Line> wire_;
    std::uint64_t notices_read_ = 0;
    std::vector<Record> records_;
};

} // namespace

int main(int argc, char** argv) {
    const bool faulty = argc == 5 && std::string_view(argv[4]) == "--faulty-late";
    if (argc != 4 && !faulty) {
        std::fprintf(stderr, "usage: app_drivers_session_goal_walk <seed> <steps> <out.tla> [--faulty-late]\n");
        return 2;
    }
    Walk walk(std::strtoull(argv[1], nullptr, 10), faulty);
    const long steps = std::strtol(argv[2], nullptr, 10);
    for (long i = 0; i < steps; ++i) walk.step();
    std::ofstream f(argv[3]);
    f << "---- MODULE AppSessionGoalTraceData ----\n\\* Written by app/drivers/tests/session_goal_walk.cpp.\nTrace == <<\n";
    const auto& recs = walk.records();
    for (std::size_t i = 0; i < recs.size(); ++i) {
        const Record& r = recs[i];
        f << "  [op |-> \"" << r.op << "\", v |-> \"" << r.v << "\", shown |-> \"" << r.shown << "\", stored |-> \""
          << r.stored << "\", asked |-> " << (r.asked ? "TRUE" : "FALSE") << "]" << (i + 1 < recs.size() ? ",\n" : "\n");
    }
    f << ">>\n====\n";
    f.close();
    if (!f) return 1;
    std::printf("records %zu\n", recs.size());
    return 0;
}
