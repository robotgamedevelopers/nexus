// End-to-end functional tests for UnifiedServerEngine's outside nova-bus bridge (app/engine/outside_bus.{h,cpp}):
// - Point (c): copied-state / non-installed server and import_held_ start zero nova-bus hooks
// - nova-config friend list --json roster & no_sandbox / bus_owner inbox ownership rule
// - Supervised nova-bus hook -> nexus-engine bus-deliver <sock>: anti-spoof wall, stream-held Retry on stopped/off-duty
//   visible in pending & who, turn delivery once resumed, and crash/replay deduplication
// - Crash-safe at-most-once outbound nexus_bus_send: bare --as <ai>, --re <outside_id>, nx-... reply refusal,
//   timeout -> Unknown (never resent), and crash during Sending -> recovered Unknown + sender notice
//
// Zero real Redis or Postgres: uses mock scripts inside the test's scratch directory.
#include "app/broker/json.h"
#include "app/drivers/child_process.h"
#include "app/engine/engine.h"
#include "app/engine/import_hold.h"
#include "app/engine/outside_bus.h"
#include "app/tests/claude_token_fixture.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace store = nexus::app::store;
namespace cp = nexus::core::platform;
namespace fs = std::filesystem;

namespace {

void write_file(const fs::path& p, const std::string& text, bool executable = false) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    CHECK(static_cast<bool>(out.flush()));
    out.close();
#if !defined(_WIN32)
    if (executable) CHECK(::chmod(p.c_str(), 0700) == 0);
#endif
}

