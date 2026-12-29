// Muse's spawn calls (app/drivers/muse_spawns.h), through the Muse adapter as the session manager feeds it (adapters.h
// feed_vendor_line). Ported from v1's drivers/rpc/test_driver.py MuseStalledSpawn and test_spawn_slots.py Stuck (main
// at e83970d9a, #2149), but for v1's stall timer, which is another row's. The failed spawn's lines are constructed,
// not recorded: the item and tool call shapes of drivers/rpc/fixtures/muse-1.4.25-subagent-wait.json, with the
// failure Aurora's spawn returned on 2026-12-21. No time, no files, no sockets, no processes.

#include "adapters.h"
#include "muse_spawns.h"

#include <cstdio>
#include <map>
#include <initializer_list>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app::drivers;

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(cond)) {                                                                 \
            ++g_failed;                                                                \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
        }                                                                              \
    } while (0)

const std::string kConflictText = "background task failed: " + std::string(kMuseAdmissionConflict);

std::string js(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}

std::string notify(const std::string& method, const std::string& item, const std::string& session = "s") {
    return R"({"jsonrpc":"2.0","method":")" + method + R"(","params":{"sessionId":")" + session +
           R"(","item":)" + item + "}}";
}

// A Muse session as the adapter reads it: the lines fed, the count and labels last written.
struct Session {
    HarnessAdapter adapter{Harness::Muse};
    std::uint64_t turn = 1;
    long count = -1;  // the count of the last ChildAgents line; -1 before any
    std::vector<std::string> labels;

    void feed(const std::string& line) {
        std::vector<proto::DriverMessage> events;
        CHECK(adapter.feed_vendor_line(line, turn, events).is_ok());
        for (const auto& e : events) {
            if (const auto* ca = std::get_if<proto::ChildAgents>(&e)) {
                count = ca->count;
                labels = ca->labels;
            }
        }
    }

    // A sub-agent's item ("item-<name>"); status "" is an item with no controlStatus.
    void child(const std::string& name, const std::string& status, const std::string& method = "item/updated",
               const std::string& path = "") {
        std::string item = R"({"itemId":)" + js("item-" + name) +
                           R"(,"kind":"subagent","status":"inProgress","subagentId":)" + js("subagent-" + name) +
                           R"(,"agentPath":)" + js(path.empty() ? "main/" + name + "/1" : path) + R"(,"role":"worker")";
        if (!status.empty()) item += R"(,"controlStatus":)" + js(status);
        feed(notify(method, item + "}"));
    }

    // A subagent_spawn call's item ("call-<name>") with the given task_name (the name, when none is given).
    std::string call_item(const std::string& name, const std::string& task, const std::string& status,
                          const std::string& extra = "") const {
        const std::string args = R"({"command_id":"spawn-)" + name + R"(","role":"worker","task_name":)" +
                                 js(task.empty() ? name : task) + R"(,"objective":"work"})";
        return R"({"itemId":)" + js("call-" + name) + R"(,"kind":"toolCall","tool":"subagent_spawn","callId":)" +
               js("call_" + name) + R"(,"status":)" + js(status) + R"(,"args":)" + js(args) + extra + "}";
    }

    void call(const std::string& name, const std::string& task = "") {
        feed(notify("item/started", call_item(name, task, "inProgress")));
    }

    void fail(const std::string& name, const std::string& task = "", const std::string& reason = kConflictText) {
        feed(notify("item/completed", call_item(name, task, "failed",
                                                R"(,"failureReason":)" + js(reason) + R"(,"visibleOutput":)" +
                                                    js("tool failed: " + reason))));
    }

