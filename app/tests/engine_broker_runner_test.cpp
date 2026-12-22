// Swap Gate 1.4 (t-sp-broker-runner): UnifiedServerEngine installs a real ProcessRunner and helper nova_bin_dir on its
// McpServer, turns the host nova-bus CLI bridge off for the bus, and routes plain nexus_bus_send (and native peer
// status / ledger) directly through BusDutyHost into the A9 BusEngine while keeping process-backed helper tools live.
// Deterministic unit test: ManualClock + injected in-memory ProcessRunner; zero real time, sockets, network, or spawns.
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/engine/engine.h"

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace broker = nexus::app::broker;
namespace bus = nexus::app::bus;
namespace engine = nexus::app::engine;

namespace {

int g_checks = 0;
int g_fails = 0;

void check(bool cond, const char* expr, int line, const std::string& detail = {}) {
    ++g_checks;
    if (!cond) {
        ++g_fails;
        std::fprintf(stderr, "FAIL line %d: %s%s%s\n", line, expr, detail.empty() ? "" : "\n  detail: ",
                     detail.c_str());
    }
}

#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)
#define CHECK_DETAIL(x, d) check(static_cast<bool>(x), #x, __LINE__, (d))

struct ScopedTempDir {
    fs::path path;
    explicit ScopedTempDir(const char* prefix) {
        std::error_code ec;
        const fs::path base = fs::temp_directory_path(ec);
#if !defined(_WIN32)
        std::string tmpl = (base / (std::string(prefix) + "-XXXXXX")).string();
        if (char* created = ::mkdtemp(tmpl.data())) {
            path = created;
            return;
        }
#endif
        static std::atomic<unsigned long long> seq{0};
#if defined(_WIN32)
        const auto pid = static_cast<unsigned long long>(::_getpid());
#else
        const auto pid = static_cast<unsigned long long>(::getpid());
#endif
        path = base / (std::string(prefix) + "-" + std::to_string(pid) + "-" + std::to_string(++seq));
        fs::create_directories(path, ec);
    }
    ~ScopedTempDir() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
};

void write_file(const fs::path& p, const std::string& body) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(body.data(), static_cast<std::streamsize>(body.size()));
}

void write_two_seat_roster(const fs::path& state_dir) {
    write_file(state_dir / "nexus-config" / "accounts.json",
               R"({"version":3,"owner":"glenn","accounts":[{"name":"acct-main","provider":"claude","billing":"subscription"}]})");
    write_file(state_dir / "nexus-config" / "ais.json",
               R"({"version":2,"ais":[{"name":"emma","accounts":["acct-main"],"default":"acct-main","admin":true},)"
               R"({"name":"rowan","accounts":["acct-main"],"default":"acct-main","admin":false}]})");
}

struct FakeProcessRunner final : public broker::ProcessRunner {
    struct Invocation {
        broker::CommandSpec spec;
        int timeout_seconds = 0;
        std::string stdin_text;
    };
    std::vector<Invocation> calls;

    broker::CommandOutput run(const broker::CommandSpec& spec, int timeout_seconds,
                              std::string_view stdin_data) override {
        calls.push_back(Invocation{spec, timeout_seconds, std::string(stdin_data)});
        broker::CommandOutput out;
        out.exit_code = 0;
        out.stdout_text = "FAKE_HELPER_OK program=" + spec.program + " argc=" + std::to_string(spec.argv.size()) + "\n";
        return out;
    }
};

struct RpcReply {
    bool parse_ok = false;
    bool has_rpc_error = false;
    bool is_tool_error = true;
    std::string text;
    std::string raw;
};

