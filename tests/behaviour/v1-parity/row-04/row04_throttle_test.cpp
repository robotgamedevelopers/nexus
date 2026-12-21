// v1 parity, PORTS row 4 (v1.0.72, #1745): terminal provider throttles stay out of automatic recovery.
//
// Replays the vendor stdout lines of tests/fixtures/v1-parity/row-04/cases.json (v1's own outcomes, checked against
// main 01058c7a's drivers/rpc by validate_v1.py) through v2's home for the row:
//   A. app/drivers/adapters.cpp  HarnessAdapter::feed_vendor_line: each case must end as v1 ended it: rate-limit,
//      harness, usage-limit, or a completed turn ("ok"), with no reply text where v1 showed none.
//   B. app/drivers/sessions.cpp  DriverSessionManager: for every Grok and Muse throttle case, the turn closes with the
//      driver up and nothing is sent that the person did not ask for: no re-send, no restart, and a queued peer
//      prompt stays queued (v1 docs/driver-protocol.md rate-limit: "does not try the turn again and owes no
//      recovery ... the AI waits for the person's next prompt").
// Synthetic data only: no network, sockets, timers or real time (MockProcessHost, MemFs, fixed clock values).
#include "sessions.h"

#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#ifndef ROW04_FIXTURE
#error "ROW04_FIXTURE must name tests/fixtures/v1-parity/row-04/cases.json"
#endif

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

int g_failures = 0;
int g_checks = 0;

void expect(bool ok, const std::string& part, const std::string& name, const std::string& why) {
    ++g_checks;
    if (ok) return;
    ++g_failures;
    std::printf("FAIL [%s] %s: %s\n", part.c_str(), name.c_str(), why.c_str());
}

std::string code_name(proto::ErrorCode c) {
    switch (c) {
        case proto::ErrorCode::Protocol: return "protocol";
        case proto::ErrorCode::NoCredential: return "no-credential";
        case proto::ErrorCode::SessionNotFound: return "session-not-found";
        case proto::ErrorCode::Harness: return "harness";
        case proto::ErrorCode::UsageLimit: return "usage-limit";
        case proto::ErrorCode::ModelLimit: return "model-limit";
        case proto::ErrorCode::RateLimit: return "rate-limit";
        case proto::ErrorCode::Unreachable: return "unreachable";
        case proto::ErrorCode::Other: return "other";
    }
    return "other";
}

std::string lower(std::string s) {
    for (auto& ch : s) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return s;
}

struct Outcome {
    std::string code;  // v1's vocabulary: rate-limit, harness, usage-limit, ..., or ok; else done:stopped, done:error, none
    std::string cause;
    std::string reply;
    int terminals = 0;
};

// The fixture uses request 3 for the first turn, following initialize and session open.
constexpr char initialized[] = R"({"jsonrpc":"2.0","id":1,"result":{}})";
constexpr char opened[] = R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"provider-session"}})";

// What v2's adapter makes of one case's lines: the first Error decides, else the turn's Done.
Outcome adapter_outcome(Harness h, const std::string& name, const JsonValue::Array& lines) {
    HarnessAdapter adapter(h);
    if (h == Harness::Codex) {
        adapter.bind_codex_thread("provider-session");
    } else {
        std::vector<proto::DriverMessage> boot;
        expect(adapter.feed_vendor_line(initialized, 0, boot, 900).is_ok(), "adapter", name, "initialize failed");
        expect(adapter.feed_vendor_line(opened, 0, boot, 950).is_ok() &&
                   adapter.vendor_session_id() == "provider-session", "adapter", name, "session did not bind");
    }
    adapter.begin_turn_context(3, "Example?", false, false, 1000);
    // v1.0.72 classified raw RPC refusals before Muse had local admission retries.
    // Leave writes untracked here so a local "overloaded" refusal reaches the classifier.
    // Part B exercises the full tracked session for every Grok and Muse provider throttle.
    std::vector<proto::DriverMessage> events;
    for (const auto& line : lines) {
        std::vector<proto::DriverMessage> evs;
        expect(adapter.feed_vendor_line(line.dump(), 1, evs, 1000).is_ok(), "adapter", name, "vendor line rejected");
        for (auto& e : evs) events.push_back(std::move(e));
    }
    Outcome out{"none", "", ""};
    bool decided = false;
    for (const auto& e : events) {
        if (const auto* t = std::get_if<proto::Text>(&e)) out.reply += t->delta;
        if (std::holds_alternative<proto::Error>(e) || std::holds_alternative<proto::Done>(e)) ++out.terminals;
        if (decided) continue;
        if (const auto* er = std::get_if<proto::Error>(&e)) {
            out.code = code_name(er->code);
            out.cause = er->cause;
            decided = true;
        } else if (const auto* dn = std::get_if<proto::Done>(&e)) {
            out.code = dn->outcome == proto::Outcome::Ok        ? "ok"
                       : dn->outcome == proto::Outcome::Stopped ? "done:stopped"
                                                                : "done:error";
            decided = true;
        }
    }
    return out;
}

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                         std::vector<int>&) {
    return Status::ok();
}