    void succeed(const std::string& name, const std::string& task = "") {
        feed(notify("item/completed",
                    call_item(name, task, "completed",
                              R"(,"visibleOutput":)" + js(R"({"status":"accepted","subagent_id":"subagent-)" + name +
                                                          R"("})"))));
    }

    void turn_ends() {
        feed(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"s","terminal":"completed"}})");
        ++turn;
    }

    // The vendor session's answer, binding later items to session "s" (muse_child_items_).
    void begin() { feed(R"({"jsonrpc":"2.0","id":1,"result":{"sessionId":"s"}})"); }

    // A failed non-spawn sub-agent tool call naming the child's subagent id, answered target_missing (v1's disowned
    // shape: kind toolCall, a subagent_* tool but subagent_spawn, failed, args holding the subagent_id).
    void disowned(const std::string& name, const std::string& reason = "target_missing",
                  const std::string& session = "s") {
        const std::string args =
            R"({"command_id":"status-)" + name + R"(","subagent_id":)" + js("subagent-" + name) + "}";
        const std::string item = R"({"itemId":)" + js("call-status-" + name) +
                                 R"(,"kind":"toolCall","tool":"subagent_status","callId":)" +
                                 js("call_status_" + name) + R"(,"status":"failed","args":)" + js(args) +
                                 R"(,"failureReason":)" + js(reason) + "}";
        feed(notify("item/completed", item, session));
    }

    // The spawn's call, its item admitted, and the call's failure: the item is never updated again.
    void spawn_failed(const std::string& name) {
        call(name);
        child(name, "accepted", "item/started");
        fail(name);
    }

    // The session manager steers the owed line into the turn, and Muse takes it.
    void told() {
        (void)adapter.encode_steer(900, 1, 1, "s", "the line");
        adapter.muse_stuck_sent();
        feed(R"({"jsonrpc":"2.0","id":900,"result":{}})");
    }
    const MuseSpawns& spawns() const { return adapter.muse_spawns(); }
    std::set<std::string> stalled() const { return spawns().stalled(); }
};

using Names = std::set<std::string>;
using Owing = std::map<std::string, long>;

void test_a_failed_spawn_ends_its_item_at_once() {
    Session s;
    s.child("a", "running", "item/started");
    s.spawn_failed("b");
    CHECK(s.count == 1);
    CHECK((s.labels == std::vector<std::string>{"main/a/1"}));
    CHECK((s.adapter.active_child_ids() == std::vector<std::string>{"item-a", "item-b"}));  // still known: only hidden
    CHECK((s.stalled() == Names{"item-b"}));
    CHECK(s.spawns().calls().empty());
}

void test_a_failed_spawns_item_comes_back_only_when_its_status_changes() {
    Session s;
    s.spawn_failed("b");
    CHECK(s.count == 0 && (s.stalled() == Names{"item-b"}));
    // Muse sends an item again unchanged (fixtures/muse-1.4.25-subagent-wait.json, messages 10 and 11): no step.
    s.child("b", "accepted");
    s.child("b", "accepted", "item/started");
    CHECK(s.count == 0 && (s.stalled() == Names{"item-b"}));
    s.child("b", "starting");  // its status changed: live again
    CHECK(s.count == 1 && s.stalled().empty());
    s.child("b", "running");
    CHECK(s.count == 1 && s.stalled().empty() && s.spawns().waiting().empty());
}

void test_an_item_with_no_control_status_never_waits_or_stalls() {
    Session s;
    s.call("a");
    s.child("a", "", "item/started");
    CHECK(s.count == 1 && s.spawns().waiting().empty());
    s.fail("a");
    s.child("a", "");
    CHECK(s.count == 1 && s.stalled().empty() && s.spawns().waiting().empty());
    s.child("a", "accepted");  // it gives one now: a change, and it waits from here
    CHECK((s.spawns().waiting() == Names{"item-a"}));
    s.child("a", "");  // and none again: a change back
    CHECK(s.spawns().waiting().empty());
}

void test_a_status_that_is_no_text_ends_the_item_and_raises_nothing() {
    Session s;
    s.child("a", "running", "item/started");
    CHECK(s.count == 1);
    s.feed(notify("item/updated", R"({"itemId":"item-a","kind":"subagent","status":"inProgress",)"
                                  R"("agentPath":"main/a/1","controlStatus":["running"]})"));
    CHECK(s.count == 0 && s.adapter.active_child_ids().empty() && s.spawns().waiting().empty());
    for (const char* item : {R"({"itemId":"i1","kind":["subagent"],"status":"inProgress","controlStatus":"running"})",
                             R"({"itemId":"i2","kind":"toolCall","tool":["subagent_spawn"],"status":"failed"})",
                             R"({"itemId":["i3"],"kind":"toolCall","tool":"subagent_spawn","status":"inProgress"})",
                             R"({"itemId":"i4","kind":"toolCall","tool":"subagent_spawn","args":7})",
                             R"({"itemId":"i5","kind":"toolCall","tool":"subagent_spawn",)"
                             R"("args":"{\"task_name\":3}"})"}) {
        for (const char* method : {"item/started", "item/updated", "item/completed"}) s.feed(notify(method, item));
    }
    CHECK(s.adapter.active_child_ids().empty() && s.stalled().empty());
    CHECK(s.spawns().stuck() == MuseSpawns::Stuck::No);
}