RpcReply parse_mcp_reply(const std::string& raw) {
    RpcReply r;
    r.raw = raw;
    broker::JsonValue doc;
    std::string why;
    if (!broker::parse_json(raw, doc, why)) return r;
    r.parse_ok = true;
    if (doc.find("error") != nullptr) {
        r.has_rpc_error = true;
        return r;
    }
    const broker::JsonValue* res = doc.find("result");
    if (!res || !res->is_object()) return r;
    (void)res->get_bool("isError", r.is_tool_error);
    const broker::JsonValue* content = res->find("content");
    if (content && content->is_array() && !content->array_val.empty()) {
        (void)content->array_val[0].get_string("text", r.text);
    }
    return r;
}

std::string build_call_json(int id, const std::string& tool, const std::string& args_json) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) + ",\"method\":\"tools/call\",\"params\":{\"name\":\"" +
           tool + "\",\"arguments\":" + args_json + "}}";
}

bool env_contains(const std::vector<std::string>& env, const std::string& expected) {
    for (const auto& entry : env) {
        if (entry == expected) return true;
    }
    return false;
}

void test_default_engine_installs_runner_and_helper_dir() {
    ScopedTempDir tmp("nx-eng-broker-default");
    const fs::path state_explicit = tmp.path / "state_explicit";
    write_two_seat_roster(state_explicit);

    bus::ManualClock clock(1'796'000'000'000ull);
    engine::EngineConfig cfg;
    cfg.state_dir = state_explicit.string();
    cfg.nova_bin_dir = "/opt/nexus-packaged/helpers/";
    cfg.clock_override = &clock;

    engine::UnifiedServerEngine eng(cfg);
    const auto st = eng.open();
    CHECK_DETAIL(st.ok(), st.what);
    if (!st.ok()) return;

    CHECK(eng.broker().has_process_runner());
    CHECK(eng.broker().peer_bus_host() != nullptr);
    CHECK(eng.broker().directory().enable_host_nova_bridge);
    CHECK(!eng.broker().directory().enable_host_nova_bus_bridge);
    CHECK_DETAIL(eng.broker().directory().nova_bin_dir == "/opt/nexus-packaged/helpers",
                 eng.broker().directory().nova_bin_dir);

    // tools/list must advertise native nexus_bus_send + native nexus_bus_status (who, delivery, scheduled, cancel,
    // board) alongside the bridged helper tools (nexus_cairn, nexus_registry, etc.).
    const std::string list_raw = eng.handle_rpc("emma", R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
    broker::JsonValue list_doc;
    std::string why;
    CHECK_DETAIL(broker::parse_json(list_raw, list_doc, why), list_raw);
    const broker::JsonValue* result = list_doc.find("result");
    const broker::JsonValue* tools = result ? result->find("tools") : nullptr;
    CHECK(tools != nullptr && tools->is_array());
    bool saw_send = false, saw_status_delivery = false, saw_cairn = false, saw_registry = false;
    if (tools && tools->is_array()) {
        for (const auto& t : tools->array_val) {
            std::string name, desc;
            (void)t.get_string("name", name);
            (void)t.get_string("description", desc);
            if (name == "nexus_bus_send") {
                saw_send = desc.find("Send a peer message using this conversation's identity.") == 0;
            } else if (name == "nexus_bus_status") {
                const auto* schema = t.find("inputSchema");
                const auto* props = schema ? schema->find("properties") : nullptr;
                const auto* act = props ? props->find("action") : nullptr;
                const auto* en = act ? act->find("enum") : nullptr;
                if (en && en->is_array()) {
                    for (const auto& v : en->array_val) {
                        if (v.is_string() && v.string_val == "delivery") saw_status_delivery = true;
                    }
                }
            } else if (name == "nexus_cairn") {
                saw_cairn = true;
            } else if (name == "nexus_registry") {
                saw_registry = true;
            }
        }
    }
    CHECK(saw_send);
    CHECK(saw_status_delivery);
    CHECK(saw_cairn);
    CHECK(saw_registry);
    eng.close();

    // Default helper dir resolution when EngineConfig::nova_bin_dir is empty.
    const fs::path state_default = tmp.path / "state_default";
    write_two_seat_roster(state_default);
    engine::EngineConfig dcfg;
    dcfg.state_dir = state_default.string();
    dcfg.clock_override = &clock;
    engine::UnifiedServerEngine deng(dcfg);
    const auto dst = deng.open();
    CHECK_DETAIL(dst.ok(), dst.what);
    if (dst.ok()) {
        CHECK(deng.broker().has_process_runner());
        CHECK(!deng.broker().directory().nova_bin_dir.empty());
        deng.close();
    }
}

void test_plain_bus_send_native_and_helper_tools_use_runner() {
    ScopedTempDir tmp("nx-eng-broker-bus");
    const fs::path state_dir = tmp.path / "state";
    write_two_seat_roster(state_dir);

    bus::ManualClock clock(1'796'000'100'000ull);
    FakeProcessRunner fake_runner;
    engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.nova_bin_dir = "/opt/nexus/helpers";
    cfg.broker_process_runner_override = &fake_runner;
    cfg.clock_override = &clock;

    engine::UnifiedServerEngine eng(cfg);
    const auto st = eng.open();
    CHECK_DETAIL(st.ok(), st.what);
    if (!st.ok()) return;

    int req_id = 10;

    // 1. Plain nexus_bus_send via Engine::handle_rpc (session_id="0" seat-bound RPC) lands in native A9 bus with 0
    // ProcessRunner invocations.
    const RpcReply send_rep = parse_mcp_reply(eng.handle_rpc(
        "emma", build_call_json(req_id++, "nexus_bus_send",
                                R"({"to":"rowan","subject":"gate1-native","body":"hello from native bus"})")));
    CHECK_DETAIL(send_rep.parse_ok && !send_rep.has_rpc_error && !send_rep.is_tool_error, send_rep.raw);
    CHECK(fake_runner.calls.empty());

    const std::size_t nl = send_rep.text.find('\n');
    CHECK_DETAIL(nl != std::string::npos, send_rep.text);
    const std::string msg_id = send_rep.text.substr(0, nl);
    CHECK_DETAIL(msg_id.rfind("nx-", 0) == 0 && msg_id.rfind("nx-0-", 0) != 0, msg_id);

    const bus::BusState bus_after_send = eng.bus().snapshot();
    bool found_in_bus = false;
    std::uint64_t rowan_sid = 0;
    for (const auto& s : bus_after_send.sessions) {
        if (!s.archived && s.ai_name == "rowan") rowan_sid = s.id;
    }
    for (const auto& m : bus_after_send.messages) {
        if (m.id == msg_id) {
            found_in_bus = true;
            CHECK(m.from_ai == "emma");
            CHECK(m.to_ai == "rowan");
            CHECK(m.subject == "gate1-native");
            CHECK(m.body == "hello from native bus");
        }
    }
    CHECK(found_in_bus);
    CHECK(rowan_sid != 0);

    // 2. Native nexus_bus_status who & delivery and nexus_own list work without spawning nova-bus.
    const RpcReply who_rep =
        parse_mcp_reply(eng.handle_rpc("emma", build_call_json(req_id++, "nexus_bus_status", R"({"action":"who"})")));
    CHECK_DETAIL(!who_rep.is_tool_error, who_rep.raw);
    CHECK_DETAIL(who_rep.text.find("emma") != std::string::npos && who_rep.text.find("rowan") != std::string::npos,
                 who_rep.text);

    const RpcReply deliv_rep = parse_mcp_reply(eng.handle_rpc(
        "emma", build_call_json(req_id++, "nexus_bus_status",
                                "{\"action\":\"delivery\",\"id\":\"" + msg_id + "\"}")));
    CHECK_DETAIL(!deliv_rep.is_tool_error, deliv_rep.raw);
    CHECK_DETAIL(deliv_rep.text.find("rowan") != std::string::npos, deliv_rep.text);

    const RpcReply own_rep =
        parse_mcp_reply(eng.handle_rpc("emma", build_call_json(req_id++, "nexus_own", R"({"action":"list"})")));
    CHECK_DETAIL(!own_rep.is_tool_error, own_rep.raw);
    CHECK_DETAIL(own_rep.text.find("[nexus: your ledger]") != std::string::npos, own_rep.text);
    CHECK(fake_runner.calls.empty());

    // 3. Reply from rowan's explicit session and verify child / unconfigured refusals.
    broker::CallerContext rowan_caller{"rowan", "glenn", "", false, std::to_string(rowan_sid), false, {}, {}, ""};
    const RpcReply reply_rep = parse_mcp_reply(eng.broker().handle_json(
        rowan_caller, build_call_json(req_id++, "nexus_bus_send",
                                      "{\"to\":\"emma\",\"subject\":\"ack\",\"body\":\"got it\",\"re\":\"" + msg_id +
                                          "\"}")));
    CHECK_DETAIL(!reply_rep.is_tool_error, reply_rep.raw);

    broker::CallerContext child_caller = rowan_caller;
    child_caller.is_child = true;
    const RpcReply child_rep = parse_mcp_reply(eng.broker().handle_json(
        child_caller, build_call_json(req_id++, "nexus_bus_send",
                                      R"({"to":"emma","subject":"nope","body":"child cannot send"})")));
    CHECK_DETAIL(child_rep.is_tool_error &&
                     child_rep.text.find("Ask from a configured nexus AI's conversation.") != std::string::npos,
                 child_rep.raw);

    // Timed nexus_bus_send still routes to BusTimerPort natively.
    const RpcReply timer_rep = parse_mcp_reply(eng.handle_rpc(
        "emma", build_call_json(req_id++, "nexus_bus_send",
                                R"({"to":"emma","subject":"self-wake","body":"check","in":"10m"})")));
    CHECK_DETAIL(!timer_rep.is_tool_error, timer_rep.raw);
    CHECK(fake_runner.calls.empty());

    // 4. Process-backed helper tools on the SAME Engine invoke the installed ProcessRunner with configured nova_bin_dir.
    const RpcReply cairn_rep = parse_mcp_reply(eng.handle_rpc(
        "emma", build_call_json(req_id++, "nexus_cairn", R"({"action":"index","args":["--store","/work/cairns"]})")));
    CHECK_DETAIL(!cairn_rep.is_tool_error, cairn_rep.raw);
    CHECK_DETAIL(cairn_rep.text.find("no process runner installed in broker") == std::string::npos, cairn_rep.text);
    CHECK_DETAIL(cairn_rep.text.find("FAKE_HELPER_OK program=/opt/nexus/helpers/nova-cairn") != std::string::npos,
                 cairn_rep.text);

    const RpcReply reg_rep = parse_mcp_reply(eng.handle_rpc(
        "emma", build_call_json(req_id++, "nexus_registry", R"({"args":["machine","list"]})")));
    CHECK_DETAIL(!reg_rep.is_tool_error, reg_rep.raw);
    CHECK_DETAIL(reg_rep.text.find("FAKE_HELPER_OK program=/opt/nexus/helpers/nova-config") != std::string::npos,
                 reg_rep.text);

    CHECK_DETAIL(fake_runner.calls.size() == 2, std::to_string(fake_runner.calls.size()));
    if (fake_runner.calls.size() == 2) {
        CHECK(fake_runner.calls[0].spec.program == "/opt/nexus/helpers/nova-cairn");
        CHECK(env_contains(fake_runner.calls[0].spec.env, "NOVA_AI=emma"));
        CHECK(fake_runner.calls[1].spec.program == "/opt/nexus/helpers/nova-config");
        CHECK(env_contains(fake_runner.calls[1].spec.env, "NOVA_ACTOR=emma"));
    }

    eng.close();
}

}  // namespace

int main() {
    test_default_engine_installs_runner_and_helper_dir();
    test_plain_bus_send_native_and_helper_tools_use_runner();
    std::printf("app_engine_broker_runner_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