std::string read_file(const fs::path& p) {
    if (!fs::exists(p)) return {};
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::size_t count_lines(const fs::path& p) {
    const std::string s = read_file(p);
    std::size_t n = 0;
    for (char c : s) {
        if (c == '\n') ++n;
    }
    return n;
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::string make_mcp_call(const std::string& tool, const std::vector<std::pair<std::string, std::string>>& args) {
    static int next_id = 1;
    broker::JsonValue fields = broker::JsonValue::make_object();
    for (const auto& kv : args) fields.set(kv.first, broker::JsonValue::make_string(kv.second));
    return "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(next_id++) + ",\"method\":\"tools/call\",\"params\":{\"name\":\"" +
           tool + "\",\"arguments\":" + broker::dump_json(fields) + "}}";
}

std::string extract_mcp_text(const std::string& reply) {
    broker::JsonValue doc;
    std::string why, text;
    if (!broker::parse_json(reply, doc, why)) return "not JSON: " + reply;
    const broker::JsonValue* result = doc.find("result");
    const broker::JsonValue* content = result != nullptr ? result->find("content") : nullptr;
    if (content == nullptr || !content->is_array() || content->array_val.empty()) return "no result: " + reply;
    (void)content->array_val[0].get_string("text", text);
    return text;
}

const char* const kFakeNovaBusPy = R"PY(#!/usr/bin/env python3
import os, signal, subprocess, sys, time
from pathlib import Path

root = Path(__file__).resolve().parent.parent
args = sys.argv[1:]

if args and args[0] == "hook":
    ai = ""
    exec_cmd = ""
    i = 1
    while i < len(args):
        if args[i] == "--as" and i + 1 < len(args):
            ai = args[i + 1]
            i += 2
        elif args[i] == "--exec" and i + 1 < len(args):
            exec_cmd = args[i + 1]
            i += 2
        else:
            i += 1
    with open(root / "hook-starts.log", "a", encoding="utf-8") as f:
        f.write(f"{ai}|{' '.join(args)}|{os.environ.get('NOVA_BUS_REDIS','')}\n")
    sys.stdout.write(f"HOOK OK name={ai}\n")
    sys.stdout.flush()
    stop = False
    def on_term(signum, frame):
        global stop
        stop = True
    signal.signal(signal.SIGTERM, on_term)
    signal.signal(signal.SIGINT, on_term)
    qdir = root / f"queue-{ai}"
    qdir.mkdir(parents=True, exist_ok=True)
    while not stop:
        items = sorted(p for p in qdir.iterdir() if p.suffix == ".tsv")
        for item in items:
            if stop:
                break
            data = item.read_bytes()
            item.unlink()
            proc = subprocess.run(["/bin/sh", "-c", exec_cmd], input=data)
            with open(root / f"deliveries-{ai}.log", "a", encoding="utf-8") as f:
                f.write(f"{item.stem}:{proc.returncode}\n")
        time.sleep(0.02)
    sys.exit(0)

if args and args[0] == "send":
    body = sys.stdin.read()
    with open(root / "send-calls.log", "a", encoding="utf-8") as f:
        f.write(f"ARGS={'|'.join(args)}|REDIS={os.environ.get('NOVA_BUS_REDIS','')}|BODY={body.strip()}\n")
    to = ""
    subj = ""
    for idx, tok in enumerate(args):
        if tok == "--to" and idx + 1 < len(args):
            to = args[idx + 1]
        if tok == "--" and idx + 1 < len(args):
            subj = args[idx + 1]
    if "SLOW_TIMEOUT" in subj:
        time.sleep(4.0)
    if "REFUSE_ME" in subj:
        sys.stderr.write("nova-bus: recipient stream rejected\n")
        sys.exit(2)
    sys.stdout.write(f"{to} 1796000060000-0\n")
    sys.exit(0)

sys.exit(2)
)PY";

const char* const kFakeNovaSprintPy = R"PY(#!/usr/bin/env python3
import json, os, sys
from pathlib import Path

root = Path(__file__).resolve().parent.parent
db_path = root / "sprint-db.json"
args = sys.argv[1:]

with open(root / "sprint-calls.log", "a", encoding="utf-8") as f:
    f.write(f"ARGS={'|'.join(args)}|AS_ENV={os.environ.get('NOVA_SPRINT_AS','')}|OWNER={os.environ.get('NOVA_SPRINT_BUS_OWNER','')}\n")

# nova-sprint show takes NO --json flag! Fail hard if --json is ever passed.
if "--json" in args:
    sys.stderr.write("unknown flag: --json\n")
    sys.exit(99)

def load_db():
    if not db_path.exists():
        return {"rows": {}, "cards": {}}
    return json.loads(db_path.read_text(encoding="utf-8"))

def save_db(db):
    tmp = db_path.with_suffix(".tmp")
    tmp.write_text(json.dumps(db, indent=2) + "\n", encoding="utf-8")
    tmp.replace(db_path)

as_ai = ""
for i, tok in enumerate(args):
    if tok == "--as" and i + 1 < len(args):
        as_ai = args[i + 1]

if args and args[0] == "show":
    target = args[1] if len(args) > 1 and not args[1].startswith("-") else ""
    db = load_db()
    if target in db.get("rows", {}):
        row = db["rows"][target]
        sys.stdout.write(f"sprint: epoch 1 row {target}\n")
        sys.stdout.write(json.dumps(row, indent=2) + "\n")
        sys.stdout.write("next: nova-sprint next\n")
        sys.exit(0)
    if target in db.get("cards", {}):
        card = db["cards"][target]
        sys.stdout.write(f"sprint: epoch 1 card {target}\n")
        sys.stdout.write(json.dumps(card, indent=2) + "\n")
        sys.stdout.write("next: nova-sprint land\n")
        sys.exit(0)
    sys.stderr.write(f"not found: {target}\n")
    sys.exit(1)

if args and args[0] == "hook":
    role = ""
    for i, tok in enumerate(args):
        if tok == "--role" and i + 1 < len(args):
            role = args[i + 1]
    db = load_db()
    row = db.setdefault("rows", {}).setdefault(as_ai, {"name": as_ai, "role": "", "session": "", "hand": []})
    row["role"] = role
    row["session"] = "rehooked-session"
    save_db(db)
    sys.stdout.write(f"hooked {as_ai} as {role}\n")
    sys.exit(0)

if args and args[0] == "wake":
    raw = sys.stdin.read().rstrip("\r\n")
    parts = raw.split("\t", 4)
    if len(parts) != 5:
        sys.exit(2)
    msg_id, sender, rep, subj, esc_body = parts
    body = esc_body.replace("\\n", "\n").replace("\\t", "\t").replace("\\r", "\r").replace("\\\\", "\\")
    db = load_db()
    out_lines = []
    for line in body.split("\n"):
        if line.startswith("DEAL "):
            tok = line[5:].strip().split()[0]
            card_id = tok.split("@")[0]
            card = db.setdefault("cards", {}).setdefault(card_id, {"id": card_id, "state": "open", "of": "", "brief": f"Brief for {card_id}"})
            card["state"] = "assigned"
            card["of"] = as_ai
            row = db.setdefault("rows", {}).setdefault(as_ai, {"name": as_ai, "role": "worker", "session": "s1", "hand": []})
            if card_id not in row.setdefault("hand", []):
                row["hand"].append(card_id)
            out_lines.append(f"TAKEN {card_id} — {card.get('brief', 'work brief')}")
        else:
            out_lines.append(line)
    save_db(db)
    new_esc = "\n".join(out_lines).replace("\\", "\\\\").replace("\t", "\\t").replace("\r", "\\r").replace("\n", "\\n")
    sys.stdout.write(f"{msg_id}\tsprint\t{rep}\t{subj}\t{new_esc}\n")
    sys.exit(0)

if args and args[0] == "release":
    card_id = args[1] if len(args) > 1 else ""
    db = load_db()
    if card_id in db.get("cards", {}):
        db["cards"][card_id]["state"] = "open"
        db["cards"][card_id]["of"] = ""
    if as_ai in db.get("rows", {}):
        hand = db["rows"][as_ai].get("hand", [])
        if card_id in hand:
            hand.remove(card_id)
    save_db(db)
    sys.stdout.write(f"released {card_id}\n")
    sys.exit(0)

sys.exit(2)
)PY";

struct BridgeRig {
    fs::path root;
    drivers::MockProcessHost host;

    explicit BridgeRig(const std::string& tag) : root(fs::absolute("outside-bus-" + tag)) {
        (void)cp::remove_tree(root.string());
        fs::create_directories(root / "bin");
        write_file(root / "bin" / "fake-nova-bus", kFakeNovaBusPy, /*executable=*/true);
        write_file(root / "bin" / "fake-nova-sprint", kFakeNovaSprintPy, /*executable=*/true);
        init_state_config(root / "state");
    }

