// A Muse host's start, and a model chosen since, as v1's muse() and muse_prompt() ask for them (drivers/rpc/nexus_rpc/
// backends.py:2850-2912, 3002-3019): initialize; initialized; account/read and usage/refresh (sign_in.cpp says what each
// answer means); session/start or session/resume; what is left to settle (muse_boot.h); and only then the first prompt.
// Each request waits for the answer to the one before, 45 s at most (poll_session). A model chosen since goes ahead of the
// next prompt as session/setModel, and the prompt waits for its answer.
// The model is models/MuseHost.tla, bound to this code by tests/muse_host_walk.cpp.
#include "sessions.h"

#include "startup_text.h"

#include <cstdio>
#include <utility>

namespace nexus::app::drivers {

Status DriverSessionManager::start_muse_boot(Runtime& rt) {
    rt.muse_check.clear();
    rt.muse_settle = MuseBoot();
    rt.muse_model.clear();
    rt.muse_model_req = 0;
    rt.codex_boot = Runtime::CodexBoot::Initialize;
    rt.codex_boot_started_ms.reset();
    rt.codex_boot_req_id = rt.next_req_id++;
    // Owed to the first prompt of a conversation the driver begins, none for one it resumes, which has them (row 1.16).
    rt.snap.instructions_owed = rt.snap.vendor_session_id.empty() || rt.snap.instructions_owed;
    Status ws = rt.proc->write_line(rt.adapter->encode_initialize(rt.codex_boot_req_id, rt.startup_context));
    if (!ws.is_ok()) release_runtime_seat_mcp(rt);
    return ws;
}

std::string DriverSessionManager::boot_method(const Runtime& rt) const {
    switch (rt.codex_boot) {
        case Runtime::CodexBoot::Initialize: return "initialize";
        case Runtime::CodexBoot::ReadAccount: return rt.muse_check.empty() ? "account/read" : rt.muse_check;
        case Runtime::CodexBoot::Settle:
            if (!rt.muse_settle.done()) return rt.muse_settle.method();
            break;
        case Runtime::CodexBoot::OpenThread:
        case Runtime::CodexBoot::Ready: break;
    }
    const bool loading = !rt.snap.vendor_session_id.empty();
    if (rt.snap.config.harness == Harness::Muse) return loading ? "session/resume" : "session/start";
    return loading ? "session/load" : "session/new";
}

// The next request of the start; its time begins now.
Status DriverSessionManager::write_muse_boot_call(Runtime& rt, std::string_view method, std::uint64_t now_ms) {
    rt.codex_boot_started_ms = now_ms;
    rt.codex_boot_req_id = rt.next_req_id++;
    rt.adapter->set_command_clock(now_ms);
    std::string line;
    if (rt.codex_boot == Runtime::CodexBoot::OpenThread) {
        const grok_batch::McpCommand* mcp_cmd = rt.seat_mcp.has_value() ? &rt.seat_mcp->mcp_command : nullptr;
        line = with_session_open_instructions(
            Harness::Muse,
            rt.adapter->encode_session_open(rt.codex_boot_req_id, rt.snap.config.project_dir, rt.snap.vendor_session_id,
                                            rt.snap.config.include_project_tools, rt.snap.config.model,
                                            rt.snap.config.effort, mcp_cmd),
            rt.startup_context);
    } else if (rt.codex_boot == Runtime::CodexBoot::Settle) {
        line = rt.muse_settle.line(rt.codex_boot_req_id, new_muse_command_id(now_ms));
    } else {
        line = R"({"jsonrpc":"2.0","id":)" + std::to_string(rt.codex_boot_req_id) + R"(,"method":")" + std::string(method) +
               R"(","params":{}})";
    }
    if (rt.proc->write_line(line).is_ok()) return Status::ok();
    return fail_codex_boot(rt, "The harness took no " + std::string(method) + ": its input is closed.");
}

