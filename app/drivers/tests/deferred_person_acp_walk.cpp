// Scenario 4 of AppDeferredPersonTrace: a Grok prompt held for a session/set_config_option answer that never
// comes, with a second prompt queued behind it, then two cold opens. Capture the store at the process boundary,
// before any live recovery or destruction can replace the checkpoint.
#include "sessions.h"
#include "json.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace nexus::app::drivers;
namespace st = nexus::app::store;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "acp deferred walk line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

std::string entry(const SessionSnapshot::QueuedPrompt& p) {
    std::string text = "other";
    if (!p.is_peer && !p.timer_only && !p.give && !p.bus_shown) {
        if (!p.is_wake && (p.text == "original" || p.text == "later")) text = p.text;
        if (p.is_wake && p.text == "The session was interrupted. Please continue") text = "wake";
    }
    return "[text |-> \"" + text + "\", shown |-> " + (p.shown ? "TRUE" : "FALSE") + "]";
}

// The configOptions a Grok session lists, v1's shape (take_queue_test.cpp): the model told below is listed.
const char* kConfigOptions =
    R"([{"category":"model","currentValue":"grok-4.7","id":"model","name":"Model","options")"
    R"(:[{"name":"Grok 4.7","value":"grok-4.7"},{"name":"Grok 4.7 Fast","value":"grok-4.7-build-fast"}])"
    R"(,"type":"select"},{"category":"thought_level","currentValue":"high","id":"reasoning_effort")"
    R"(,"name":"Reasoning Effort","options":[{"name":"Low","value":"low"},{"name":"Medium","value":"medium"})"
    R"(,{"name":"High","value":"high"}],"type":"select"}])";
}  // namespace

int main(int argc, char** argv) {
    if (argc != 4 || std::atoi(argv[1]) != 4 || std::string_view(argv[2]) != "1") return 2;
    constexpr auto server = "srv1";
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "walk", {}, store).is_ok());
    std::vector<std::string> lines;
    std::size_t original_bytes = 0;
    unsigned original_writes = 0;
    MockProcessHost host;
    host.set_reply_handler([&](std::string_view line) {
        lines.emplace_back(line);
        JsonValue v;
        if (!parse_json(line, v).is_ok() || !v.get_u64("id")) return std::vector<std::string>{};
        const std::string id = std::to_string(*v.get_u64("id"));
        const auto method = v.get_str("method").value_or("");
        if (method == "initialize") return std::vector<std::string>{R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{}})"};
        if (method == "session/new" || method == "session/load")
            return std::vector<std::string>{R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{"sessionId":"s-1","configOptions":)" +
                                            kConfigOptions + R"(}})"};
        if (method == "_x.ai/billing")
            return std::vector<std::string>{R"({"jsonrpc":"2.0","id":)" + id +
                                            R"(,"result":{"subscription_tier":"SuperGrok Heavy"}})"};
        if (method == "session/prompt" && line.find("original") != std::string_view::npos) {
            ++original_writes;
            original_bytes += line.size();
        }
        // The setting's answer never comes: the prompt waits.
        return std::vector<std::string>{};
    });
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, server, "/srv", mgr).is_ok());
    mgr->set_admin_authority([](const std::string&) { return true; });
    mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv_out,
                             std::vector<int>&) {
        argv_out.insert(argv_out.begin(), {"/test/wall-exec", "--"});
        return Status::ok();
    });
    SessionConfig cfg;
    cfg.session_id = "s";
    cfg.ai_name = "ada";
    cfg.harness = Harness::Grok;
    cfg.binary = "/bin/driver";
    const auto home = std::filesystem::current_path() / "acp-home";
    std::filesystem::create_directories(home);
    cfg.account_home = home.string();
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    std::uint64_t now = 1765000000000ULL;
    auto submit = [&](const char* text) { CHECK(mgr->submit_prompt("s", text, nullptr, false, now += 10).is_ok()); };
    auto poll = [&] { CHECK(mgr->poll_session("s", 0, now += 10).is_ok()); };

    // A warmup turn first, so the held turn is turn 2, as the trace expects.
    submit("warmup");
    for (int i = 0; i < 12 && mgr->session("s")->open_turn == 0; ++i) poll();
    CHECK(mgr->session("s")->open_turn == 1);
    std::uint64_t warmup_prompt = 0;
    for (const auto& l : lines) {
        JsonValue d;
        if (!parse_json(l, d).is_ok()) continue;
        if (d.get_str("method").value_or("") == "session/prompt" && d.get_u64("id")) warmup_prompt = *d.get_u64("id");
    }
    CHECK(warmup_prompt != 0);
    host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + std::to_string(warmup_prompt) +
                            R"(,"result":{"stopReason":"end_turn"}})");
    for (int i = 0; i < 12 && mgr->session("s")->open_turn != 0; ++i) poll();
    CHECK(mgr->session("s")->open_turn == 0);

    // The setting waits: "original" is held, "later" queues behind it.
    CHECK(mgr->set_model_or_effort("s", true, "grok-4.7-build-fast").is_ok());
    submit("original");
    for (int i = 0; i < 12 && mgr->session("s")->open_turn == 0; ++i) poll();
    CHECK(mgr->session("s")->open_turn == 2);
    CHECK(mgr->session("s")->deferred_write_turn == 0);
    submit("later");
    CHECK(mgr->session("s")->queue.size() == 1);

    std::vector<std::string> rows;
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
        char row[4096];
        std::snprintf(row, sizeof(row),
                      "[op |-> \"%.*s\", turn |-> %llu, intent |-> %llu, shown |-> %u, warnings |-> %u, bytes |-> %zu, "
                      "writes |-> %u, marker |-> <<",
                      (int)op.size(), op.data(), (unsigned long long)s.open_turn,
                      (unsigned long long)s.deferred_write_turn, shown, warnings, original_bytes, original_writes);
        std::string out = row;
        if (s.deferred_person_prompt) out += entry(*s.deferred_person_prompt);
        out += ">>, queue |-> <<";
        bool first = true;
        for (const auto& q : s.queue) {
            if (!first) out += ", ";
            out += entry(q);
            first = false;
        }
        rows.push_back(out + ">>]");
    };
    record("hold", *store);
    std::optional<st::MemFs> cut;
    cut.emplace(mem);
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
    std::ofstream out(argv[3]);
    out << "---------------- MODULE AppDeferredPersonTraceData ----------------\nScenario == 4\nTrace == <<\n";
    for (std::size_t i = 0; i < rows.size(); ++i) out << (i ? ",\n" : "") << rows[i];
    out << "\n>>\n===================================================================\n";
    out.close();
    CHECK(out.good());
    std::printf("records %zu\n", rows.size());
    return 0;
}
