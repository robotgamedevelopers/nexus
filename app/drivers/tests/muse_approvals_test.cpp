// Muse approvals left unasked (swap row 2.4, part 2): v1.0.80's driver.py Rpc.decide, Rpc.sweep and Rpc.read
// (lines 136-150, 286-445) as agent_requests::MuseApprovals and the Muse adapter run them. The cases are v1's
// drivers/rpc/test_muse_approval_sweep.py, on a made-up burst shaped like its fixture
// (muse-1.4.25-approval-burst-unasked.json: four approvals opened, three asked, one never), with the clock an argument.
// Also: the ledger's capacity as v1 keeps it, and two session-manager cases (an answer goes only to the process its
// request came from; a Claude driver taken over live keeps its permission answer).
//
// Unit tests: an in-memory store and mock processes; no real time, sockets, network or files.
#include "adapters.h"
#include "agent_requests.h"
#include "sessions.h"

#include "store/fs.h"
#include "store/store.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace ar = nexus::app::drivers::agent_requests;
namespace st = nexus::app::store;

int g_checks = 0;

[[noreturn]] void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(x)                          \
    do {                                  \
        ++g_checks;                       \
        if (!(x)) fail_at(#x, __LINE__);  \
    } while (0)

JsonValue parse(std::string_view text) {
    JsonValue v;
    CHECK(parse_json(text, v).is_ok());
    return v;
}

const char* const kRoot = "0190a000-0000-7000-8000-00000000r00t";
const std::set<std::string> kServed = {"project_shell", "nexus_bus_send"};
const char* const kApprovals[] = {"ap-burst-1", "ap-burst-2", "ap-burst-3", "ap-unasked"};
const char* const kUnasked = "ap-unasked";

// Muse 1.4.25's approval params for a session MCP tool call (the burst's shape), at a requirement stage.
std::string approval_params(const std::string& approval, const std::string& tool = "mcp__nexus__nexus_bus_send",
                            int stage = 0) {
    return R"({"sessionId":")" + std::string(kRoot) + R"(","approvalId":")" + approval + R"(","toolName":")" + tool +
           R"(","rawArgs":"{}","subject":{"kind":"tool","toolName":")" + tool +
           R"("},"availableChoices":[{"choiceId":"allow_once","decision":"approved","scope":"once"},)"
           R"({"choiceId":"abort","decision":"abort","scope":"once"}],"currentRequirementId":{"approvalId":")" +
           approval + R"(","sourceIndex":)" + std::to_string(stage) + "}}";
}

std::string request(int id, const std::string& approval, int stage = 0) {
    return R"({"jsonrpc":"2.0","id":)" + std::to_string(id) + R"(,"method":"approval/request","params":)" +
           approval_params(approval, "mcp__nexus__nexus_bus_send", stage) + "}";
}

std::string requested(const std::string& approval) {
    return R"({"jsonrpc":"2.0","method":"approval/requested","params":)" + approval_params(approval) + "}";
}

std::string pending_answer(int n, const std::vector<std::string>& approvals) {
    std::string rows;
    for (const auto& a : approvals) rows += (rows.empty() ? "" : ",") + approval_params(a);
    return R"({"jsonrpc":"2.0","id":"nexus-pending-)" + std::to_string(n) + R"(","result":{"sessionId":")" +
           std::string(kRoot) + R"(","approvals":[)" + rows + "]}}";
}

const char* const kItem = R"({"jsonrpc":"2.0","method":"item/delta","params":{"sessionId":"x","itemId":"i","delta":"."}})";

// A Muse adapter on the root session with the served tools: what v1's rpc_for builds.
struct Muse {
    HarnessAdapter a{Harness::Muse};
    std::vector<JsonValue> sent;
    std::vector<std::string> log;