void test_two_items_of_the_same_task_name_in_the_window_end_neither() {
    Session s;
    s.call("b1", "b");
    s.call("b2", "b");
    s.child("b1", "accepted", "item/started", "main/b/1");
    s.child("b2", "accepted", "item/started", "main/b/2");
    s.fail("b1", "b");
    s.fail("b2", "b");
    CHECK(s.count == 2 && s.stalled().empty());
}

void test_a_failed_call_with_no_item_beside_a_same_name_sibling_ends_nothing() {
    // One batch spawns two "worker"s: A is refused and makes no item, B is admitted and its item starts in A's window.
    // A's failure must not end B's healthy child (models/MuseSpawns.tla OwnChildOnly; WMuseSpawnsUntied).
    Session s;
    s.call("A", "worker");
    s.call("B", "worker");
    s.child("B", "accepted", "item/started", "main/worker/1");
    s.fail("A", "worker", "background task failed: root_capacity_exhausted");
    CHECK(s.count == 1 && s.stalled().empty());
    s.fail("B", "worker");  // its sibling is still tied after the first completed
    CHECK(s.count == 1 && s.stalled().empty());
    CHECK(s.spawns().calls().empty() && s.spawns().tied().empty());
    // Two answered, one item seen: one may still come, so the name stays tied until it does.
    CHECK((s.spawns().owing() == Owing{{"worker", 1}}));
}

void test_three_calls_of_one_task_name_open_at_once_end_nothing() {
    Session s;
    for (const char* name : {"A", "B", "C"}) s.call(name, "worker");
    CHECK((s.spawns().tied() == Names{"call-A", "call-B", "call-C"}));
    s.child("B", "accepted", "item/started", "main/worker/1");
    for (const char* name : {"A", "B", "C"}) {
        s.fail(name, "worker");
        CHECK(s.count == 1 && s.stalled().empty());
    }
    CHECK(s.spawns().calls().empty() && s.spawns().tied().empty() && (s.spawns().named() == Names{"worker"}));
}

void test_a_third_call_after_a_tied_pair_ended_is_tied_too() {
    // The pair's answers are in, and one of them may yet report its child's item late: a third call of the name, open
    // alone, could take that item for its own.
    Session s;
    s.call("A", "worker");
    s.call("B", "worker");
    s.fail("A", "worker");
    s.succeed("B", "worker");
    s.call("C", "worker");
    CHECK((s.spawns().tied() == Names{"call-C"}));
    s.child("B", "accepted", "item/started", "main/worker/1");  // the second call's, late
    s.fail("C", "worker");
    CHECK(s.count == 1 && s.stalled().empty());
}

void test_a_childs_item_that_starts_late_inside_a_later_call_of_its_name_is_not_ended() {
    // Call A succeeds before its child's item is reported; call B, of the same task name, then starts, A's item starts
    // in B's window, and B fails having made none (WMuseSpawnsForgot is the driver that ended A's child).
    Session s;
    s.call("A", "worker");
    s.succeed("A", "worker");
    s.call("B", "worker");
    CHECK((s.spawns().tied() == Names{"call-B"}));
    s.child("A", "accepted", "item/started", "main/worker/1");
    s.fail("B", "worker");
    CHECK(s.count == 1 && s.stalled().empty());
    s.child("A", "running");
    CHECK(s.count == 1 && s.stalled().empty());
}

void test_a_childs_item_late_in_the_next_turn_is_not_ended() {
    // The third thing #2149's last read recorded: v1 forgot a turn's task names at its end, so a child's item that
    // came late in the next turn joined a later call of its name, whose failure ended it (WMuseSpawnsCrossed). Here
    // the name stays owed an item on the host until it comes: the later call is tied.
    Session s;
    s.call("A", "worker");
    s.succeed("A", "worker");
    s.turn_ends();
    CHECK(s.spawns().named().empty() && (s.spawns().owing() == Owing{{"worker", 1}}));
    s.call("B", "worker");
    CHECK((s.spawns().tied() == Names{"call-B"}));
    s.child("A", "accepted", "item/started", "main/worker/1");
    s.fail("B", "worker");
    CHECK(s.count == 1 && s.stalled().empty());
    // B made none: one answered call of the name may still report its item.
    CHECK((s.spawns().owing() == Owing{{"worker", 1}}));
}

