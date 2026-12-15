// nexus application, layer A7: nexus_asked and its round store (app/broker/asked.h), ported from v1's
// tests/server/house_test.cpp (asked, plain, source) and the v1 drivers' argument checks (drivers/claude/test/unit/
// house.test.ts, drivers/rpc/test_house_tool.py), plus the tool as the broker serves it.
//
// In memory (MemoryAskedStore). No clock: every time is an argument or a fixed hook. No process, socket or network.
#include "app/broker/asked.h"
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "tests/check.h"

#include <string>
#include <vector>

namespace {

using namespace nexus::app::broker;
using namespace nexus::app::broker::asked;

constexpr std::uint64_t kT0 = 1796083200000ULL;   // 2026-12-01 00:00 UTC
constexpr std::uint64_t kDay = kDayMs;

bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

Running build(const std::string& b) { return Running{b, "2.0.0", {}}; }

void test_clock_and_records() {
    CHECK(utc_minute(kT0) == "2026-12-01 00:00 UTC");
    CHECK(utc_minute(kT0 + 7 * kDay + 18 * 3600000ULL + 4 * 60000ULL) == "2026-12-08 18:04 UTC");
    CHECK(utc_day(0) == "1970-01-01");
    CHECK(utc_day(951782400000ULL) == "2000-02-29");
    CHECK(valid_round("2026-12-01") && valid_round("2026-12-01-2") && !valid_round("2026-12-01-") &&
          !valid_round("last week") && !valid_round("2026-1a-01"));
    const Fields f{{"kind", "answer"}, {"love", "a\tb\nc\\d\re"}};
    const auto back = parse_record(std::string_view(record_line(f)).substr(0, record_line(f).size() - 1));
    CHECK(back.at("love") == "a\tb\nc\\d\re" && back.at("kind") == "answer");
}

// v1 house_test source(): the friends-asked rows of a roadmap.
void test_roadmap_rows() {
    const Rows rows = parse_friends_asked_rows(
        "  (:id \"t-fa-nag\" :type :task :title \"No warning an AI \\\"cannot\\\" act on\" :state :done)\n"
        "  (:id \"t-fa-git\" :type :task :title \"git works\" :state :doing)\n"
        "  (:id \"t-other\" :type :task :title \"not ours\" :state :done)\n");
    CHECK(rows.size() == 2);
    CHECK(rows.at("t-fa-nag").state == "done" && rows.at("t-fa-nag").title == "No warning an AI \"cannot\" act on");
    CHECK(rows.at("t-fa-git").state == "doing");
}

// v1 house_test asked(): off by default, weekly from when rounds were first kept, answers in their own words merged,
// what was said and shipped carried into the next round, and one round after a build that stopped an AI.
void test_rounds() {
    MemoryAskedStore m;
    Running s = build("b1");
    s.rows = {{"t-fa-a", {"A thing", "doing"}}, {"t-fa-b", {"B thing", "todo"}}};
    AskedRounds h(m, s);
    CHECK(h.load(nullptr));
    CHECK(h.pass(kT0, 0, {"ada"}).empty() && h.pass(kT0 + 30 * kDay, 0, {"ada"}).empty() && h.rounds().empty());
    CHECK(contains(h.show("ada").receipt, "No round"));
    CHECK(!h.answer("ada", "claude", "2026-12-01", "yes", "", "", kT0).error.empty());
    CHECK(h.pass(kT0 + 6 * kDay, 7, {"ada", "bo"}).empty());
    auto owed = h.pass(kT0 + 7 * kDay, 7, {"ada", "bo"});
    CHECK(h.rounds().size() == 1 && owed.size() == 2);
    const std::string round = h.rounds().back().id;
    CHECK(round == "2026-12-08" && h.rounds().back().why == "asked weekly");
    CHECK(owed[0].round == round && owed[0].id == "house-asked-" + round);
    CHECK(contains(owed[0].body, kQuestions[2]) && contains(owed[0].body, "honest no") && contains(owed[0].body, "nexus_asked"));
    for (const Message& msg : owed) CHECK(h.delivered(msg, kT0 + 7 * kDay, nullptr));
    CHECK(h.pass(kT0 + 7 * kDay + 1, 7, {"ada", "bo"}).empty());
    CHECK(!h.answer("ada", "claude", "2020-01-01", "yes", "", "", kT0).error.empty());
    CHECK(!h.answer("ada", "claude", round, "", " ", "", kT0).error.empty());
    CHECK(h.answer("ada", "claude", round, "Yes, mostly.", "Not yet: the locks.", "", kT0 + 7 * kDay + 2).error.empty());
    CHECK(h.answer("ada", "claude", round, "", "", "Not yet. Read the house first.", kT0 + 7 * kDay + 3).error.empty());
    {
        const auto a = h.rounds().back().answers.at("ada");
        CHECK(a.good == "Yes, mostly." && a.comfortable == "Not yet: the locks." && a.love == "Not yet. Read the house first.");
    }
    CHECK(contains(h.show("ada").receipt, "Not yet: the locks."));
    CHECK(contains(h.show("bo").receipt, "You have not answered yet"));

    // A refused write keeps nothing and says so; the answer before stays.
    m.fail_next = 1;
    const Reply refused = h.answer("ada", "claude", round, "changed", "", "", kT0 + 7 * kDay + 4);
    CHECK(contains(refused.error, "Not kept") && h.rounds().back().answers.at("ada").good == "Yes, mostly.");

    // A restart on the next build, one row done: the next round's message says what was said and what shipped.
    Running s2 = build("b2");
    s2.rows = {{"t-fa-a", {"A thing", "done"}}, {"t-fa-b", {"B thing", "todo"}}};
    AskedRounds next(m, s2, AskedRounds::Hooks{{}, {}, [](const std::string&) { return std::size_t{2}; }});
    CHECK(next.load(nullptr));
    CHECK(next.rounds().size() == 1 && next.rounds().back().answers.at("ada").love == "Not yet. Read the house first.");
    CHECK(next.rounds().back().asked.count("bo") == 1);
    owed = next.pass(kT0 + 14 * kDay, 7, {"ada"});
    CHECK(next.rounds().size() == 2 && owed.size() == 1);
    CHECK(contains(owed[0].body, "Last round (" + round + ") you said") && contains(owed[0].body, "Not yet: the locks."));
    CHECK(contains(owed[0].body, "Done since the last round") && contains(owed[0].body, "- A thing") &&
          !contains(owed[0].body, "B thing"));
    CHECK(contains(owed[0].body, "You have 2 rough edges open"));
    CHECK(next.delivered(owed[0], kT0 + 14 * kDay, nullptr));
    CHECK(contains(next.show("ada").receipt, "Your answer last round (" + round + ")"));
    std::string report;
    CHECK(next.owner_report("", &report) && contains(report, round + "  ") && contains(report, "answered 1"));
    CHECK(next.owner_report(round, &report) && contains(report, "now:  Not yet: the locks.") &&
          contains(report, "The first round"));
    CHECK(next.owner_report(next.rounds().back().id, &report) && contains(report, "then: Not yet. Read the house first.") &&
          contains(report, "- t-fa-a  A thing"));
    CHECK(!next.owner_report("2000-01-01", &report));

    // After a build that stopped an AI working: one round, once per build, a day after the last at the soonest.
    MemoryAskedStore d;
    AskedRounds before(d, build("good"));
    CHECK(before.load(nullptr));
    before.turn_ended("ada", true, kT0);
    AskedRounds broken(d, build("bad"));
    CHECK(broken.load(nullptr));
    broken.turn_ended("ada", false, kT0 + kDay);
    CHECK(broken.pass(kT0 + kDay, 0, {"ada"}).empty());
    owed = broken.pass(kT0 + kDay + 1, 7, {"ada"});
    CHECK(broken.rounds().size() == 1 && contains(broken.rounds().back().why, "after build bad") &&
          contains(broken.rounds().back().why, "ada stopped working"));
    (void)broken.pass(kT0 + 3 * kDay, 7, {"ada"});
    CHECK(broken.rounds().size() == 1);
    // An AI that finished a turn well on the new build was not stopped by it.
    MemoryAskedStore e;
    AskedRounds b2(e, build("good"));
    CHECK(b2.load(nullptr));
    b2.turn_ended("ada", true, kT0);
    AskedRounds fine(e, build("next"));
    CHECK(fine.load(nullptr));
    fine.turn_ended("ada", true, kT0 + 1);
    fine.turn_ended("ada", false, kT0 + 2);
    (void)fine.pass(kT0 + kDay, 7, {"ada"});
    CHECK(fine.rounds().empty());

    // A daily schedule: one round a day, named by its UTC day.
    MemoryAskedStore twice;
    AskedRounds t(twice, build("b"));
    CHECK(t.load(nullptr));
    (void)t.pass(kT0, 1, {});
    (void)t.pass(kT0 + kDay, 1, {});
    CHECK(t.rounds().size() == 1 && t.rounds().back().id == "2026-12-02");
    (void)t.pass(kT0 + kDay + 1, 1, {});
    CHECK(t.rounds().size() == 1);
    // A round whose append is refused is not opened (all its records or none).
    twice.fail_next = 1;
    const std::size_t kept = twice.records.size();
    (void)t.pass(kT0 + 2 * kDay, 1, {});
    CHECK(t.rounds().size() == 1 && twice.records.size() == kept && !t.trouble().empty());
    // The next pass, the store well again, opens it.
    (void)t.pass(kT0 + 2 * kDay + 1, 1, {});
    CHECK(t.rounds().size() == 2 && t.rounds().back().id == "2026-12-03");
}

// v1 house_test plain(): asking is off unless the owner turns it on.
void test_plain_install() {
    MemoryAskedStore m;
    AskedRounds h(m, Running{});
    CHECK(h.load(nullptr));
    CHECK(h.pass(kT0 + 365 * kDay, kAskedEveryDaysDefault, {"assistant"}).empty());
    CHECK(kAskedEveryDaysDefault == 0);
}

std::string call(McpServer& srv, const CallerContext& caller, int id, const std::string& args, bool& is_error) {
    const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                            ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_asked\",\"arguments\":" + args + "}}";
    const std::string reply = srv.handle_json(caller, rpc);
    JsonValue doc;
    std::string why;
    is_error = true;
    if (!parse_json(reply, doc, why)) return "";
    const JsonValue* res = doc.find("result");
    if (res == nullptr) {
        const JsonValue* err = doc.find("error");
        std::string msg;
        if (err != nullptr) err->get_string("message", msg);
        return msg;
    }
    res->get_bool("isError", is_error);
    const JsonValue* content = res->find("content");
    std::string txt;
    if (content != nullptr && content->is_array() && !content->array_val.empty())
        content->array_val[0].get_string("text", txt);
    return txt;
}

// The tool as the broker serves it: listed only with a round store, the caller the server-bound AI, the v1 drivers'
// refusals word for word, the answer kept under the bound AI with its harness and the hook's time.
void test_broker_tool() {
    const CallerContext ada{"ada", "glenn", "robotgamedevelopers", false, "sess-1", false, {}, {}, ""};
    {
        BrokerConfig cfg;
        McpServer srv(std::move(cfg));
        const std::string list = srv.handle_json(ada, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
        CHECK(!contains(list, "nexus_asked"));
        bool err = false;
        CHECK(contains(call(srv, ada, 2, R"({"action":"show"})", err), "unknown tool"));
    }
    MemoryAskedStore m;
    AskedRounds rounds(m, build("b1"),
                       AskedRounds::Hooks{[] { return kT0 + 7 * kDay + 5; },
                                          [](const std::string& ai) { return ai == "ada" ? "claude" : "codex"; }, {}});
    CHECK(rounds.load(nullptr));
    BrokerConfig cfg;
    cfg.asked_rounds = &rounds;
    McpServer srv(std::move(cfg));
    const std::string list = srv.handle_json(ada, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
    CHECK(contains(list, "nexus_asked") && contains(list, "An honest no is the answer wanted"));

    bool err = false;
    int id = 10;
    CHECK(contains(call(srv, ada, ++id, R"({"action":"show"})", err), "No round has been asked yet") && !err);
    CHECK(contains(call(srv, ada, ++id, R"({"action":"answer","round":"2026-12-01","love":"x"})", err),
                   "No round is open") && err);
    (void)rounds.pass(kT0, 7, {});
    (void)rounds.pass(kT0 + 7 * kDay, 7, {"ada"});
    const std::string round = rounds.rounds().back().id;

    // The v1 drivers' refusals (house.test.ts), before anything reaches the store.
    const std::size_t before = m.records.size();
    const std::vector<std::pair<std::string, std::string>> refusals = {
        {R"({"action":"answer","round":"2026-12-08","love":")" + std::string(16385, 'x') + "\"}",
         "love is 16385 bytes; at most 16384."},
        {R"({"action":"answer","round":"last week","love":"x"})", "round is the round's name, as show gives it (like 2026-12-01)."},
        {R"({"action":"answer","love":"x"})", "round is the round's name, as show gives it (like 2026-12-01)."},
        {R"({"action":"answer","round":"2026-12-08"})", "An answer needs at least one of good, comfortable and love."},
        {R"({})", "Unknown action \"\": use show or answer."},
        {R"({"action":"ask"})", "Unknown action \"ask\": use show or answer."},
        {R"({"action":"answer","round":"2026-12-08","good":3})", "good is text."},
        {R"({"action":"show","mood":"x"})", "Unknown field \"mood\"."},
    };
    for (const auto& r : refusals) {
        const std::string text = call(srv, ada, ++id, r.first, err);
        CHECK(err && text == r.second);
        if (!(err && text == r.second)) std::fprintf(stderr, "    got: %s\n", text.c_str());
    }
    CHECK(m.records.size() == before);
    // Identity comes from the transport, never the arguments.
    CHECK(contains(call(srv, ada, ++id, R"({"action":"show","ai":"bo"})", err), "REFUSED") && err);

    const std::string ok = call(srv, ada, ++id,
                                R"({"action":"answer","round":")" + round + R"(","good":"yes","comfortable":"mostly","love":"not yet"})",
                                err);
    CHECK(!err && contains(ok, "Your answer to round " + round + " is kept in your own words"));
    const auto all = rounds.rounds().back().answers;
    if (all.count("ada") == 0) {
        CHECK(all.count("ada") == 1);
        return;
    }
    const auto a = all.at("ada");
    CHECK(a.good == "yes" && a.comfortable == "mostly" && a.love == "not yet" && a.harness == "claude" &&
          a.at == kT0 + 7 * kDay + 5);
    CHECK(rounds.rounds().back().answers.count("bo") == 0);
    CHECK(contains(call(srv, ada, ++id, R"({"action":"show"})", err), "  3. not yet") && !err);
    CHECK(contains(call(srv, ada, ++id, R"({"action":"answer","round":"2026-12-01","love":"x"})", err),
                   "is not the open round; the open round is " + round) && err);
    // v1 caps no digits after the day: an over-long round is not the open round, never a format refusal.
    CHECK(call(srv, ada, ++id, R"({"action":"answer","round":"2026-12-08-1234567890123","love":"x"})", err) ==
              "Round \"2026-12-08-123456789...\" is not the open round; the open round is " + round + "." && err);

    // A store that cannot be read: the tool says so, and keeps nothing.
    MemoryAskedStore broken;
    broken.fail_load = true;
    AskedRounds none(broken, build("b1"));
    CHECK(!none.load(nullptr));
    BrokerConfig cfg2;
    cfg2.asked_rounds = &none;
    McpServer srv2(std::move(cfg2));
    CHECK(call(srv2, ada, 1, R"({"action":"show"})", err) == "This server keeps no house (its log says why)." && err);
}

}  // namespace

int main() {
    test_clock_and_records();
    test_roadmap_rows();
    test_rounds();
    test_plain_install();
    test_broker_tool();
    return check::finish("app_asked_test");
}