    explicit Muse(bool served = true) {
        if (served) a.set_served_tools(kServed);
        std::vector<proto::DriverMessage> ev;
        CHECK(a.feed_vendor_line(R"({"jsonrpc":"2.0","id":1,"result":{"session":{"id":")" + std::string(kRoot) +
                                     R"("}}})",
                                 0, ev, 0).is_ok());
    }
    void drain() {
        for (const auto& r : a.take_agent_replies()) sent.push_back(parse(r));
        for (auto& l : a.take_agent_request_log()) log.push_back(std::move(l));
    }
    void line(const std::string& l, std::uint64_t now) {
        std::vector<proto::DriverMessage> ev;
        CHECK(a.feed_vendor_line(l, 0, ev, now).is_ok());
        drain();
    }
    void tick(std::uint64_t now) {
        a.tick_agent_requests(now);
        drain();
    }
    std::vector<std::string> decided_ids() const {
        std::vector<std::string> out;
        for (const auto& m : sent) {
            if (m.get_str("method") == std::string("approval/decide")) out.push_back(*m.get("params")->get_str("approvalId"));
        }
        return out;
    }
    std::vector<JsonValue> listings() const {
        std::vector<JsonValue> out;
        for (const auto& m : sent) {
            if (m.get_str("method") == std::string("approval/listPending")) out.push_back(m);
        }
        return out;
    }
    bool said(std::string_view words) const {
        for (const auto& l : log) {
            if (l.find(words) != std::string::npos) return true;
        }
        return false;
    }
};

std::vector<std::string> asked() { return {kApprovals[0], kApprovals[1], kApprovals[2]}; }

void wire(Muse& m, std::uint64_t now) {
    int id = 900;
    for (const auto& a : asked()) m.line(request(id++, a), now);
}

void test_without_a_sweep_the_unasked_approval_is_never_decided() {
    Muse m;
    wire(m, 0);
    m.line(kItem, 1000);
    CHECK(m.decided_ids() == asked());
    CHECK(m.listings().empty());
    std::puts("  PASS test_without_a_sweep_the_unasked_approval_is_never_decided");
}

