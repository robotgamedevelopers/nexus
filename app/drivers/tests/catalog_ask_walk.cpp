// A seeded walk over the real session manager's question for Codex's models (app/drivers/model_catalog.cpp), whose trace
// TLC checks against models/AppCatalogAsk.tla (models/AppCatalogAskTrace.tla):
//
//   app_drivers_catalog_ask_walk <seed> <steps> <out.tla> [--faulty-late]
//
// The walk plays Codex: each driver has a list of three pages of its own, one model a page, which may go round; it
// answers with the page or an error, may say an answer twice, and may go away at any moment. After every step it
// records the questions asked, whether one waits, and the catalog kept. A pure function of its arguments. --faulty-late
// gives an answer said again the id of the question that is open, so that the code takes it: TLC refuses that trace.
#include "json.h"
#include "sessions.h"
#include "store.h"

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

constexpr int kPages = 3;

void need(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "catalog_ask_walk: %s\n", what);
    std::exit(1);
}

struct Question {
    std::string id;
    int page = 1;
};

struct Said {
    std::string id;
    std::string rest;    // the result or the error
    bool again = false;
};

struct Record {
    std::string op;
    int asks = 0;
    bool waiting = false;
    std::string known;
};

class Walk {
public:
    Walk(std::uint64_t seed, bool faulty) : rng_(seed), faulty_(faulty) {
        host_.set_reply_handler([this](std::string_view line) { return codex(line); });
        need(st::Store::open(mem_, "ask", st::OpenOptions{}, store_).is_ok(), "store");
        need(DriverSessionManager::open(*store_, host_, "walk", "/srv", mgr_).is_ok(), "manager");
        mgr_->set_admin_authority([](const std::string&) { return true; });
        SessionConfig cfg;
        cfg.session_id = "7";
        cfg.ai_name = "beta";
        cfg.harness = Harness::Codex;
        cfg.account = "main";
        cfg.binary = "/bin/codex";
        cfg.project_dir = cfg.account_home = "/srv/beta";
        cfg.include_project_tools = false;
        need(mgr_->create_or_update_session(cfg).is_ok(), "session");
    }