    ~BridgeRig() { (void)cp::remove_tree(root.string()); }

    void init_state_config(const fs::path& state_dir) {
        const fs::path conf = state_dir / "nexus-config";
        write_file(conf / "accounts.json",
                   R"({"version":3,"owner":"pat","workspace_org":"example-org",)"
                   R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
        write_file(conf / "ais.json",
                   R"({"version":2,"ais":[{"name":"emma","accounts":["fixture"],"admin":false},)"
                   R"({"name":"rowan","accounts":["fixture"],"admin":true}]})");
        nexus::app::test::store_claude_fixture_tokens(conf);
    }

    engine::EngineConfig make_config(const fs::path& state_dir, bool with_test_helpers) {
        engine::EngineConfig cfg;
        cfg.state_dir = state_dir.string();
        cfg.login_home = (root / "home").string();
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.driver_process_host_override = &host;
        cfg.async_jobs_manual_executor = false;
        cfg.day1_bridge_nova_clis = true;
        fs::create_directories(cfg.login_home);
        if (with_test_helpers) {
            engine::OutsideBusTestHelpers h;
            h.nova_bus_bin = (root / "bin" / "fake-nova-bus").string();
            h.nova_sprint_bin = (root / "bin" / "fake-nova-sprint").string();
            h.bus_deliver_bin = NEXUS_TEST_BUS_DELIVER_BIN;
            h.redis_addr = "127.0.0.1:16379";
            h.outside_peers = {"stella", "emma-code"};
            h.send_deadline_s = 1;
            cfg.outside_bus_test_helpers = std::move(h);
        }
        return cfg;
    }

    void setup_sessions(engine::UnifiedServerEngine& eng, std::uint64_t& emma_sid, std::uint64_t& rowan_sid) {
        emma_sid = 0;
        rowan_sid = 0;
        for (const auto& tab : eng.bus().snapshot().sessions) {
            if (!tab.archived && tab.ai_name == "emma" && emma_sid == 0) emma_sid = tab.id;
            if (!tab.archived && tab.ai_name == "rowan" && rowan_sid == 0) rowan_sid = tab.id;
        }
        CHECK(emma_sid != 0 && rowan_sid != 0);
        for (auto [ai, sid] : {std::pair<const char*, std::uint64_t>{"emma", emma_sid}, {"rowan", rowan_sid}}) {
            drivers::SessionConfig s;
            s.session_id = std::to_string(sid);
            s.ai_name = ai;
            s.harness = drivers::Harness::Claude;
            s.account = "fixture";
            s.binary = "/bin/sh";
            s.model = "claude-test";
            s.account_home = (root / "state" / "harness" / "claude" / ai).string();
            s.project_dir = (root / "work" / ai).string();
            s.include_project_tools = true;
            fs::create_directories(s.account_home);
            fs::create_directories(s.project_dir);
            CHECK(eng.drivers().create_or_update_session(s).is_ok());
            CHECK(eng.drivers().start_driver(s.session_id).is_ok());
        }
    }

    std::string call_sync(engine::UnifiedServerEngine& eng,
                          std::uint64_t sid,
                          const std::string& tool,
                          const std::vector<std::pair<std::string, std::string>>& args) {
        return extract_mcp_text(
            eng.seat_endpoints()->send_virtual_request(std::to_string(sid), /*is_child=*/false, make_mcp_call(tool, args)));
    }

    std::string call_async(engine::UnifiedServerEngine& eng,
                           std::uint64_t sid,
                           const std::string& tool,
                           const std::vector<std::pair<std::string, std::string>>& args) {
        std::mutex mu;
        std::optional<std::string> got;
        const std::string imm = eng.seat_endpoints()->send_virtual_request(
            std::to_string(sid), /*is_child=*/false, make_mcp_call(tool, args), [&](std::string resp) {
                std::lock_guard<std::mutex> lock(mu);
                got = std::move(resp);
            });
        if (!imm.empty()) return extract_mcp_text(imm);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while (std::chrono::steady_clock::now() < deadline) {
            (void)eng.check_async_deadlines(); (void)eng.drain_async_completions();
            (void)eng.tick_bus();
            {
                std::lock_guard<std::mutex> lock(mu);
                if (got.has_value()) return extract_mcp_text(*got);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        return "TIMEOUT waiting for async reply";
    }

    void queue_frame(const std::string& ai,
                     const std::string& seq_tag,
                     const std::string& id,
                     const std::string& from,
                     const std::string& reply_to,
                     const std::string& subject,
                     const std::string& escaped_body) {
        const fs::path q = root / ("queue-" + ai);
        fs::create_directories(q);
        const std::string rep = reply_to.empty() ? "-" : reply_to;
        const fs::path tmp = q / (seq_tag + ".tmp");
        const fs::path dst = q / (seq_tag + ".tsv");
        write_file(tmp, id + "\t" + from + "\t" + rep + "\t" + subject + "\t" + escaped_body + "\n");
        fs::rename(tmp, dst);
    }

    template <typename Pred>
    bool wait_until(engine::UnifiedServerEngine& eng, Pred pred, int timeout_ms = 5000) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            (void)eng.check_async_deadlines(); (void)eng.drain_async_completions();
            (void)eng.tick_bus();
            if (pred()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return pred();
    }
};

void test_roster_json_and_no_sandbox_rule() {
    std::printf("-- test_roster_json_and_no_sandbox_rule\n");
    const std::string json = R"JSON({
        "result": {"status": "ok"},
        "items": [
            {"kind": "friend", "fields": {"name": "emma", "harness": "claude", "enabled": true,
                "startup": {"bus_owner": "nexus-server", "bus_listener": "127.0.0.1:16380", "no_sandbox": false}}},
            {"kind": "friend", "fields": {"name": "rowan", "harness": "claude", "enabled": true,
                "startup": {"bus_owner": "", "no_sandbox": true}}},
            {"kind": "friend", "fields": {"name": "ivy", "harness": "claude", "enabled": true,
                "startup": {"bus_owner": "", "no_sandbox": false}}},
            {"kind": "friend", "fields": {"name": "stella", "harness": "codex", "enabled": true}},
            {"kind": "friend", "fields": {"name": "retired", "harness": "codex", "enabled": false}}
        ]
    })JSON";
    engine::OutsideRosterSnapshot snap;
    std::string why;
    const bool ok = engine::parse_outside_bus_roster_json(
        json, {"emma", "rowan", "ivy"}, {{"emma", "claude"}, {"rowan", "claude"}, {"ivy", "claude"}}, "127.0.0.1:16379",
        snap, why);
    CHECK(ok);
    CHECK(snap.outside_peers == std::set<std::string>{"stella"});
    CHECK(snap.ai_inboxes.count("emma") == 1 && snap.ai_inboxes.at("emma") == "127.0.0.1:16380");
    CHECK(snap.ai_inboxes.count("ivy") == 1 && snap.ai_inboxes.at("ivy") == "127.0.0.1:16379");
    CHECK(snap.ai_inboxes.count("rowan") == 0);  // no_sandbox without bus_owner == "nexus-server" is never hooked!
}

void test_copied_state_and_import_hold_gate() {
    std::printf("-- test_copied_state_and_import_hold_gate\n");
    BridgeRig rig("gate");

    // 1. Populate state_a, plant an import hold record too, then copy state_a to state_copy and open WITHOUT test helpers
    //    (default day1_bridge_nova_clis = true): must start ZERO nova-bus hooks!
    {
        engine::UnifiedServerEngine eng_a(rig.make_config(rig.root / "state", /*with_test_helpers=*/false));
        CHECK(eng_a.open().ok());
        CHECK(!eng_a.outside_bus_live_allowed());
        CHECK(eng_a.outside_bus_runtime() != nullptr && eng_a.outside_bus_runtime()->active_hook_count() == 0);
        eng_a.close();
    }

    fs::copy(rig.root / "state", rig.root / "state-copied", fs::copy_options::recursive);
    {
        auto copy_cfg = rig.make_config(rig.root / "state-copied", /*with_test_helpers=*/false);
        copy_cfg.nova_bin_dir = (rig.root / "bin").string();
        // Also place a symlink named `nova-bus` in `nova_bin_dir` so if the gate ever leaked, it would log to hook-starts.log!
        std::error_code sym_ec;
        fs::create_symlink(rig.root / "bin" / "fake-nova-bus", rig.root / "bin" / "nova-bus", sym_ec);
        engine::UnifiedServerEngine eng_copy(copy_cfg);
        CHECK(eng_copy.open().ok());
        (void)eng_copy.tick_bus();
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        (void)eng_copy.tick_bus();
        CHECK(!eng_copy.outside_bus_live_allowed());
        CHECK(eng_copy.outside_bus_runtime()->active_hook_count() == 0);
        CHECK(count_lines(rig.root / "hook-starts.log") == 0);
        eng_copy.close();
    }

    // 2. Even when outside_bus_test_helpers IS enabled, import_held_ == true starts ZERO hooks until released!
    {
        engine::UnifiedServerEngine seed(rig.make_config(rig.root / "state", /*with_test_helpers=*/false));
        CHECK(seed.open().ok());
        CHECK(seed.store()
                  .transact([&](store::Transaction& tx) {
                      return tx.put(engine::kImportHoldKind, engine::kImportHoldKey, store::Bytes{'1'});
                  })
                  .is_ok());
        seed.close();
    }
    {
        engine::UnifiedServerEngine held_eng(rig.make_config(rig.root / "state", /*with_test_helpers=*/true));
        CHECK(held_eng.open().ok());
        CHECK(held_eng.import_held());
        CHECK(!held_eng.outside_bus_live_allowed());
        (void)held_eng.tick_bus();
        CHECK(held_eng.outside_bus_runtime()->active_hook_count() == 0);
        CHECK(count_lines(rig.root / "hook-starts.log") == 0);

        // Release the import hold by writing `ais-may-start`: next tick_bus() starts the hooks!
        write_file(rig.root / "state" / engine::kImportGoFile, "go\n");
        CHECK(rig.wait_until(held_eng, [&] {
            return !held_eng.import_held() && held_eng.outside_bus_live_allowed() &&
                   held_eng.outside_bus_runtime()->active_hook_count() == 2 &&
                   count_lines(rig.root / "hook-starts.log") >= 2;
        }));
        const std::string hooks_log = read_file(rig.root / "hook-starts.log");
        CHECK(has(hooks_log, "hook --as emma --exec") && !has(hooks_log, "--nexus-server"));
        CHECK(has(hooks_log, "hook --as rowan --exec"));
        held_eng.close();
    }
}

void test_inbound_hook_antispoof_stream_hold_and_turn_open() {
    std::printf("-- test_inbound_hook_antispoof_stream_hold_and_turn_open\n");
    BridgeRig rig("inbound");
    std::uint64_t emma_sid = 0, rowan_sid = 0;

    {
        engine::UnifiedServerEngine eng(rig.make_config(rig.root / "state", /*with_test_helpers=*/true));
        CHECK(eng.open().ok());
        rig.setup_sessions(eng, emma_sid, rowan_sid);
        CHECK(rig.wait_until(eng, [&] { return eng.outside_bus_runtime()->has_active_hook("emma"); }));

        // 1. Spoofed local AI ("rowan") and look-alike ("emma-1") are refused, logged, and acknowledged (exit 0) with 0 turns!
        rig.queue_frame("emma", "01-spoof-local", "1796000040000-0", "rowan", "", "spoofed", "evil");
        rig.queue_frame("emma", "02-spoof-lookalike", "1796000040001-0", "emma-1", "", "spoofed2", "evil2");
        CHECK(rig.wait_until(eng, [&] {
            const std::string d = read_file(rig.root / "deliveries-emma.log");
            return has(d, "01-spoof-local:0\n") && has(d, "02-spoof-lookalike:0\n");
        }));
        CHECK(eng.bus().snapshot().messages.empty());

        // 2. While emma is stopped by the person, stella's message returns exit 1 (unacked on stream!) and shows in pending & who!
        CHECK(eng.bus().stop_by_person("emma").ok);
        rig.queue_frame("emma", "03-while-stopped", "1796000050000-0", "stella", "", "bridge-hello", "hi\\nemma");
        CHECK(rig.wait_until(eng, [&] {
            return has(read_file(rig.root / "deliveries-emma.log"), "03-while-stopped:1\n");
        }));
        CHECK(eng.bus().snapshot().messages.empty());
        const std::string pending = rig.call_sync(eng, emma_sid, "nexus_bus_status", {{"action", "pending"}});
        CHECK(has(pending, "Waiting 1"));
        CHECK(has(pending, "Message from stella on the message bus (id 1796000050000-0)  bridge-hello  (waiting on the message bus)"));
        const std::string who = rig.call_sync(eng, rowan_sid, "nexus_bus_status", {{"action", "who"}, {"name", "emma"}});
        CHECK(has(who, "waiting\t1 messages from other AIs"));
        const std::string who_all = rig.call_sync(eng, emma_sid, "nexus_bus_status", {{"action", "who"}});
        CHECK(has(who_all, "stella\toutside nexus"));

        // 3. Unstop emma -> redelivery exits 0 ('K'), delivers turn with v1 header, and clears stream-waiting!
        CHECK(eng.bus().prompted_by_person("emma").ok);
        rig.queue_frame("emma", "04-redeliver", "1796000050000-0", "stella", "", "bridge-hello", "hi\\nemma");
        CHECK(rig.wait_until(eng, [&] {
            return has(read_file(rig.root / "deliveries-emma.log"), "04-redeliver:0\n");
        }));
        const auto snap_after = eng.bus().snapshot();
        CHECK(snap_after.messages.size() == 1);
        if (!snap_after.messages.empty()) {
            const auto& msg = snap_after.messages.front();
            CHECK(msg.from_ai == "stella" && msg.body == "hi\nemma");
            CHECK(has(msg.prompt, "Message from stella on the message bus (id 1796000050000-0)\nSent: 2026-11-30T00:54:10Z"));
        }
        const std::string pending_after = rig.call_sync(eng, emma_sid, "nexus_bus_status", {{"action", "pending"}});
        CHECK(pending_after == "Waiting 0");
        eng.close();
    }

    // 4. Reopen engine on same state_dir (simulated crash before Redis XACK) and replay 1796000050000-0 -> Duplicate (exit 0, still 1 message)!
    {
        engine::UnifiedServerEngine eng2(rig.make_config(rig.root / "state", /*with_test_helpers=*/true));
        CHECK(eng2.open().ok());
        rig.setup_sessions(eng2, emma_sid, rowan_sid);
        CHECK(rig.wait_until(eng2, [&] { return eng2.outside_bus_runtime()->has_active_hook("emma"); }));
        rig.queue_frame("emma", "05-replay-after-restart", "1796000050000-0", "stella", "", "bridge-hello", "hi\\nemma");
        CHECK(rig.wait_until(eng2, [&] {
            return has(read_file(rig.root / "deliveries-emma.log"), "05-replay-after-restart:0\n");
        }));
        CHECK(eng2.bus().snapshot().messages.size() == 1);
        eng2.close();
    }
}

void test_outbound_at_most_once_and_crash_recovery() {
    std::printf("-- test_outbound_at_most_once_and_crash_recovery\n");
    BridgeRig rig("outbound");
    std::uint64_t emma_sid = 0, rowan_sid = 0;

    {
        engine::UnifiedServerEngine eng(rig.make_config(rig.root / "state", /*with_test_helpers=*/true));
        CHECK(eng.open().ok());
        rig.setup_sessions(eng, emma_sid, rowan_sid);

        // 1. nx-... reply_to on an outside send is refused with v1's exact sentence!
        const std::string bad_re = rig.call_async(
            eng, emma_sid, "nexus_bus_send",
            {{"to", "stella"}, {"subject", "hi"}, {"body", "hello"}, {"reply_to", "nx-1-0123456789abcdef0123456789abcdef"}});
        CHECK(has(bad_re, "Reply to an AI outside nexus with the message bus id of its message, or send without reply_to."));

        // 2. Unlisted outside recipient is refused with v1's exact sentence!
        const std::string unlisted = rig.call_async(
            eng, emma_sid, "nexus_bus_send", {{"to", "stranger"}, {"subject", "hi"}, {"body", "hello"}});
        CHECK(has(unlisted, "stranger is not an AI of this nexus and not in your message bus roster"));

        // 3. Valid send to stella with outside reply_to passes bare --as emma and --re <id>, returning v1's Sent receipt!
        const std::string sent = rig.call_async(
            eng, emma_sid, "nexus_bus_send",
            {{"to", "stella"}, {"subject", "ship-it"}, {"body", "all green"}, {"reply_to", "1796000050000-0"}});
        CHECK(sent == "Sent to stella on the message bus as emma (id 1796000060000-0).");
        const std::string send_log = read_file(rig.root / "send-calls.log");
        CHECK(has(send_log, "ARGS=send|--as|emma|--to|stella|--re|1796000050000-0|--|ship-it|-|REDIS=127.0.0.1:16379|BODY=all green"));
        CHECK(!has(send_log, "--nexus-server"));

        // 4. Timeout -> Unknown ("Not confirmed..."), never retried!
        const std::string cut = rig.call_async(
            eng, emma_sid, "nexus_bus_send",
            {{"to", "stella"}, {"subject", "SLOW_TIMEOUT"}, {"body", "may cut"}});
        CHECK(has(cut, "Not confirmed: nova-bus send did not finish (it ran past 1 s), so the message may or may not have reached stella."));
        CHECK(count_lines(rig.root / "send-calls.log") == 2);

        // 5. Plant an in-flight Sending entry directly in OutsideBridge and close/reopen to simulate a crash mid-send!
        CHECK(eng.outside_bridge()->enqueue(bus::OutboundMail{"crash-key-1", "stella", "emma", "in-flight-subj", "b", {}}, 100).ok);
        CHECK(eng.outside_bridge()->take_one("crash-key-1", 100).has_value());
        eng.close();
    }

    {
        engine::UnifiedServerEngine eng2(rig.make_config(rig.root / "state", /*with_test_helpers=*/true));
        CHECK(eng2.open().ok());
        bus::BridgeState bs;
        CHECK(eng2.outside_bridge()->load(bs).ok);
        CHECK(bs.entries.count("crash-key-1") == 1 && bs.entries.at("crash-key-1").stage == bus::OutboxStage::Unknown);
        CHECK(count_lines(rig.root / "send-calls.log") == 2);  // never resent across crash recovery!
        bool found_notice = false;
        for (const auto& m : eng2.bus().snapshot().messages) {
            if (m.to_ai == "emma" && has(m.subject, "Not confirmed: your message to stella") &&
                has(m.body, "the server stopped while it ran")) {
                found_notice = true;
            }
        }
        CHECK(found_notice);
        eng2.close();
    }
}

void test_sprint_rehook_conditional_on_hook_ok() {
    std::printf("-- test_sprint_rehook_conditional_on_hook_ok\n");
    BridgeRig rig("rehook");
    // emma was hooked in as worker (has non-empty session); rowan was unhooked (empty session).
    write_file(rig.root / "sprint-db.json", R"JSON({
        "rows": {
            "emma": {"name": "emma", "role": "worker", "session": "prev-bus-hook-1", "hand": []},
            "rowan": {"name": "rowan", "role": "coordinator", "session": "", "hand": []}
        },
        "cards": {}
    })JSON");