void test_a_quiet_stream_reads_the_pending_approvals_and_decides_the_unasked_one() {
    Muse m;
    wire(m, 0);
    m.tick(ar::MuseApprovals::kQuietMs - 1);
    CHECK(m.listings().empty());
    m.tick(ar::MuseApprovals::kQuietMs);
    const auto listing = m.listings();
    CHECK(listing.size() == 1);
    CHECK(listing[0] == parse(std::string(R"({"jsonrpc":"2.0","id":"nexus-pending-1","method":"approval/listPending",)"
                                          R"("params":{"sessionId":")") + kRoot + "\"}}"));
    m.line(pending_answer(1, {kApprovals[0], kApprovals[1], kApprovals[2], kUnasked}), ar::MuseApprovals::kQuietMs + 5);
    // Each approval decided once: the three asked when asked, the unasked one from the listing, after it.
    auto expect = asked();
    expect.push_back(kUnasked);
    CHECK(m.decided_ids() == expect);
    JsonValue last = *m.sent.back().get("params");
    last.as_object_mut()->erase("commandId");
    CHECK(last == parse(std::string(R"({"sessionId":")") + kRoot + R"(","approvalId":"ap-unasked","choiceId":"allow_once",)"
                        R"("requirementId":{"approvalId":"ap-unasked","sourceIndex":0}})"));
    CHECK(m.said("approval ap-unasked for mcp__nexus__nexus_bus_send came with no approval/request"));
    CHECK(m.said("from approval/listPending"));
    std::puts("  PASS test_a_quiet_stream_reads_the_pending_approvals_and_decides_the_unasked_one");
}

void test_a_busy_stream_is_swept_on_schedule() {
    Muse m;
    m.line(kItem, 0);  // the first read starts the schedule
    for (std::uint64_t t = 10000; t < ar::MuseApprovals::kSweepMs; t += 10000) {
        m.line(kItem, t);
        m.tick(t);
    }
    m.line(kItem, ar::MuseApprovals::kSweepMs - 1);
    m.tick(ar::MuseApprovals::kSweepMs - 1);
    CHECK(m.listings().empty());  // never quiet, not yet due
    m.line(kItem, ar::MuseApprovals::kSweepMs);
    m.tick(ar::MuseApprovals::kSweepMs);
    CHECK(m.listings().size() == 1 && m.listings()[0].get_str("id") == std::string("nexus-pending-1"));
    m.line(pending_answer(1, {kUnasked}), ar::MuseApprovals::kSweepMs + 1);
    CHECK(m.decided_ids() == std::vector<std::string>{kUnasked});
    // The next is due kSweepMs after this one, or sooner when quiet.
    m.tick(ar::MuseApprovals::kSweepMs + 2);
    CHECK(m.listings().size() == 1);
    std::puts("  PASS test_a_busy_stream_is_swept_on_schedule");
}

void test_only_a_muse_session_with_served_tools_is_swept() {
    Muse unserved(false);
    unserved.tick(0);
    unserved.tick(10 * ar::MuseApprovals::kSweepMs);
    CHECK(unserved.sent.empty());
    HarnessAdapter grok(Harness::Grok);
    grok.set_served_tools(kServed);
    std::vector<proto::DriverMessage> ev;
    CHECK(grok.feed_vendor_line(R"({"jsonrpc":"2.0","id":1,"result":{"sessionId":"root"}})", 0, ev, 0).is_ok());
    grok.tick_agent_requests(0);
    grok.tick_agent_requests(10 * ar::MuseApprovals::kSweepMs);
    CHECK(grok.take_agent_replies().empty());
    std::puts("  PASS test_only_a_muse_session_with_served_tools_is_swept");
}

void test_the_view_event_decides_an_approval_whose_request_never_came() {
    Muse m;
    std::vector<proto::DriverMessage> ev;
    CHECK(m.a.feed_vendor_line(requested(kUnasked), 1, ev, 10).is_ok());  // read on like any event: no error
    m.drain();
    CHECK(m.decided_ids() == std::vector<std::string>{kUnasked});
    CHECK(m.said("from approval/requested"));
    std::puts("  PASS test_the_view_event_decides_an_approval_whose_request_never_came");
}

void test_an_approval_is_decided_once_however_the_driver_hears_of_it() {
    Muse m;
    const std::string approval = kApprovals[0];
    m.line(request(900, approval), 0);
    m.line(requested(approval), 1);
    m.tick(ar::MuseApprovals::kQuietMs + 1);
    m.line(pending_answer(1, {approval}), ar::MuseApprovals::kQuietMs + 2);
    CHECK(m.decided_ids() == std::vector<std::string>{approval});
    // The receipt still answers the request itself.
    bool receipt = false;
    for (const auto& s : m.sent) receipt = receipt || s == parse(R"({"jsonrpc":"2.0","id":900,"result":{}})");
    CHECK(receipt);
    std::puts("  PASS test_an_approval_is_decided_once_however_the_driver_hears_of_it");
}

void test_a_later_stage_of_the_same_approval_is_decided_again() {
    Muse m;
    m.line(request(900, kApprovals[0], 0), 0);
    m.line(request(950, kApprovals[0], 1), 1);
    std::vector<std::int64_t> stages;
    for (const auto& s : m.sent) {
        if (s.get_str("method") == std::string("approval/decide"))
            stages.push_back(*s.get("params")->get("requirementId")->get_i64("sourceIndex"));
    }
    CHECK((stages == std::vector<std::int64_t>{0, 1}));
    CHECK(m.a.muse_approvals().decided().size() == 1);
    std::puts("  PASS test_a_later_stage_of_the_same_approval_is_decided_again");
}

void test_a_resolved_approval_is_forgotten() {
    Muse m;
    m.line(request(900, kApprovals[0]), 0);
    CHECK(m.a.muse_approvals().decided().size() == 1);
    m.line(std::string(R"({"jsonrpc":"2.0","method":"approval/resolved","params":{"approvalId":")") + kApprovals[0] +
               "\"}}",
           1);
    CHECK(m.a.muse_approvals().decided().empty());
    std::puts("  PASS test_a_resolved_approval_is_forgotten");
}

void test_a_refused_decide_is_said_and_decided_again_at_the_next_sweep() {
    Muse m;
    m.line(requested(kUnasked), 0);
    m.line(R"({"jsonrpc":"2.0","id":"nexus-decide-1","error":{"code":-32053,"message":"stale requirement"}})", 1);
    CHECK(m.a.muse_approvals().decided().empty() && m.a.muse_approvals().deciding().empty());
    m.tick(ar::MuseApprovals::kQuietMs + 1);
    m.line(pending_answer(1, {kUnasked}), ar::MuseApprovals::kQuietMs + 2);
    CHECK((m.decided_ids() == std::vector<std::string>{kUnasked, kUnasked}));
    CHECK(m.said("refused approval/decide for approval ap-unasked (mcp__nexus__nexus_bus_send)"));
    CHECK(m.said("stale requirement"));
    // An accepted decide's answer is taken and the approval stays decided.
    m.line(R"({"jsonrpc":"2.0","id":"nexus-decide-2","result":{}})", ar::MuseApprovals::kQuietMs + 3);
    CHECK(m.a.muse_approvals().decided().size() == 1 && m.a.muse_approvals().deciding().empty());
    // A refused listPending is said.
    m.tick(2 * ar::MuseApprovals::kQuietMs + 10);
    m.line(R"({"jsonrpc":"2.0","id":"nexus-pending-2","error":{"code":-32000,"message":"no such session"}})",
           2 * ar::MuseApprovals::kQuietMs + 11);
    CHECK(m.said("muse: The harness refused approval/listPending: no such session"));
    std::puts("  PASS test_a_refused_decide_is_said_and_decided_again_at_the_next_sweep");
}

// v1's dict at MAX_DECIDED: the oldest go first while it is at its capacity; an approval still in it keeps its place
// when its requirement changes. Here at capacity 3, the arithmetic the model checks.
void test_the_ledgers_keep_at_most_their_capacity_oldest_first() {
    ar::MuseApprovals led(3);
    ar::Context ctx;
    ctx.harness = Harness::Muse;
    ctx.session = kRoot;
    ctx.served = &kServed;
    ctx.muse = &led;
    ar::Answer out;
    const auto names = [&]() {
        std::vector<std::string> v;
        for (const auto& d : led.decided()) v.push_back(d.approval);
        return v;
    };
    for (const char* a : {"a1", "a2", "a3"}) led.decide(parse(approval_params(a)), "approval/request", ctx, out);
    CHECK((names() == std::vector<std::string>{"a1", "a2", "a3"}));
    led.decide(parse(approval_params("a2", "mcp__nexus__nexus_bus_send", 1)), "approval/request", ctx, out);
    CHECK((names() == std::vector<std::string>{"a2", "a3"}));  // a1 dropped at capacity; a2 kept its place
    led.decide(parse(approval_params("a4")), "approval/request", ctx, out);
    led.decide(parse(approval_params("a5")), "approval/request", ctx, out);
    CHECK((names() == std::vector<std::string>{"a3", "a4", "a5"}));
    CHECK(led.deciding().size() == 3 && led.deciding().front().id == "nexus-decide-4");
    CHECK(led.decisions() == 6 && out.replies.size() == 6);
    // The default is v1's MAX_DECIDED.
    CHECK(ar::MuseApprovals().capacity() == 4096);
    std::puts("  PASS test_the_ledgers_keep_at_most_their_capacity_oldest_first");
}

// One line can list as many approvals as it has room for. Each costs the same few looks into the ledger, however many the
// ledger holds: counted, not timed. And only the answer to a sweep that was sent is read, once.
void test_a_long_listing_costs_each_approval_the_same() {
    constexpr int kRows = 20000;
    std::vector<std::string> approvals;
    for (int i = 0; i < kRows; ++i) approvals.push_back("ap-" + std::to_string(i));
    JsonValue answer;
    CHECK(parse_json(pending_answer(1, approvals), answer, std::size_t{64} << 20).is_ok());
    ar::MuseApprovals led;
    ar::Context ctx;
    ctx.harness = Harness::Muse;
    ctx.session = kRoot;
    ctx.served = &kServed;
    ctx.muse = &led;
    ar::Answer out;
    CHECK(led.on_line(answer, ctx, out));  // no sweep was sent: nobody's answer
    CHECK(led.decisions() == 0 && out.replies.empty() && led.entries_read() == 0);
    ctx.now_ms = 1;
    led.tick(ctx, out);
    ctx.now_ms = 1 + ar::MuseApprovals::kQuietMs;
    led.tick(ctx, out);
    CHECK(led.sweeps() == 1 && out.replies.size() == 1);
    CHECK(led.on_line(answer, ctx, out));
    CHECK(led.decisions() == static_cast<std::uint64_t>(kRows));
    CHECK(led.entries_read() <= 4 * static_cast<std::uint64_t>(kRows));
    CHECK(out.log.size() <= 20);  // the first few said, and a count
    CHECK(led.decided().size() == ar::MuseApprovals::kMaxDecided && led.decided().back().approval == approvals.back());
    CHECK(led.on_line(answer, ctx, out));  // the same answer again
    CHECK(led.decisions() == static_cast<std::uint64_t>(kRows));
    std::puts("  PASS test_a_long_listing_costs_each_approval_the_same");
}

// ---- through the session manager ----

Status wrapping_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                     std::vector<int>&) {
    argv.insert(argv.begin(), {"/test/wall-exec", "--"});
    return Status::ok();
}

