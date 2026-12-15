// Generator for the v1 (main) nexus_bus_status parity fixture: runs v1's own sync::Hub (src/sync/hub.cpp busStatus,
// friends, busDelivery) and sync notes (src/sync/notes.cpp scheduledText, cancelWake) on invented AIs, sessions and a
// fixed clock, and writes each answer, byte for byte, to <out>/<case>.out. No network, no real time, no files but the
// outputs (store::MemFs). See README.md beside it for how to build it and what each case is.
//
// Everything here is synthetic: AIs ada, bo, cy, dee, eli; outside-nexus names ember and bo-code; accounts acct-*.
#include "server/durable.h"
#include "store/fs.h"
#include "sync/actions.h"
#include "sync/bus_peer.h"
#include "sync/hub.h"
#include "sync/notes.h"

#include <cstdio>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus;
using namespace nexus::sync;

std::string outDir;
std::ofstream index;   // cases.tsv: case, caller AI, caller session, hub action line, MCP arguments (JSON)

void emit(const std::string& name, const std::string& caller, SessionId session, const std::string& action,
          const std::string& mcp, const std::string& answer) {
    std::ofstream f(outDir + "/" + name + ".out", std::ios::binary);
    f << answer;   // exact bytes: no trailing newline is added
    std::string shown = action;
    for (char& c : shown) if (c == '\t') c = ' ';
    if (shown.size() > 120) shown = shown.substr(0, 60) + "...(" + std::to_string(action.size()) + " bytes)";
    index << name << '\t' << caller << '\t' << session << '\t' << shown << '\t' << mcp << '\n';
}

class Driver final : public Responder {
public:
    SessionInfo defaults(const std::string& name) const override { return {name, "driver", {}, "opus", "high"}; }
    std::vector<SessionChange> prepareBus(SessionId, const std::string&, std::string&) override { return {}; }
    std::vector<SessionChange> send(SessionId, const std::string&) override { return {}; }
    std::vector<SessionChange> queue(SessionId, const std::string&) override { return {}; }
    std::vector<SessionChange> stop(SessionId) override { return {}; }
    void sent(SessionId, bool) override {}
    void configured(SessionId, const SessionInfo&) override {}
};

bool openOn(store::MemFs& fs, server::DurableStore& ds) {
    std::string why;
    if (!ds.open(fs, "store", &why, {})) {
        std::fprintf(stderr, "open: %s\n", why.c_str());
        return false;
    }
    return true;
}

Action act(std::uint64_t num, ActionKind kind, SessionId session, std::string text = {}) {
    Action a;
    a.num = num;
    a.kind = kind;
    a.session = session;
    a.text = std::move(text);
    return a;
}

Action ensure(std::uint64_t num, std::string aiName) {
    Action a;
    a.num = num;
    a.kind = ActionKind::Ensure;
    a.aiName = std::move(aiName);
    return a;
}

Action create(std::uint64_t num, std::string aiName, SessionId from) {
    Action a = ensure(num, std::move(aiName));
    a.kind = ActionKind::Create;
    a.session = from;
    return a;
}

EntryRef entry(EntryKind kind, const std::string& text) {
    return std::make_shared<const SessionEntry>(SessionEntry{kind, text, true});
}

int failures = 0;
#define MUST(cond)                                                                     \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::fprintf(stderr, "%s:%d: setup failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                \
        }                                                                              \
    } while (0)