void test_a_tied_pair_that_reported_both_items_releases_its_name() {
    // The cold read of #2247: a tied pair in one turn must not tie its name for the host's life. Both calls report
    // their items and are answered: two answered, two items seen, nothing still to come. The next turn's conflict
    // failure of that name hides its child.
    Session s;
    s.call("A", "worker");
    s.call("B", "worker");
    CHECK((s.spawns().tied() == Names{"call-A", "call-B"}));
    s.child("A", "running", "item/started", "main/worker/1");
    s.child("B", "running", "item/started", "main/worker/2");
    s.succeed("A", "worker");
    s.succeed("B", "worker");
    CHECK(s.spawns().owing().empty());
    s.turn_ends();
    s.call("C", "worker");
    CHECK(s.spawns().tied().empty());
    s.child("C", "accepted", "item/started", "main/worker/3");
    s.fail("C", "worker");
    CHECK(s.count == 2 && (s.stalled() == Names{"item-C"}));
    CHECK(s.spawns().owing().empty());
}

void test_a_late_item_releases_its_name_when_it_comes() {
    // A call answered before its item ties its name; the item coming, late, releases it.
    Session s;
    s.call("A", "worker");
    s.succeed("A", "worker");
    CHECK((s.spawns().owing() == Owing{{"worker", 1}}));
    s.child("A", "running", "item/started", "main/worker/1");
    CHECK(s.spawns().owing().empty());
    s.call("B", "worker");
    CHECK(s.spawns().tied().empty());
    s.child("B", "accepted", "item/started", "main/worker/2");
    s.fail("B", "worker");
    CHECK(s.count == 1 && (s.stalled() == Names{"item-B"}));
}

void test_an_item_first_seen_on_an_update_joins_no_window() {
    // As in v1 (backends.py _spawned), only a subagent's item/started is a spawn's item: one the driver first sees on
    // an item/updated, inside a failed call's window, is not stalled by it, nor counted for its name.
    Session s;
    s.call("a");
    s.child("a", "accepted", "item/updated");
    CHECK(s.count == 1 && s.spawns().calls().at("call-a").items.empty());
    s.fail("a");
    CHECK(s.count == 1 && s.stalled().empty());
    CHECK((s.spawns().owing() == Owing{{"a", 1}}));
}

void test_a_call_after_one_that_had_its_own_item_is_not_tied() {
    // A call answered with the one item it made can report no other late: the next call of its name, in this turn
    // or the next, alone with the item it made, ends it when it fails. So does a retry after a failed spawn that
    // made its item: Aurora's AI spawning again after each conflict.
    Session s;
    s.call("A", "worker");
    s.child("A", "running", "item/started", "main/worker/1");
    s.succeed("A", "worker");
    s.turn_ends();
    CHECK(s.spawns().owing().empty() && s.spawns().named().empty());
    s.call("B", "worker");
    CHECK(s.spawns().tied().empty());
    s.child("B", "accepted", "item/started", "main/worker/2");
    s.fail("B", "worker");
    CHECK(s.count == 1 && (s.stalled() == Names{"item-B"}));
    s.call("C", "worker");
    CHECK(s.spawns().tied().empty());
    s.child("C", "accepted", "item/started", "main/worker/3");
    s.fail("C", "worker");
    CHECK(s.count == 1 && (s.stalled() == Names{"item-B", "item-C"}));
}

void test_a_childs_item_started_twice_is_one_item_and_joins_no_later_call() {
    Session s;
    s.call("a");
    s.child("a", "accepted", "item/started");
    s.child("a", "accepted", "item/started");
    CHECK(s.spawns().calls().at("call-a").items == Names{"item-a"});
    s.fail("a");
    CHECK(s.count == 0 && (s.stalled() == Names{"item-a"}));
    // Sent again inside a later call of its name: an item already counted starts in no window.
    s.call("b");
    s.child("b", "accepted", "item/started");
    s.succeed("b");
    s.turn_ends();
    s.call("b2", "b");
    s.child("b", "accepted", "item/started");
    CHECK(s.spawns().calls().at("call-b2").items.empty());
    s.fail("b2", "b");
    CHECK(s.count == 1 && (s.stalled() == Names{"item-a"}));
}

void test_a_calls_item_started_twice_keeps_its_window_and_ties_nothing() {
    Session s;
    s.call("a");
    s.child("a", "accepted", "item/started");
    s.call("a");
    CHECK(s.spawns().calls().at("call-a").items == Names{"item-a"});
    CHECK(s.spawns().tied().empty());
    s.fail("a");
    CHECK(s.count == 0 && (s.stalled() == Names{"item-a"}));
}