struct Written {
    std::size_t spawned_then = 0;
    std::string line;
};

// A request read in the same batch as a line that replaces the driver is answered to no process: its own is gone,
// and the new one never asked.
void test_an_answer_goes_only_to_the_process_that_asked() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "muse-approvals", st::OpenOptions{}, store).is_ok());
    std::vector<Written> written;
    MockProcessHost host;
    host.set_reply_handler([&](std::string_view line) {
        written.push_back(Written{host.spawned_specs().size(), std::string(line)});
        return std::vector<std::string>{};
    });
    bool admin = false;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
    mgr->set_wall_wrapper(wrapping_wall);
    mgr->set_admin_authority([&](const std::string&) { return admin; });
    SessionConfig cfg;
    cfg.session_id = "g";
    cfg.ai_name = "fixture";
    cfg.harness = Harness::Grok;
    cfg.binary = "/bin/grok";
    cfg.account_home = std::filesystem::absolute("fixture-grok").string();  // its start writes there
    cfg.include_project_tools = false;
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->submit_prompt("g", "first").is_ok());
    CHECK(mgr->submit_prompt("g", "second").is_ok());  // queued behind the open turn
    CHECK(host.spawned_specs().size() == 1);
    // The seat's launch decision changes under the turn: the queued prompt starts a fresh driver when the turn ends.
    admin = true;
    host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":3,"result":{"stopReason":"end_turn"}})");
    host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":77,"method":"fs/read_text_file","params":{"path":"/x"}})");
    CHECK(mgr->poll_session("g", 0, 1000).is_ok());
    CHECK(host.spawned_specs().size() == 2);
    // The old driver may have had it before it was replaced; the new one never.
    for (const auto& w : written) CHECK(w.spawned_then < 2 || w.line.find("\"id\":77") == std::string::npos);
    std::puts("  PASS test_an_answer_goes_only_to_the_process_that_asked");
}