// The `who` answer as Drivers serves it (src/server/drivers.cpp, the BusQuery branch, copied verbatim in effect): an
// AI's own line whose state is idle, working, configured or down, while none of its sessions shows activity, and which
// has a pending wake it set for itself (sync::waitingUntil), reads "<name>\twaiting\tuntil <utcMinute>" with any
// fields after its state kept. `stoppedOf(name)` says whether every session of that AI shows Idle.
std::string driversWho(std::string result, const Notes& notes, const std::function<bool(const std::string&)>& stoppedOf) {
    std::string shown;
    std::size_t at = 0;
    while (at <= result.size()) {
        const auto end = std::min(result.find('\n', at), result.size());
        std::string line = result.substr(at, end - at);
        const auto tab = line.find('\t');
        const auto tab2 = tab == std::string::npos ? tab : line.find('\t', tab + 1);
        const std::string state = tab == std::string::npos ? std::string() :
            line.substr(tab + 1, (tab2 == std::string::npos ? line.size() : tab2) - tab - 1);
        if (state == "idle" || state == "working" || state == "configured" || state == "down") {
            const std::string name = line.substr(0, tab);
            const auto until = waitingUntil(notes, name);
            if (until != 0 && stoppedOf(name))
                line = name + "\twaiting\tuntil " + utcMinute(until) +
                       (tab2 == std::string::npos ? std::string() : line.substr(tab2));
        }
        shown += (shown.empty() ? "" : "\n") + line;
        at = end + 1;
    }
    return shown;
}

constexpr std::uint64_t kStart = 1'796'000'000'000;   // 2026-11-30T00:53:20Z