void test_a_task_name_with_a_slash_or_none_ends_nothing() {
    // "f/1/g" could name a grandchild's path (main/f/1/g/1), so it ties no item.
    Session s;
    s.call("x", "f/1/g");
    s.child("g", "accepted", "item/started", "main/f/1/g/1");
    s.fail("x", "f/1/g");
    CHECK(s.count == 1 && s.stalled().empty());
    s.feed(notify("item/started", R"({"itemId":"call-y","kind":"toolCall","tool":"subagent_spawn",)"
                                  R"("status":"inProgress","args":"{\"role\":\"worker\"}"})"));
    s.child("y", "accepted", "item/started", "main/y/1");
    s.feed(notify("item/completed", R"({"itemId":"call-y","kind":"toolCall","tool":"subagent_spawn",)"
                                    R"("status":"failed","failureReason":"background task failed: timeout"})"));
    CHECK(s.count == 2 && s.stalled().empty());
}

void test_open_calls_hold_only_their_own_items_and_drop_at_turn_end() {
    Session s;
    s.call("a");
    s.call("b");
    s.child("c", "accepted", "item/started");
    s.child("a", "accepted", "item/started");
    CHECK(s.spawns().calls().at("call-a").items == Names{"item-a"});
    CHECK(s.spawns().calls().at("call-b").items.empty());
    s.turn_ends();  // their completions never came
    CHECK(s.spawns().calls().empty() && s.spawns().tied().empty() && s.spawns().named().empty());
    // Both dropped, and a's item came: b may still report one. c's item came with no call of its name (none here).
    CHECK((s.spawns().owing() == Owing{{"b", 1}, {"c", -1}}));
    s.fail("a");  // a completion after the turn's end ends nothing
    CHECK(s.stalled().empty() && s.count == 2);
}

void test_only_a_failed_call_ends_and_only_the_item_it_plainly_made() {
    // A spawn that succeeds ends nothing, though its item is still accepted when the call completes.
    Session s;
    s.call("a");
    s.child("a", "accepted", "item/started");
    s.succeed("a");
    CHECK(s.count == 1 && s.stalled().empty());
    // An item of another task_name in the window, or one that started before the call, is not its.
    s.child("c", "accepted", "item/started");
    s.call("b");
    s.child("d", "accepted", "item/started");
    s.fail("b");
    CHECK(s.count == 3 && s.stalled().empty());
    // One already running when the call fails is no spawn that never started.
    s.call("e");
    s.child("e", "accepted", "item/started");
    s.child("e", "running");
    s.fail("e");
    CHECK(s.count == 4 && s.stalled().empty());
    // A child's own child (main/f/1/g/1) is not main/<task_name>/<n>.
    s.call("f");
    s.child("g", "accepted", "item/started", "main/f/1/g/1");
    s.fail("f");
    CHECK(s.count == 5 && s.stalled().empty());
}

void test_a_stalled_child_that_ends_leaves_nothing() {
    Session s;
    s.spawn_failed("b");
    s.child("b", "closed");
    CHECK(s.adapter.active_child_ids().empty() && s.stalled().empty() && s.spawns().waiting().empty());
    CHECK(s.count == 0);
}

// --- the stuck line (v1 test_spawn_slots.Stuck)

JsonValue conflict_item(const char* where = "failureReason", const char* status = "failed",
                        const char* tool = "subagent_spawn", const char* extra = "") {
    const std::string text = (std::string(where) == "failureReason" ? "" : "tool failed: ") + kConflictText;
    const std::string line = std::string(R"({"kind":"toolCall","itemId":"spawn-x","tool":)") + js(tool) +
                             R"(,"callId":"call_9","status":)" + js(status) +
                             R"(,"args":"{\"task_name\":\"x\"}",)" + js(where) + ":" + js(text) + extra + "}";
    JsonValue v;
    CHECK(parse_json(line, v).is_ok());
    return v;
}