    void step() {
        for (;;) {
            const auto pick = rng_() % 16;
            if (!up_) return start();
            if (pick < 6 && question_) return answer(true);
            if (pick == 6 && question_ && rng_() % 3 == 0) return answer(false);
            if (pick == 7 && last_) return again();
            if (pick >= 8 && pick < 15 && !wire_.empty()) return read();
            if (pick == 15 && (rng_() % 6 == 0 || (!question_ && wire_.empty()))) return die();
        }
    }
    const std::vector<Record>& records() const { return records_; }
    int learned() const { return learned_; }

private:
    std::vector<std::string> codex(std::string_view line) {
        JsonValue q;
        need(parse_json(line, q).is_ok(), "nexus wrote no JSON");
        const std::string method = q.get_str("method").value_or("");
        const std::string id = q.get("id") ? q.get("id")->dump() : "";
        if (method == "initialize") return {"{\"id\":" + id + ",\"result\":{}}"};
        if (method == "account/read")
            return {"{\"id\":" + id + ",\"result\":{\"account\":{\"type\":\"chatgpt\",\"planType\":\"plus\"}}}"};
        if (method == "thread/start" || method == "thread/resume") {
            return {"{\"id\":" + id + ",\"result\":{\"thread\":{\"id\":\"t\"}}}"};
        }
        if (method == "model/list") {
            need(!question_, "two questions at once");
            const std::string cursor = q.get("params") ? q.get("params")->get_str("cursor").value_or("") : "";
            question_ = Question{id, cursor.empty() ? 1 : std::atoi(cursor.c_str() + 1)};
            ++asks_;
        }
        return {};
    }
    void poll() { need(mgr_->poll_session("7", 0, ++now_).is_ok(), "poll"); }
    void start() {
        ++gen_;
        round_ = rng_() % 4 == 0;
        need(mgr_->start_driver("7").is_ok(), "start");
        for (int i = 0; i < 4; ++i) poll();
        up_ = true;
        record(round_ ? "start round" : "start");
    }
    void answer(bool ok) {
        Said a{question_->id, R"("error":{"code":-32603,"message":"not now"})", false};
        if (ok) {
            const int page = question_->page;
            const int next = page < kPages ? page + 1 : round_ ? 2 : 0;
            a.rest = "\"result\":{\"data\":[{\"id\":\"m" + std::to_string(gen_) + "-" + std::to_string(page) +
                     "\"}],\"nextCursor\":" + (next ? "\"p" + std::to_string(next) + "\"" : "null") + "}";
        }
        question_.reset();
        last_ = a;
        wire_.push_back(std::move(a));
        record(ok ? "page" : "error");
    }
    void again() {
        wire_.push_back(*last_);
        wire_.back().again = true;
        last_.reset();
        record("again");
    }
    void read() {
        const Said a = wire_.front();
        wire_.pop_front();
        const std::string id = faulty_ && a.again && question_ ? question_->id : a.id;
        host_.enqueue_stdout_all("{\"id\":" + id + "," + a.rest + "}");
        poll();
        record("read");
    }
    void die() {
        need(mgr_->handle_driver_crash("7", "the walk ended it").is_ok(), "crash");
        question_.reset();
        last_.reset();
        wire_.clear();
        up_ = false;
        record("die");
    }
    // The catalog kept, as the model writes one: <<driver, page>> for each model, in its order.
    void record(std::string op) {
        std::string known;
        if (const HarnessCatalog* c = mgr_->catalog(Harness::Codex, "main")) {
            for (const auto& m : c->models) {
                const auto dash = m.id.find('-');
                need(m.id.size() > 2 && m.id[0] == 'm' && dash != std::string::npos, "a model nobody named");
                known += (known.empty() ? "" : ", ") + ("<<" + m.id.substr(1, dash - 1) + ", " + m.id.substr(dash + 1) + ">>");
            }
        }
        learned_ += !records_.empty() && known != records_.back().known;
        records_.push_back({std::move(op), asks_, question_.has_value(), std::move(known)});
    }

    std::mt19937_64 rng_;
    bool faulty_;
    st::MemFs mem_;
    std::unique_ptr<st::Store> store_;
    MockProcessHost host_;
    std::unique_ptr<DriverSessionManager> mgr_;
    std::uint64_t now_ = 1000;
    bool up_ = false;
    bool round_ = false;
    int gen_ = 0;
    int asks_ = 0;
    int learned_ = 0;
    std::optional<Question> question_;
    std::optional<Said> last_;
    std::deque<Said> wire_;
    std::vector<Record> records_;
};

} // namespace

int main(int argc, char** argv) {
    const bool faulty = argc == 5 && std::string_view(argv[4]) == "--faulty-late";
    if (argc != 4 && !faulty) {
        std::fprintf(stderr, "usage: app_drivers_catalog_ask_walk <seed> <steps> <out.tla> [--faulty-late]\n");
        return 2;
    }
    Walk walk(std::strtoull(argv[1], nullptr, 10), faulty);
    const long steps = std::strtol(argv[2], nullptr, 10);
    for (long i = 0; i < steps; ++i) walk.step();
    std::ofstream f(argv[3]);
    f << "---- MODULE AppCatalogAskTraceData ----\n\\* Written by app/drivers/tests/catalog_ask_walk.cpp.\nTrace == <<\n";
    const auto& recs = walk.records();
    for (std::size_t i = 0; i < recs.size(); ++i) {
        const Record& r = recs[i];
        f << "  [op |-> \"" << r.op << "\", asks |-> " << r.asks << ", waiting |-> " << (r.waiting ? "TRUE" : "FALSE")
          << ", known |-> <<" << r.known << ">>]" << (i + 1 < recs.size() ? ",\n" : "\n");
    }
    f << ">>\n====\n";
    f.close();
    if (!f) return 1;
    std::printf("records %zu, %d catalogs learned\n", recs.size(), walk.learned());
    if (!faulty) need(walk.learned() > 1, "a walk that learns no two catalogs checks too little");
    return 0;
}