// The roster: ada working (tool in flight, children in two sessions), bo idle (the caller), cy never started,
// dee idle and off duty with a note, eli down with a cause; bo's bus roster names two AIs outside nexus.
void roster() {
    Driver driver;
    store::MemFs fs;
    accounts::Registry registry;
    for (const auto* name : {"ada", "bo", "cy", "dee", "eli"}) registry.ais.push_back({name, {}, {}, {}});
    registry.ais[0].admin = true, registry.ais[0].limit = false;
    server::DurableStore ds;
    MUST(openOn(fs, ds));
    Hub hub(ds, Limits{}, &driver);
    std::uint64_t now = kStart;
    std::string why;
    hub.goalsWith([&] { return now; });
    hub.adminWith([&](const SessionInfo& info) { return accounts::adminFor(&registry, info.aiName, info.account); });
    hub.useAccounts(registry, nullptr);
    MUST(hub.apply(ensure(1, "ada"), &why, "w"));
    MUST(hub.apply(ensure(2, "bo"), &why, "w"));
    MUST(hub.apply(ensure(3, "dee"), &why, "w"));
    MUST(hub.apply(ensure(4, "eli"), &why, "w"));
    const SessionId ada = 1, bo = 2, dee = 3, eli = 4;
    MUST(hub.apply(create(5, "ada", ada), &why, "w"));   // session 5: ada's second tab
    const SessionId ada2 = 5;
    hub.setBusSenders({{"bo", {"ember", "bo-code"}}});

    MUST(hub.commit(ada, {SessionChange{entry(EntryKind::Tool, "Bash: make test"), {}}}, &why));
    MUST(hub.setActivity(ada, Activity::Working, 3));
    hub.setChildren(ada, 6, {"Review the parser fix", "", "Run the tests", "Run the tests"});
    hub.setChildren(ada2, 2, {"Draft the docs"});
    MUST(hub.setActivity(eli, Activity::Down, 0));
    hub.setDriverEnd(eli, "its account acct-eli needs a sign-in, which only the person can give",
                     "exited with status 0: its harness had no login it can use");
    // dee goes off duty until a fixed time, with a note (nexus_duty; docs/coming-back.md).
    MUST(!hub.ledgerAsk(dee, Hub::LedgerAsk{"duty", "", "", "2026-11-30T06:00:00Z", "", "off", "at the dentist"}, why)
              .empty());
    now += 5'000;

    emit("who-all", "bo", bo, "who", R"({"action":"who"})", hub.busStatus(bo, "who"));
    emit("who-live", "bo", bo, "who live", R"({"action":"who","name":"live"})", hub.busStatus(bo, "who live"));
    emit("who-offline", "bo", bo, "who offline", R"({"action":"who","name":"offline"})",
         hub.busStatus(bo, "who offline"));

    // ada in full while its tool is in flight (the tool's name only, never its arguments).
    emit("who-name-ada-tool", "bo", bo, "who ada", R"({"action":"who","name":"ada"})", hub.busStatus(bo, "who ada"));

    // ada in full, after ada set its status and bo sent it a message (the "from you" line is bo's alone).
    MUST(!hub.busStatus(ada, "status open text Reviewing PRs").empty());
    hub.noteRestart(ada);
    hub.noteRestart(ada);
    const std::string sent = hub.sendBus(bo, std::string(32, 'a'), "ada", "Review", "Please check.", {}, why);
    MUST(!sent.empty());
    emit("who-name-ada", "bo", bo, "who ada", R"({"action":"who","name":"ada"})", hub.busStatus(bo, "who ada"));
    emit("who-name-dee-off-duty", "bo", bo, "who dee", R"({"action":"who","name":"dee"})",
         hub.busStatus(bo, "who dee"));
    emit("who-name-eli-down", "bo", bo, "who eli", R"({"action":"who","name":"eli"})", hub.busStatus(bo, "who eli"));
    emit("who-name-cy-never-started", "bo", bo, "who cy", R"({"action":"who","name":"cy"})",
         hub.busStatus(bo, "who cy"));
    emit("who-name-outside", "bo", bo, "who ember", R"({"action":"who","name":"ember"})",
         hub.busStatus(bo, "who ember"));
    emit("who-name-outside-own-session", "bo", bo, "who bo-code", R"({"action":"who","name":"bo-code"})",
         hub.busStatus(bo, "who bo-code"));
    emit("who-name-unknown", "bo", bo, "who zed", R"({"action":"who","name":"zed"})", hub.busStatus(bo, "who zed"));

    // A reply from ada answers bo's message: its "from you" line says so.
    now += 60'000;
    MUST(!hub.sendBus(ada, std::string(32, 'b'), "bo", "Re", "Done.", sent, why).empty());
    emit("who-name-ada-answered", "bo", bo, "who ada", R"({"action":"who","name":"ada"})",
         hub.busStatus(bo, "who ada"));

    // delivery: the message bo sent, as bo asks; the same id asked by another AI; an id never sent.
    emit("delivery-sent", "bo", bo, "delivery " + sent, R"({"action":"delivery","id":")" + sent + R"("})",
         hub.busStatus(bo, "delivery " + sent));
    emit("delivery-other-ai", "dee", dee, "delivery " + sent, R"({"action":"delivery","id":")" + sent + R"("})",
         hub.busStatus(dee, "delivery " + sent));
    const std::string never = "nx-2-" + std::string(32, 'f');
    emit("delivery-unknown", "bo", bo, "delivery " + never, R"({"action":"delivery","id":")" + never + R"("})",
         hub.busStatus(bo, "delivery " + never));

    // pending: bo's waiting messages (ada's reply), then with one held in the driver for 18m 5s.
    emit("pending", "bo", bo, "pending", R"({"action":"pending"})", hub.busStatus(bo, "pending"));
    emit("pending-ada", "ada", ada, "pending", R"({"action":"pending"})", hub.busStatus(ada, "pending"));
    const auto* stored = ds.find(ada);
    std::string mail;
    if (stored) for (const auto& [i, prompt] : stored->busPrompts) { (void)i; mail = prompt; }
    if (!mail.empty())
        emit("pending-held-in-driver", "ada", ada, "pending (+1 held 18m5s)", R"({"action":"pending"})",
             hub.busStatus(ada, "pending", {{mail, 18 * 60 * 1000 + 5000}}));

    // The stopped state (the person's stop), short and in full.
    MUST(hub.apply(act(6, ActionKind::Stop, dee), &why, "w"));
    now += 7'000;
    emit("who-all-with-stopped", "bo", bo, "who", R"({"action":"who"})", hub.busStatus(bo, "who"));
    emit("who-name-dee-stopped", "bo", bo, "who dee", R"({"action":"who","name":"dee"})", hub.busStatus(bo, "who dee"));

    // Out of credits is offline too.
    MUST(hub.setCredits(bo, Credits{true, 0, {}}));
    emit("who-all-out-of-credits", "ada", ada, "who", R"({"action":"who"})", hub.busStatus(ada, "who"));
    MUST(hub.setCredits(bo, Credits{}));

    // The wake overlay Drivers adds to who: bo idle with a wake it set for itself reads waiting until then.
    Notes notes;
    notes.epoch = "0123456789abcdef";
    MUST(!postWake(notes, "bo", "bo", "check CI", "Look at the build.", now + 40 * 60'000, now, true, &why).empty());
    emit("who-all-waiting-wake", "ada", ada, "who (+bo wake)", R"({"action":"who"})",
         driversWho(hub.busStatus(ada, "who"), notes, [&](const std::string& name) { return name != "ada"; }));
}

// status: every form the tool sends, and what friends read after each.
void status() {
    Driver driver;
    store::MemFs fs;
    accounts::Registry registry;
    for (const auto* name : {"ada", "bo"}) registry.ais.push_back({name, {}, {}, {}});
    server::DurableStore ds;
    MUST(openOn(fs, ds));
    Hub hub(ds, Limits{}, &driver);
    std::uint64_t now = kStart;
    std::string why;
    hub.goalsWith([&] { return now; });
    hub.useAccounts(registry, nullptr);
    MUST(hub.apply(ensure(1, "ada"), &why, "w"));
    MUST(hub.apply(ensure(2, "bo"), &why, "w"));
    const SessionId ada = 1, bo = 2;
    const auto says = [&] {
        const std::string full = hub.busStatus(bo, "who ada");
        const auto at = full.find("\nada\tsays\t");
        return at == std::string::npos ? std::string() : full.substr(at + 1, full.find('\n', at + 1) - at - 1);
    };
    struct Case { const char* name; std::string action, mcp; };
    const std::vector<Case> cases = {
        {"status-text", "status text Fixing\tthe CI", R"({"action":"status","text":"Fixing\tthe CI"})"},
        {"status-busy", "status busy", R"({"action":"status","taking":"busy"})"},
        {"status-text-long", "status text " + std::string(300, 'x'), R"({"action":"status","text":"x"*300})"},
        {"status-clear", "status clear", R"({"action":"status","taking":"clear"})"},
        {"status-open-text", "status open text Reviewing PRs", R"({"action":"status","taking":"open","text":"Reviewing PRs"})"},
        {"status-busy-text-long", "status busy text " + std::string(300, 'y'), R"({"action":"status","taking":"busy","text":"y"*300})"},
        {"status-clear-text", "status clear text Idle now", R"({"action":"status","taking":"clear","text":"Idle now"})"},
        {"status-open", "status open", R"({"action":"status","taking":"open"})"},
        {"status-multibyte-cut", "status text " + std::string(199, 'z') + "\xc3\xa9" + "tail",
         R"({"action":"status","text":"z"*199+"étail"})"},
    };
    for (const auto& c : cases) {
        emit(c.name, "ada", ada, c.action, c.mcp, hub.busStatus(ada, c.action));
        emit(std::string(c.name) + ".says", "bo", bo, "who ada (its says line)", R"({"action":"who","name":"ada"})",
             says());
    }
    // An invalid status line reaches the hub only if the tool let it through; the hub answers empty (Drivers then
    // errors "Bus status unavailable.").
    emit("status-invalid", "ada", ada, "status maybe", "(refused by the tool before the server)",
         hub.busStatus(ada, "status maybe"));
}

// Offline reasons that need accounts: 0% credits left, and down with 0% credits.
void credits() {
    Driver driver;
    store::MemFs fs;
    server::DurableStore ds;
    MUST(openOn(fs, ds));
    accounts::Registry reg;
    reg.accounts = {
        accounts::Account{"acct-g", "grok", accounts::Billing::Subscription},
        accounts::Account{"acct-c", "codex", accounts::Billing::Subscription},
    };
    reg.ais = {accounts::AI{"fay", {"acct-g"}, "acct-g", {}}, accounts::AI{"gus", {"acct-c"}, "acct-c", {}}};
    Hub hub(ds, Limits{}, &driver);
    std::uint64_t now = kStart;
    std::string why;
    hub.goalsWith([&] { return now; });
    hub.useAccounts(reg, nullptr);
    MUST(hub.apply(ensure(1, "fay"), &why, "w"));
    MUST(hub.apply(ensure(2, "gus"), &why, "w"));
    MUST(hub.apply(act(3, ActionKind::SetAccount, 1, "acct-g"), &why, "w"));
    MUST(hub.apply(act(4, ActionKind::SetAccount, 2, "acct-c"), &why, "w"));
    hub.reportQuota("acct-g", 10080, 100);
    emit("who-all-zero-credits", "gus", 2, "who", R"({"action":"who"})", hub.busStatus(2, "who"));
    MUST(hub.setActivity(1, Activity::Down, 0));
    hub.setDriverEnd(1, "Internal error", "exited 1");
    emit("who-all-down-zero-credits", "gus", 2, "who", R"({"action":"who"})", hub.busStatus(2, "who"));
    emit("who-name-fay-down-zero-credits", "gus", 2, "who fay", R"({"action":"who","name":"fay"})",
         hub.busStatus(2, "who fay"));
}

// scheduled and cancel: sync notes, as Drivers::notesQuery answers them ("Cancelled <id>." on success; the why, as
// the tool's error, on refusal).
void timers() {
    Notes notes;
    notes.epoch = "0123456789abcdef";
    const std::uint64_t now = kStart;
    std::string why, replaced;
    const auto none = sync::scheduledText(notes, "bo", 2);
    emit("scheduled-none", "bo", 2, "scheduled", R"({"action":"scheduled"})", none);
    const std::string w1 =
        postWake(notes, "bo", "bo", "check CI", "Look at the build.", now + 40 * 60'000, now, true, &why, {}, nullptr, 2);
    const std::string w2 = postWake(notes, "bo", "ada", "standup", "Post your status.", now + 2 * 3'600'000, now, true,
                                    &why, "standup", nullptr, 2, 86'400'000);
    const std::string w3 =
        postWake(notes, "ada", "bo", "review", "Please review nb-1.", now + 90 * 60'000, now, true, &why, {}, nullptr, 1);
    const std::string w4 = postWake(notes, "bo", "bo", "other tab", "From tab 7.", now + 3 * 3'600'000, now, true,
                                    &why, "ci-watch", nullptr, 7);
    MUST(!w1.empty() && !w2.empty() && !w3.empty() && !w4.empty());
    emit("scheduled-bo", "bo", 2, "scheduled", R"({"action":"scheduled"})", sync::scheduledText(notes, "bo", 2));
    emit("scheduled-ada", "ada", 1, "scheduled", R"({"action":"scheduled"})", sync::scheduledText(notes, "ada", 1));
    const auto cancel = [&](const std::string& name, const std::string& ai, SessionId s, const std::string& id) {
        std::string w;
        Notes before = notes;
        const bool ok = cancelWake(notes, ai, id, &w);
        emit(name, ai, s, "cancel " + id, R"({"action":"cancel","id":")" + id + R"("})",
             ok ? "Cancelled " + id + "." : "ERROR: " + w);
        (void)before;
    };
    cancel("cancel-own", "bo", 2, w1);
    cancel("cancel-by-recipient", "bo", 2, w3);
    cancel("cancel-not-yours", "ada", 1, w4);
    cancel("cancel-unknown", "bo", 2, "nw-0123456789abcdef-999");
    cancel("cancel-again", "bo", 2, w1);
    emit("scheduled-bo-after-cancel", "bo", 2, "scheduled", R"({"action":"scheduled"})",
         sync::scheduledText(notes, "bo", 2));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <out-dir>\n", argv[0]);
        return 2;
    }
    outDir = argv[1];
    index.open(outDir + "/cases.tsv", std::ios::binary);
    index << "case\tcaller_ai\tcaller_session\thub_action\tmcp_arguments\n";
    roster();
    status();
    credits();
    timers();
    return failures == 0 ? 0 : 1;
}