// A Claude driver taken over live (no continuation: the driver idle) is answered as start_driver's launch was given
// its permission mode: walled, so with the bypass.
void test_a_claude_driver_taken_over_keeps_its_permission_answer() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "muse-approvals-swap", st::OpenOptions{}, store).is_ok());
    std::vector<std::string> written;
    MockProcessHost host([&](std::string_view line) {
        written.emplace_back(line);
        return std::vector<std::string>{};
    });
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
    mgr->set_wall_wrapper(wrapping_wall);
    SessionConfig cfg;
    cfg.session_id = "cl";
    cfg.ai_name = "fixture";
    cfg.harness = Harness::Claude;
    cfg.binary = "/bin/claude";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->start_driver("cl").is_ok());
    std::map<std::string, HandoverProcessState> held;
    CHECK(mgr->detach_session_for_handover("cl", held["cl"]).is_ok());
    held.at("cl").continuation.reset();
    mgr.reset();
    CHECK(DriverSessionManager::open_for_swap(*store, host, "srv1", "/srv", held, mgr).is_ok());
    mgr->set_wall_wrapper(wrapping_wall);
    CHECK(mgr->driver_pid("cl") == held.at("cl").pid);
    written.clear();
    proto::LineReader reader(proto::kMaxLineBytes);
    CHECK(mgr->feed_raw_chunk("cl", reader,
                              R"({"type":"control_request","request_id":"r1","request":{"subtype":"can_use_tool",)"
                              R"("tool_name":"Bash","input":{"command":"date"}}})"
                              "\n",
                              1000).is_ok());
    CHECK(written.size() == 1);
    const JsonValue answer = parse(written[0]);
    CHECK(*answer.get("response") ==
          parse(R"({"subtype":"success","request_id":"r1","response":{"behavior":"allow","updatedInput":{"command":"date"}}})"));
    std::puts("  PASS test_a_claude_driver_taken_over_keeps_its_permission_answer");
}

} // namespace

int main() {
    std::puts("Muse approvals (swap row 2.4, part 2):");
    test_without_a_sweep_the_unasked_approval_is_never_decided();
    test_a_quiet_stream_reads_the_pending_approvals_and_decides_the_unasked_one();
    test_a_busy_stream_is_swept_on_schedule();
    test_only_a_muse_session_with_served_tools_is_swept();
    test_the_view_event_decides_an_approval_whose_request_never_came();
    test_an_approval_is_decided_once_however_the_driver_hears_of_it();
    test_a_later_stage_of_the_same_approval_is_decided_again();
    test_a_resolved_approval_is_forgotten();
    test_a_refused_decide_is_said_and_decided_again_at_the_next_sweep();
    test_the_ledgers_keep_at_most_their_capacity_oldest_first();
    test_a_long_listing_costs_each_approval_the_same();
    test_an_answer_goes_only_to_the_process_that_asked();
    test_a_claude_driver_taken_over_keeps_its_permission_answer();
    std::printf("PASS: %d checks\n", g_checks);
    return 0;
}
