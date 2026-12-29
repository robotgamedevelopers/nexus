// A cut just before an immediate write, during model selection, or after
// accepting a deferred write. Capture the store at the process boundary,
// before any live recovery or destruction can replace the checkpoint.
#include "deferred_person_host.h"
#include "muse_answers.h"
#include "sessions.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>

namespace {
using namespace nexus::app::drivers;
namespace st = nexus::app::store;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "deferred walk line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

std::string entry(const SessionSnapshot::QueuedPrompt& p) {
    std::string text = "other";
    if (!p.is_peer && !p.timer_only && !p.give && !p.bus_shown) {
        if (!p.is_wake && (p.text == "original" || p.text == "later")) text = p.text;
        if (p.is_wake && p.text == "The session was interrupted. Please continue") text = "wake";
    }
    return "[text |-> \"" + text + "\", shown |-> " + (p.shown ? "TRUE" : "FALSE") + "]";
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 4 || argc > 5) return 2;
    const int seed = std::atoi(argv[1]);
    const std::string fault = argc == 5 ? argv[4] : "";
    if (seed < 1 || seed > 3 || std::string_view(argv[2]) != "1") return 2;
    constexpr auto server = "srv1";  // the server identity is part of each durable session key
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "walk", {}, store).is_ok());
    std::string warmup, model;
    unsigned writes = 0;
    test::DeferredHost host;
    host.set_reply_handler([&](std::string_view line) {
        JsonValue v;
        CHECK(parse_json(line, v).is_ok());
        if (v.get_str("method") == "turn/start") {
            if (v.get("params")->get_str("displayText") == "warmup") warmup = v.get("id")->dump();
            else ++writes;
        }
        if (v.get_str("method") == "session/setModel") {
            model = v.get("id")->dump();
            return std::vector<std::string>{};
        }
        return muse_answers::at_start(line, "root", "model-a");
    });
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, server, "/srv", mgr).is_ok());
    mgr->set_admin_authority([](const std::string&) { return true; });
    mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&,
                             std::vector<std::string>& argv_out, std::vector<int>&) {
        argv_out.insert(argv_out.begin(), {"/test/wall-exec", "--"});
        return Status::ok();
    });
    SessionConfig cfg;
    cfg.session_id = "s";
    cfg.ai_name = "ada";
    cfg.harness = Harness::Muse;
    cfg.binary = "/bin/driver";
    cfg.model = "model-a";
    const auto home = std::filesystem::current_path() / "muse-home";
    std::filesystem::create_directories(home / "work");
    cfg.account_home = home.string();
    cfg.project_dir = (home / "work").string();
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    std::uint64_t now = 1765000000000ULL;
    auto submit = [&](const char* text) { CHECK(mgr->submit_prompt("s", text, nullptr, false, now += 10).is_ok()); };
    auto poll = [&] { return mgr->poll_session("s", 0, now += 10); };
    submit("warmup");
    for (int i = 0; i < muse_answers::kStartPolls; ++i) CHECK(poll().is_ok());
    CHECK(!warmup.empty());
    host.enqueue_stdout_all(muse_answers::result(warmup, R"({"turnId":"t1"})"));
    CHECK(poll().is_ok());
    submit("original");
    submit("later");
    if (seed != 1) {
        cfg = mgr->session("s")->config;
        cfg.model = "model-b";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }

    std::vector<std::string> rows;
    bool perturbed = false;
    auto record = [&](std::string_view op, st::Store& source) {
        const auto rec = whole_session_record(source, "s");
        SessionSnapshot s;
        CHECK(rec && decode_session_record(st::ByteSpan(rec->value), s).is_ok());
        unsigned shown = 0, warnings = 0;
        using Kind = SessionSnapshot::TranscriptItem::Kind;
        for (const auto& t : s.transcript) {
            if (t.kind == Kind::UserPrompt && t.text == "original") {
                CHECK(t.turn == 2 && !t.peer);
                ++shown;
            }
            if (t.kind == Kind::Notice && t.text.find("could not confirm delivery") != std::string::npos) {
                CHECK(t.turn == 2);
                ++warnings;
            }
        }
        // Perturb only one observation. The same driver and recovery ran.
        if (!perturbed && op == "intent" && fault == "--faulty-missingintent") {
            s.deferred_write_turn = 0;
            perturbed = true;
        } else if (!perturbed && op == "cold" && fault == "--faulty-lostprompt" && !s.queue.empty()) {
            s.queue.pop_front();
            perturbed = true;
        } else if (!perturbed && op == "cold" && fault == "--faulty-nowarning") {
            warnings = 0;
            perturbed = true;
        }
        std::ostringstream row;
        row << "[op |-> \"" << op << "\", turn |-> " << s.open_turn << ", intent |-> " << s.deferred_write_turn
            << ", shown |-> " << shown << ", warnings |-> " << warnings << ", bytes |-> " << host.bytes
            << ", writes |-> " << writes << ", marker |-> <<";
        if (s.deferred_person_prompt) row << entry(*s.deferred_person_prompt);
        row << ">>, queue |-> <<";
        bool first = true;
        for (const auto& q : s.queue) {
            if (!first) row << ", ";
            row << entry(q);
            first = false;
        }
        rows.push_back(row.str() + ">>]");
    };

    std::optional<st::MemFs> cut;
    host.cut_before = seed == 1;
    host.before_prompt = [&] {
        CHECK(!cut);
        record("intent", *store);
        if (host.cut_before) cut.emplace(mem);
    };
    host.enqueue_stdout_all(R"({"method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
    (void)poll();  // the immediate cut simulates a closed transport after the snapshot
    if (seed != 1) {
        CHECK(!model.empty());
        record("hold", *store);
        if (seed == 3) {
            host.enqueue_stdout_all(muse_answers::result(model, "{}"));
            CHECK(poll().is_ok());
            record("write", *store);
        }
        cut.emplace(mem);
    }
    CHECK(cut);
    for (int i = 0; i < 2; ++i) {
        cut->clean_reboot();
        std::unique_ptr<st::Store> disk;
        CHECK(st::Store::open(*cut, "walk", {}, disk).is_ok());
        MockProcessHost fresh;
        std::unique_ptr<DriverSessionManager> cold;
        CHECK(DriverSessionManager::open(*disk, fresh, server, "/srv", cold, {}, now).is_ok());
        record("cold", *disk);
        cut->kill();
    }
    if (!fault.empty() && !perturbed) return 2;
    std::ofstream out(argv[3]);
    out << "---------------- MODULE AppDeferredPersonTraceData ----------------\nScenario == " << seed << "\nTrace == <<\n";
    for (std::size_t i = 0; i < rows.size(); ++i) out << (i ? ",\n" : "") << rows[i];
    out << "\n>>\n===================================================================\n";
    out.close();
    CHECK(out.good());
    std::printf("records %zu\n", rows.size());
}