void test_only_a_failed_spawn_carries_the_conflict() {
    CHECK(muse_spawn_conflicted("item/completed", conflict_item()));
    CHECK(muse_spawn_conflicted("item/completed", conflict_item("visibleOutput")));
    // Another of Muse's sub-agent tools is no spawn: the one trigger is a spawn that failed.
    CHECK(!muse_spawn_conflicted("item/completed", conflict_item("failureReason", "failed", "subagent_send_message")));
    // A child's answer that quotes the words is no failure of this session's.
    CHECK(!muse_spawn_conflicted("item/completed", conflict_item("visibleOutput", "completed")));
    // The failure's reason is Muse's own word: an output that quotes the words beside another reason is not it.
    CHECK(!muse_spawn_conflicted("item/completed",
                                 conflict_item("visibleOutput", "failed", "subagent_spawn",
                                               R"(,"failureReason":"background task failed: timeout")")));
    // Another tool's failure is the AI's own work: a shell command that greps a log holding the words.
    CHECK(!muse_spawn_conflicted("item/completed", conflict_item("visibleOutput", "failed", "project_shell")));
    CHECK(!muse_spawn_conflicted("item/completed", conflict_item("failureReason", "failed", "project_shell")));
    CHECK(!muse_spawn_conflicted("item/updated", conflict_item()));
    // Fields that are no text raise nothing; a reason that is no text leaves the output to say it.
    JsonValue v;
    CHECK(parse_json(R"({"kind":"toolCall","itemId":"s","tool":"subagent_spawn","status":"failed",)"
                     R"("failureReason":{"words":"owner attempt predecessor conflicts with the durable admission"},)"
                     R"("visibleOutput":7})",
                     v)
              .is_ok());
    CHECK(!muse_spawn_conflicted("item/completed", v));
    CHECK(!muse_spawn_conflicted("item/completed", JsonValue()));
}

void test_a_stalled_child_holds_back_no_wake() {
    // The last running child ends between turns: it is the last, whatever a failed spawn left behind. Its count wakes
    // nobody: Muse begins a turn itself to give the AI the result (harness_own_turn.cpp).
    std::vector<proto::DriverMessage> events;
    Session s;
    s.spawn_failed("a");
    CHECK(s.stalled().size() == 1);
    s.child("live", "running", "item/started");
    s.turn = 0;
    CHECK(s.adapter.feed_vendor_line(
              notify("item/completed", R"({"itemId":"item-live","kind":"subagent","controlStatus":"closed"})"), 0, events)
              .is_ok());
    CHECK(events.size() == 1);
    const auto* left = std::get_if<proto::ChildAgents>(&events.front());
    CHECK(left && left->count == 0 && !left->wake_required);
}

void test_the_conflict_owes_the_line_once_a_host() {
    Session s;
    s.spawn_failed("a");
    CHECK(s.spawns().stuck() == MuseSpawns::Stuck::Owed);
    s.spawn_failed("b");  // a later failure owes nothing more: the line is owed already
    CHECK(s.spawns().stuck() == MuseSpawns::Stuck::Owed);
    s.told();
    CHECK(s.spawns().stuck() == MuseSpawns::Stuck::Said);
    s.spawn_failed("c");
    s.fail("d");  // a failure of a call never seen open still says the session is stuck: still said, once
    CHECK(s.spawns().stuck() == MuseSpawns::Stuck::Said);
}

void test_a_conflict_needs_no_item_id() {
    // v1's conflicted reads no itemId: a failed spawn with none still says the session is stuck.
    Session s;
    s.feed(notify("item/completed", R"({"kind":"toolCall","tool":"subagent_spawn","status":"failed",)"
                                    R"("failureReason":)" + js(kConflictText) + "}"));
    CHECK(s.spawns().stuck() == MuseSpawns::Stuck::Owed);
}

void test_a_new_host_owes_it_again_only_when_a_spawn_fails_on_it() {
    // What a host saw of a stuck session is that host's: the session manager makes a new adapter for a new driver. A
    // line still owed is lost with its host; the next host's first such failure owes it again.
    Session s;
    s.spawn_failed("a");
    CHECK(s.spawns().stuck() == MuseSpawns::Stuck::Owed);
    Session next;
    CHECK(next.spawns().stuck() == MuseSpawns::Stuck::No);
    next.child("z", "running", "item/started");
    next.fail("y", "", "background task failed: root_capacity_exhausted");
    CHECK(next.spawns().stuck() == MuseSpawns::Stuck::No);
    next.spawn_failed("b");
    CHECK(next.spawns().stuck() == MuseSpawns::Stuck::Owed);
}