// Part B for one throttle case: a real session manager over a mock process host.
void session_case(Harness h, const std::string& name, const JsonValue::Array& lines, int index) {
    const std::string part = "session";
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    const std::string dir = "/srv/row04-" + std::to_string(index);
    if (!st::Store::open(mem, dir, st::OpenOptions{}, store).is_ok()) {
        expect(false, part, name, "store did not open");
        return;
    }
    MockProcessHost host;
    std::vector<std::string> sent;
    host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
        sent.emplace_back(line);
        return {};
    });
    std::unique_ptr<DriverSessionManager> mgr;
    if (!DriverSessionManager::open(*store, host, "g-row04", dir, mgr, {}, 800).is_ok() || !mgr) {
        expect(false, part, name, "session manager did not open");
        return;
    }
    mgr->set_wall_wrapper(pass_through_wall);

    SessionConfig cfg;
    cfg.session_id = "s-row04";
    cfg.ai_name = "ada";  // invented
    cfg.harness = h;
    cfg.project_dir = dir;
    if (h == Harness::Grok) cfg.account_home = dir + "/grok";
    cfg.binary = std::string("/bin/") + std::string(harness_name(h));
    if (!mgr->create_or_update_session(cfg).is_ok()) {
        expect(false, part, name, "session not created");
        return;
    }
    // Muse opens its session only after initialize succeeds. Poll each response separately.
    if (!mgr->start_driver(cfg.session_id).is_ok()) {
        expect(false, part, name, "driver did not start");
        return;
    }
    host.enqueue_stdout_all(initialized);
    expect(mgr->poll_session(cfg.session_id, 0, 900).is_ok(), part, name, "initialize failed");
    host.enqueue_stdout_all(opened);
    expect(mgr->poll_session(cfg.session_id, 0, 950).is_ok(), part, name, "session open failed");
    const auto* ready = mgr->session(cfg.session_id);
    expect(ready && ready->vendor_session_id == "provider-session", part, name, "session did not bind");
    std::uint64_t turn = 0;
    if (!mgr->submit_prompt(cfg.session_id, "Example?", &turn, false, 1000).is_ok() || turn == 0) {
        expect(false, part, name, "the person's prompt did not open a turn");
        return;
    }
    // Something the person did not ask for, waiting behind the turn (a bus message or wake).
    if (!mgr->submit_prompt(cfg.session_id, "peer-note", nullptr, true, 1100).is_ok()) {
        expect(false, part, name, "peer prompt not queued");
        return;
    }
    JsonValue request;
    expect(!sent.empty() && parse_json(sent.back(), request).is_ok() && request.get_u64("id") == 3 &&
               sent.back().find("Example?") != std::string::npos, part, name, "fixture does not answer the prompt");
    const std::size_t sent_before = sent.size();
    const std::size_t spawned_before = host.spawned_specs().size();

    for (const auto& line : lines) host.enqueue_stdout_all(line.dump());
    expect(mgr->poll_session(cfg.session_id, 0, 2000).is_ok(), part, name, "poll failed");

    const auto* snap = mgr->session(cfg.session_id);
    if (!snap) {
        expect(false, part, name, "session vanished");
        return;
    }
    expect(snap->open_turn == 0, part, name, "the throttled turn is still open");
    expect(snap->last_turn_errored && snap->last_error_code == "rate-limit" && !snap->wake_pending,
           part, name, "throttle did not leave a terminal rate-limit with no wake owed");
    expect(snap->driver_alive && !snap->driver_down, part, name, "a throttle took the driver down (v1 keeps it up)");
    expect(!snap->credits.out(), part, name, "a throttle marked the account out of credits (v1: quota != capacity)");
    expect(sent.size() == sent_before, part, name,
           "the server sent " + std::to_string(sent.size() - sent_before) +
               " line(s) after the throttle; v1 sends nothing the person did not ask for");
    expect(snap->queue.size() == 1 && snap->queue.front().text == "peer-note", part, name,
           "the queued peer prompt was drained into a new turn after the throttle");

    // Ten minutes on (v1 notes_test throttleRoundTrip: serve(kNow + 600'000)): still no restart, no re-send of the
    // throttled prompt.
    expect(mgr->poll_session(cfg.session_id, 0, 2000 + 600'000).is_ok(), part, name, "late poll failed");
    expect(host.spawned_specs().size() == spawned_before, part, name, "the driver was restarted after a throttle");
    const auto* late = mgr->session(cfg.session_id);
    expect(late && !late->open_turn && !late->wake_pending && late->queue.size() == 1 &&
               late->queue.front().text == "peer-note", part, name, "late poll released held work");
    expect(sent.size() == sent_before, part, name, "late poll sent an unsolicited command");
    std::size_t resent = 0;
    for (std::size_t i = sent_before; i < sent.size(); ++i) {
        if (sent[i].find("Example?") != std::string::npos) ++resent;
    }
    expect(resent == 0, part, name, "the throttled prompt was sent again");
    expect(mgr->submit_prompt(cfg.session_id, "Try again", nullptr, false, 603000).is_ok(), part, name,
           "person could not resume a throttled session");
    const auto* resumed = mgr->session(cfg.session_id);
    expect(resumed && resumed->open_turn == turn + 1 && !resumed->credits.awaits_person() &&
               resumed->queue.size() == 1 && resumed->queue.front().text == "peer-note" &&
               !sent.empty() && sent.back().find("Try again") != std::string::npos,
           part, name, "the person's new prompt must open before held work");
}

}  // namespace