    std::uint64_t emma_sid = 0, rowan_sid = 0;
    engine::UnifiedServerEngine eng(rig.make_config(rig.root / "state", /*with_test_helpers=*/true));
    CHECK(eng.open().ok());
    rig.setup_sessions(eng, emma_sid, rowan_sid);

    CHECK(rig.wait_until(eng, [&] {
        const std::string log = read_file(rig.root / "sprint-calls.log");
        return has(log, "ARGS=show|emma|--as|emma|") && has(log, "ARGS=show|rowan|--as|rowan|") &&
               has(log, "ARGS=hook|--role|worker|--as|emma|");
    }));
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    (void)eng.check_async_deadlines();
    (void)eng.drain_async_completions();
    const std::string sprint_log = read_file(rig.root / "sprint-calls.log");
    CHECK(!has(sprint_log, "--json"));
    CHECK(!has(sprint_log, "ARGS=hook|--role|coordinator|--as|rowan|"));
    eng.close();
}

void test_sprint_nudge_deal_and_crash_recovery() {
    std::printf("-- test_sprint_nudge_deal_and_crash_recovery\n");
    BridgeRig rig("sprint");
    write_file(rig.root / "sprint-db.json", R"JSON({
        "rows": {
            "emma": {"name": "emma", "role": "", "session": "", "hand": []},
            "rowan": {"name": "rowan", "role": "", "session": "", "hand": []}
        },
        "cards": {
            "c-01": {"id": "c-01", "state": "open", "of": "", "brief": "Implement card 01"},
            "c-02": {"id": "c-02", "state": "open", "of": "", "brief": "Recover card 02 after crash"},
            "c-03": {"id": "c-03", "state": "open", "of": "", "brief": "Release card 03 when stopped"}
        }
    })JSON");

    std::uint64_t emma_sid = 0, rowan_sid = 0;
    {
        engine::UnifiedServerEngine eng(rig.make_config(rig.root / "state", /*with_test_helpers=*/true));
        CHECK(eng.open().ok());
        rig.setup_sessions(eng, emma_sid, rowan_sid);
        CHECK(rig.wait_until(eng, [&] { return eng.outside_bus_runtime()->has_active_hook("emma"); }));

        // 1. NUDGE: counted, acked ('K' -> exit 0), zero turns opened!
        rig.queue_frame("emma", "01-nudge", "1796000070000-0", "sprint", "", "NUDGE", "NUDGE 3 cards waiting");
        CHECK(rig.wait_until(eng, [&] {
            return has(read_file(rig.root / "deliveries-emma.log"), "01-nudge:0\n");
        }));
        CHECK(eng.outside_bus_runtime()->sprint_nag_count("emma") == 1);
        CHECK(eng.bus().snapshot().messages.empty());

        // 2. DEAL while emma is stopped: NOT claimed via wake (exit 1, left on stream & shown in pending)!
        CHECK(eng.bus().stop_by_person("emma").ok);
        const std::string deal_c01 = "DEAL c-01@1 stream=main — nova-sprint take c-01@1 --as emma --epoch 1";
        rig.queue_frame("emma", "02-deal-stopped", "1796000070001-0", "sprint", "", "DEAL", deal_c01);
        CHECK(rig.wait_until(eng, [&] {
            return has(read_file(rig.root / "deliveries-emma.log"), "02-deal-stopped:1\n");
        }));
        CHECK(!has(read_file(rig.root / "sprint-calls.log"), "ARGS=wake|--as|emma|"));
        const std::string pend = rig.call_sync(eng, emma_sid, "nexus_bus_status", {{"action", "pending"}});
        CHECK(has(pend, "Waiting 1") && has(pend, "1796000070001-0"));

        // 3. Unstop emma -> DEAL c-01 runs durable SprintClaimIntent -> nova-sprint wake -> TAKEN brief turn + 'K'!
        CHECK(eng.bus().prompted_by_person("emma").ok);
        rig.queue_frame("emma", "03-deal-claim", "1796000070001-0", "sprint", "", "DEAL", deal_c01);
        CHECK(rig.wait_until(eng, [&] {
            return has(read_file(rig.root / "deliveries-emma.log"), "03-deal-claim:0\n");
        }));
        const auto snap1 = eng.bus().snapshot();
        CHECK(snap1.messages.size() == 1);
        if (!snap1.messages.empty()) {
            CHECK(has(snap1.messages.back().body, "TAKEN c-01 — Implement card 01"));
        }
        std::vector<bus::SprintClaimIntent> claims_left;
        CHECK(eng.outside_bridge()->pending_sprint_claims(claims_left).ok && claims_left.empty());
        eng.close();
    }

    // 4. Crash right after nova-sprint wake claims c-02 (before commit_sprint_claim or 'K'):
    //    restarting awake recovers the TAKEN brief turn and deduplicates the replayed Redis DEAL stream entry!
    const std::string deal_c02 = "DEAL c-02@1 stream=main — nova-sprint take c-02@1 --as emma --epoch 1";
    {
        auto crash_cfg = rig.make_config(rig.root / "state", /*with_test_helpers=*/true);
        crash_cfg.outside_bus_test_helpers->simulate_crash_after_sprint_wake = true;
        engine::UnifiedServerEngine eng_crash(crash_cfg);
        CHECK(eng_crash.open().ok());
        rig.setup_sessions(eng_crash, emma_sid, rowan_sid);
        CHECK(rig.wait_until(eng_crash, [&] { return eng_crash.outside_bus_runtime()->has_active_hook("emma"); }));

        rig.queue_frame("emma", "04-deal-crash", "1796000080000-0", "sprint", "", "DEAL", deal_c02);
        CHECK(rig.wait_until(eng_crash, [&] {
            return has(read_file(rig.root / "deliveries-emma.log"), "04-deal-crash:1\n");
        }));
        // Card c-02 was claimed in external sprint-db.json, while BusEngine did NOT yet commit the turn!
        CHECK(has(read_file(rig.root / "sprint-db.json"), "\"of\": \"emma\"") && eng_crash.bus().snapshot().messages.size() == 1);
        eng_crash.close();
    }
    {
        engine::UnifiedServerEngine eng_rec(rig.make_config(rig.root / "state", /*with_test_helpers=*/true));
        CHECK(eng_rec.open().ok());
        rig.setup_sessions(eng_rec, emma_sid, rowan_sid);
        // Startup recovery probes `nova-sprint show emma` + `nova-sprint show c-02`, delivers recovered brief turn, and clears intent!
        CHECK(rig.wait_until(eng_rec, [&] {
            std::vector<bus::SprintClaimIntent> rem;
            return eng_rec.outside_bridge()->pending_sprint_claims(rem).ok && rem.empty() &&
                   eng_rec.bus().snapshot().messages.size() == 2 &&
                   eng_rec.outside_bus_runtime()->has_active_hook("emma");
        }));
        const auto snap2 = eng_rec.bus().snapshot();
        CHECK(!snap2.messages.empty());
        if (!snap2.messages.empty()) {
            CHECK(has(snap2.messages.back().body, "TAKEN c-02") && has(snap2.messages.back().body, "Recover card 02 after crash"));
        }

        // Now Redis replays unacked DEAL 1796000080000-0: deduplicated (exit 0, still 2 messages total, no second wake)!
        const std::size_t wakes_before = [&] {
            std::size_t n = 0;
            const std::string log = read_file(rig.root / "sprint-calls.log");
            std::size_t pos = 0;
            while ((pos = log.find("ARGS=wake|", pos)) != std::string::npos) { ++n; ++pos; }
            return n;
        }();
        rig.queue_frame("emma", "05-deal-replay", "1796000080000-0", "sprint", "", "DEAL", deal_c02);
        CHECK(rig.wait_until(eng_rec, [&] {
            return has(read_file(rig.root / "deliveries-emma.log"), "05-deal-replay:0\n");
        }));
        const std::size_t wakes_after = [&] {
            std::size_t n = 0;
            const std::string log = read_file(rig.root / "sprint-calls.log");
            std::size_t pos = 0;
            while ((pos = log.find("ARGS=wake|", pos)) != std::string::npos) { ++n; ++pos; }
            return n;
        }();
        CHECK(wakes_after == wakes_before);
        CHECK(eng_rec.bus().snapshot().messages.size() == 2);
        eng_rec.close();
    }

    // 5. Crash right after nova-sprint wake claims c-03, and emma is stopped before restart -> startup recovery runs `nova-sprint release c-03 --as emma`!
    const std::string deal_c03 = "DEAL c-03@1 stream=main — nova-sprint take c-03@1 --as emma --epoch 1";
    {
        auto crash_cfg = rig.make_config(rig.root / "state", /*with_test_helpers=*/true);
        crash_cfg.outside_bus_test_helpers->simulate_crash_after_sprint_wake = true;
        engine::UnifiedServerEngine eng_crash2(crash_cfg);
        CHECK(eng_crash2.open().ok());
        rig.setup_sessions(eng_crash2, emma_sid, rowan_sid);
        CHECK(rig.wait_until(eng_crash2, [&] { return eng_crash2.outside_bus_runtime()->has_active_hook("emma"); }));
        rig.queue_frame("emma", "06-deal-crash-rel", "1796000090000-0", "sprint", "", "DEAL", deal_c03);
        CHECK(rig.wait_until(eng_crash2, [&] {
            return has(read_file(rig.root / "deliveries-emma.log"), "06-deal-crash-rel:1\n");
        }));
        CHECK(eng_crash2.bus().stop_by_person("emma").ok);
        eng_crash2.close();
    }
    {
        engine::UnifiedServerEngine eng_rel(rig.make_config(rig.root / "state", /*with_test_helpers=*/true));
        CHECK(eng_rel.open().ok());
        rig.setup_sessions(eng_rel, emma_sid, rowan_sid);
        CHECK(rig.wait_until(eng_rel, [&] {
            std::vector<bus::SprintClaimIntent> rem;
            return eng_rel.outside_bridge()->pending_sprint_claims(rem).ok && rem.empty() &&
                   has(read_file(rig.root / "sprint-calls.log"), "ARGS=release|c-03|--as|emma|");
        }));
        CHECK(eng_rel.bus().snapshot().messages.size() == 2);  // no turn opened for released card!
        eng_rel.close();
    }
}

}  // namespace

int main() {
    test_roster_json_and_no_sandbox_rule();
    test_copied_state_and_import_hold_gate();
    test_inbound_hook_antispoof_stream_hold_and_turn_open();
    test_outbound_at_most_once_and_crash_recovery();
    test_sprint_rehook_conditional_on_hook_ok();
    test_sprint_nudge_deal_and_crash_recovery();
    return check::finish("engine_outside_bus_test");
}