void test_a_failed_shell_command_that_prints_the_words_does_nothing() {
    // A grep of a log holding the words, exiting non-zero: a healthy session must not be told to stop spawning.
    Session s;
    s.feed(notify("item/completed", R"({"kind":"toolCall","itemId":"sh","tool":"project_shell","status":"failed",)"
                                    R"("visibleOutput":)" + js("tool failed: " + kConflictText) + "}"));
    s.feed(notify("item/completed", R"({"kind":"toolCall","itemId":"sm","tool":"subagent_send_message",)"
                                    R"("status":"failed","failureReason":)" + js(kConflictText) + "}"));
    s.call("ok");
    s.feed(notify("item/completed", s.call_item("ok", "", "completed", R"(,"visibleOutput":)" + js(kConflictText))));
    CHECK(s.spawns().stuck() == MuseSpawns::Stuck::No);
}

void test_a_disowned_child_leaves_the_count_and_the_labels() {
    // models/SpawnSlots.tla Disown; v1 backends.py MuseAgents.update and spawn_slots.py SpawnSlots.update (v1
    // test_muse_counts_no_child_it_answers_target_missing_for): the child Muse no longer knows leaves the shown
    // holders and the count, so its slot is free for a replacement.
    Session s;
    s.begin();
    s.child("a", "running", "item/started");
    s.child("b", "running", "item/started");
    CHECK(s.count == 2);
    s.disowned("b");
    CHECK(s.count == 1);  // gone is counted nowhere
    CHECK((s.labels == std::vector<std::string>{"main/a/1"}));  // hidden from the readout
    CHECK((s.spawns().gone() == Names{"item-b"}));
    CHECK((s.adapter.active_child_ids() == std::vector<std::string>{"item-a"}));
}

void test_a_disowned_childs_end_frees_nothing() {
    // v1 spawn_slots.update + models/SpawnSlots.tla Free (which needs held): the disown already left the count, so
    // an end of a child no longer held frees no slot and raises no free line: gone is freed by no end, only by a
    // new host.
    Session s;
    s.begin();
    s.child("a", "running", "item/started");
    s.disowned("a");
    CHECK(s.count == 0);
    s.child("a", "resultReady");
    CHECK(s.count == 0 && (s.spawns().gone() == Names{"item-a"}));
    CHECK(s.labels.empty());
}

void test_gone_survives_the_turns_end() {
    // models/SpawnSlots.tla Finish leaves held and gone: a turn's end releases no gone child; a new holder beside it
    // takes the only slot in use.
    Session s;
    s.begin();
    s.child("a", "running", "item/started");
    s.disowned("a");
    s.turn_ends();
    CHECK(s.spawns().gone() == Names{"item-a"});
    s.child("b", "running", "item/started");
    CHECK(s.count == 1);  // the gone child takes no slot beside the new holder
    CHECK((s.labels == std::vector<std::string>{"main/b/1"}));
}

void test_a_normal_end_frees_its_slot() {
    // v1 MUSE_ENDED (resultReady, closed): a held child's end frees its slot at once.
    Session s;
    s.begin();
    s.child("a", "running", "item/started");
    s.child("b", "running", "item/started");
    s.child("a", "resultReady");
    CHECK(s.count == 1);
    CHECK((s.labels == std::vector<std::string>{"main/b/1"}));
    CHECK(s.spawns().gone().empty());
}

void test_a_child_sessions_failed_call_disowns_nothing() {
    // v1 reads only the root session's notifications (backends.py muse_turn/muse_idle skip any other sessionId): a
    // failed sub-agent tool call on a child session names none of the root's children, so the root's child stays
    // counted and shown.
    Session s;
    s.begin();
    s.child("a", "running", "item/started");
    s.disowned("a", "target_missing", "child-session");
    CHECK(s.count == 1 && s.spawns().gone().empty());
    CHECK((s.labels == std::vector<std::string>{"main/a/1"}));
    CHECK((s.adapter.active_child_ids() == std::vector<std::string>{"item-a"}));
    // The same answer on the root's own session disowns it.
    s.disowned("a");
    CHECK(s.count == 0 && (s.spawns().gone() == Names{"item-a"}));
    CHECK(s.labels.empty());
}

void test_a_disown_of_nothing_counted_changes_nothing() {
    // models/SpawnSlots.tla Disown needs held: a target_missing for a call the driver never counted, or for a child
    // whose end already freed it, moves nothing to gone.
    Session s;
    s.begin();
    s.child("a", "running", "item/started");
    s.disowned("ghost");
    CHECK(s.count == 1 && s.spawns().gone().empty());
    CHECK((s.labels == std::vector<std::string>{"main/a/1"}));
    s.child("a", "resultReady");
    s.disowned("a");
    CHECK(s.count == 0 && s.spawns().gone().empty());
}