int main(int argc, char** argv) {
    const std::string path = argc > 1 ? argv[1] : ROW04_FIXTURE;
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::printf("FAIL cannot read %s\n", path.c_str());
        return 2;
    }
    std::stringstream buf;
    buf << in.rdbuf();
    JsonValue doc;
    if (!parse_json(buf.str(), doc).is_ok() || !doc.get("cases") || !doc.get("cases")->as_array()) {
        std::printf("FAIL %s is not the row-04 fixture\n", path.c_str());
        return 2;
    }
    const auto& cases = *doc.get("cases")->as_array();
    int index = 0, adapter_pass = 0, session_cases = 0;
    for (const auto& c : cases) {
        ++index;
        const std::string name = c.get_str("name").value_or("?");
        const auto h = parse_harness(c.get_str("harness").value_or(""));
        const JsonValue* lines = c.get("lines");
        const JsonValue* exp = c.get("expect");
        if (!h || !lines || !lines->as_array() || !exp) {
            expect(false, "fixture", name, "malformed case");
            continue;
        }
        const std::string want = exp->get_str("code").value_or("");

        // A. classification at the turn boundary.
        const int before = g_failures;
        const Outcome got = adapter_outcome(*h, name, *lines->as_array());
        expect(got.code == want, "adapter", name, "v1 " + want + ", v2 " + got.code + (got.cause.empty() ? "" : " (" + got.cause + ")"));
        if (want == "rate-limit") {
            expect(got.terminals == 1, "adapter", name, "expected exactly one terminal event");
            // v1 test_throttle.py: assertIn("rate limit", str(failure).lower()).
            expect(lower(got.cause).find("rate limit") != std::string::npos, "adapter", name,
                   "cause does not say rate limit: \"" + got.cause + "\"");
        }
        if (const auto reply = exp->get_str("reply")) {
            expect(got.reply == *reply, "adapter", name, "reply text \"" + got.reply + "\", v1 \"" + *reply + "\"");
        }
        if (g_failures == before) ++adapter_pass;

        // B. the session: the row names Grok and Muse.
        if (want == "rate-limit" && (*h == Harness::Grok || *h == Harness::Muse)) {
            ++session_cases;
            session_case(*h, name, *lines->as_array(), index);
        }
    }
    std::printf("row-04: adapter %d/%zu cases as v1; %d session cases; %d of %d checks failed\n", adapter_pass,
                cases.size(), session_cases, g_failures, g_checks);
    return g_failures == 0 ? 0 : 1;
}