Status DriverSessionManager::advance_muse_boot(Runtime& rt, const JsonValue& doc, std::uint64_t now_ms) {
    if (doc.get_u64("id") != rt.codex_boot_req_id) return Status::ok();
    const JsonValue* error = doc.get("error");
    const bool refused = (error && !error->is_null()) || doc.get("result") == nullptr;
    switch (rt.codex_boot) {
        case Runtime::CodexBoot::Initialize:
            if (refused) return fail_codex_boot(rt, refused_words("initialize", error));
            if (!rt.proc->write_line(rt.adapter->encode_initialized()).is_ok())
                return fail_codex_boot(rt, "The harness took no initialized: its input is closed.");
            rt.codex_boot = Runtime::CodexBoot::ReadAccount;
            rt.muse_check = "account/read";
            return write_muse_boot_call(rt, rt.muse_check, now_ms);
        case Runtime::CodexBoot::ReadAccount: {
            Status as = codex_account_answered(rt, doc, now_ms);  // sign_in.cpp
            if (!as.is_ok() || rt.codex_boot != Runtime::CodexBoot::ReadAccount) return as;
            if (rt.muse_check == "account/read") {
                rt.muse_check = "usage/refresh";
                return write_muse_boot_call(rt, rt.muse_check, now_ms);
            }
            rt.codex_boot = Runtime::CodexBoot::OpenThread;
            return write_muse_boot_call(rt, boot_method(rt), now_ms);
        }
        case Runtime::CodexBoot::Settle: {
            std::string log;
            const auto failed = rt.muse_settle.answered(doc, &log);
            if (!log.empty()) {
                std::fprintf(stderr, "nexus drivers[%s]: muse: %s\n", rt.snap.config.session_id.c_str(),
                             scrub_text(log).c_str());
            }
            if (failed) return fail_codex_boot(rt, *failed);
            if (!rt.muse_settle.done()) return write_muse_boot_call(rt, rt.muse_settle.method(), now_ms);
            rt.codex_boot = Runtime::CodexBoot::Ready;
            return Status::ok();
        }
        case Runtime::CodexBoot::OpenThread:
        case Runtime::CodexBoot::Ready: break;
    }
    return Status::ok();
}

Status DriverSessionManager::settle_muse_boot(Runtime& rt, const JsonValue& open, std::uint64_t now_ms) {
    rt.muse_settle = MuseBoot(open, rt.snap.vendor_session_id, rt.snap.config.model);
    rt.muse_model = rt.snap.config.model;
    rt.codex_boot = Runtime::CodexBoot::Settle;
    return write_muse_boot_call(rt, rt.muse_settle.method(), now_ms);
}

// None chosen leaves the session on the model it has (v1 `if turn.model and turn.model != turn.session_model`).
bool DriverSessionManager::muse_model_changed(const Runtime& rt) {
    return rt.snap.config.harness == Harness::Muse && !rt.snap.config.model.empty() &&
           rt.snap.config.model != rt.muse_model;
}

Status DriverSessionManager::send_muse_model(Runtime& rt, std::string prompt_line) {
    const std::uint64_t id = rt.next_req_id++;
    Status ws = rt.proc->write_line(muse_set_model_line(id, new_muse_command_id(last_now_ms_), rt.snap.vendor_session_id,
                                                        rt.snap.config.model));
    if (!ws.is_ok()) return ws;
    rt.muse_model_req = id;
    rt.muse_model = rt.snap.config.model;
    rt.unsent_prompt = std::move(prompt_line);
    return ws;
}

Status DriverSessionManager::take_muse_model_answer(Runtime& rt, std::string_view line, std::uint64_t now_ms, bool& taken) {
    JsonValue doc;
    if (!parse_vendor_json(line, doc, proto::kMaxVendorLineBytes, proto::kMaxVendorLineValues).is_ok() ||
        !doc.is_object() || doc.get("method") || doc.get_u64("id") != rt.muse_model_req) {
        return Status::ok();
    }
    taken = true;
    rt.muse_model_req = 0;
    const std::uint64_t turn = rt.snap.open_turn;
    const JsonValue* error = doc.get("error");
    const bool refused = error && !error->is_null();
    if (refused) rt.muse_model.clear();  // whatever it runs, not the one chosen: the next prompt asks again
    if (turn == 0) return Status::ok();
    if (refused) {
        rt.unsent_prompt.clear();
        rt.unsent_peer_text.clear();
        proto::Error failed;
        failed.turn = turn;
        failed.code = proto::ErrorCode::Harness;
        failed.cause = refused_words("session/setModel", error);
        return apply_driver_message(rt, failed, now_ms);
    }
    if (!rt.unsent_prompt.empty()) return push_pending_steers(rt, now_ms);
    proto::Done stopped;  // the person stopped the turn before its prompt went
    stopped.turn = turn;
    stopped.outcome = proto::Outcome::Stopped;
    return apply_driver_message(rt, stopped, now_ms);
}

}  // namespace nexus::app::drivers