void test_only_a_failed_non_spawn_call_saying_target_missing_disowns() {
    // v1 spawn_slots.disowned + _says_missing: only a failed non-spawn sub-agent tool call saying target_missing, as
    // a whole value or (a reason's) word, disowns; a spawn names no child, and any other failure says nothing.
    Session s;
    s.begin();
    s.child("a", "running", "item/started");
    s.disowned("a", "boom");  // failed, names the child, says nothing of target_missing
    CHECK(s.count == 1 && s.spawns().gone().empty());
    s.feed(notify("item/completed", s.call_item("c", "", "failed",
                                                R"(,"failureReason":)" + js("wrap target_missing words") +
                                                    R"(,"visibleOutput":)" + js("target_missing"))));
    CHECK(s.count == 1 && s.spawns().gone().empty());  // a spawn names no child of its own
    s.feed(notify("item/completed",
                  R"({"itemId":"call-ok","kind":"toolCall","tool":"subagent_status","status":"completed",)"
                  R"("args":)" + js(R"({"subagent_id":"subagent-a"})") +
                  R"(,"visibleOutput":)" + js("target_missing") + "}"));
    CHECK(s.count == 1 && s.spawns().gone().empty());  // an answer that did not fail says nothing
    s.disowned("a", "wrap target_missing words");  // a reason's word is enough, as in v1
    CHECK(s.count == 0 && (s.spawns().gone() == Names{"item-a"}));
}

void test_the_faults_the_walk_plants() {
    MuseSpawns::Faults twice;
    twice.every_conflict = true;
    Session s;
    s.adapter.set_muse_spawn_faults(twice);
    s.spawn_failed("a");
    s.told();
    s.spawn_failed("b");
    CHECK(s.spawns().stuck() == MuseSpawns::Stuck::Owed);  // owed again: what WMuseSpawnsTwice rejects
    MuseSpawns::Faults unseen;
    unseen.owed_at_start = true;
    CHECK(MuseSpawns(unseen).stuck() == MuseSpawns::Stuck::Owed);  // what WMuseSpawnsUnseen rejects
}

} // namespace

int main() {
    std::printf("Running app_drivers muse_spawns tests:\n");
    test_a_failed_spawn_ends_its_item_at_once();
    test_a_failed_spawns_item_comes_back_only_when_its_status_changes();
    test_an_item_with_no_control_status_never_waits_or_stalls();
    test_a_status_that_is_no_text_ends_the_item_and_raises_nothing();
    test_two_items_of_the_same_task_name_in_the_window_end_neither();
    test_a_failed_call_with_no_item_beside_a_same_name_sibling_ends_nothing();
    test_three_calls_of_one_task_name_open_at_once_end_nothing();
    test_a_third_call_after_a_tied_pair_ended_is_tied_too();
    test_a_childs_item_that_starts_late_inside_a_later_call_of_its_name_is_not_ended();
    test_a_childs_item_late_in_the_next_turn_is_not_ended();
    test_a_tied_pair_that_reported_both_items_releases_its_name();
    test_a_late_item_releases_its_name_when_it_comes();
    test_an_item_first_seen_on_an_update_joins_no_window();
    test_a_call_after_one_that_had_its_own_item_is_not_tied();
    test_a_childs_item_started_twice_is_one_item_and_joins_no_later_call();
    test_a_calls_item_started_twice_keeps_its_window_and_ties_nothing();
    test_a_task_name_with_a_slash_or_none_ends_nothing();
    test_open_calls_hold_only_their_own_items_and_drop_at_turn_end();
    test_only_a_failed_call_ends_and_only_the_item_it_plainly_made();
    test_a_stalled_child_that_ends_leaves_nothing();
    test_a_disowned_child_leaves_the_count_and_the_labels();
    test_a_disowned_childs_end_frees_nothing();
    test_gone_survives_the_turns_end();
    test_a_normal_end_frees_its_slot();
    test_a_child_sessions_failed_call_disowns_nothing();
    test_a_disown_of_nothing_counted_changes_nothing();
    test_only_a_failed_non_spawn_call_saying_target_missing_disowns();
    test_only_a_failed_spawn_carries_the_conflict();
    test_a_stalled_child_holds_back_no_wake();
    test_the_conflict_owes_the_line_once_a_host();
    test_a_conflict_needs_no_item_id();
    test_a_new_host_owes_it_again_only_when_a_spawn_fails_on_it();
    test_a_failed_shell_command_that_prints_the_words_does_nothing();
    test_the_faults_the_walk_plants();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
