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
    return ws.is_ok() ? ws : end_unspoken_driver(rt, std::move(ws));  // as every harness whose first line is refused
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
        // What the open names is what the host runs, so that the choice put back to none is seen (session_settings.cpp).
        if (!rt.snap.config.model.empty()) rt.settings.model = rt.snap.config.model;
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
    // Why the children of the last host have ended, where nexus saw it end (v1 Turn.host_ended; driver.py ENDED_EXITED).
    rt.muse_settle = MuseBoot(open, rt.snap.vendor_session_id, rt.snap.config.model,
                              rt.host_exited ? "its process had ended by itself" : "");
    rt.host_exited = false;
    rt.muse_model = rt.snap.config.model;
    if (!rt.muse_model.empty()) rt.settings.model = rt.muse_model;  // none: what the open named is still there to be seen
    rt.codex_boot = Runtime::CodexBoot::Settle;
    return write_muse_boot_call(rt, rt.muse_settle.method(), now_ms);
}

// None chosen leaves the session on the model it has (v1 muse_prompt, `if turn.model and turn.model != turn.session_model`;
// v1 has the catalog's first model by then: model_catalog.cpp's, once it is given to Muse too).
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
    rt.muse_model_since_ms = last_now_ms_;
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
    const JsonValue* error = doc.get("error");
    if (error && !error->is_null() && muse_admission::is_muse_host_busy(*error)) {
        // A busy answer for a prompt that is gone (stopped or cleared after the call went out): nothing waits any
        // more, and nothing is owed a resend. End the unbegun turn as stopped instead of waiting it out again.
        if (rt.unsent_prompt.empty()) return end_unbegun_muse_turn(rt, {}, now_ms);
        // Muse's host-command admission (muse_admission.h): she could not
        // admit the model change now, and a later try can. Never a failure:
        // it waits and is sent again, in v1's words.
        const std::string words = muse_admission::busy_words(*error);
        if (!rt.muse_model_wait_) rt.muse_model_wait_.emplace();
        auto& wait = *rt.muse_model_wait_;
        if (wait.tries == 0) {
            rt.adapter->say_muse_admission(muse_admission::waits_log("muse", "session/setModel", words));
        }
        wait.due_ms = now_ms + muse_admission::admission_wait_ms(wait.tries);
        wait.driver = rt.driver_number;
        wait.words = words;
        ++wait.tries;
        if (wait.tries % 60 == 0) {
            rt.adapter->say_muse_admission(muse_admission::still_waits_log("muse", "session/setModel", wait.tries));
        }
        rt.adapter->note_muse_admission_wait();
        return Status::ok();
    }
    if (error && !error->is_null()) {
        rt.muse_model.clear();  // whatever it runs, not the one chosen: the next prompt asks again
        return end_unbegun_muse_turn(rt, refused_words("session/setModel", error), now_ms);
    }
    if (rt.unsent_prompt.empty()) return end_unbegun_muse_turn(rt, {}, now_ms);
    rt.muse_model_req = 0;
    rt.muse_model_wait_.reset();  // admitted at last: nothing waits any more
    // A turn Muse began itself meanwhile goes first, as with any prompt that crosses one (harness_own_turn.cpp).
    if (Status rs = replay_own_lines(rt, rt.adapter->cross_own_turns(), now_ms); !rs.is_ok()) return rs;
    return push_pending_steers(rt, now_ms);
}

// The open turn ends and Muse has had nothing of it: it failed (why), or the person stopped it before its prompt went.
Status DriverSessionManager::end_unbegun_muse_turn(Runtime& rt, std::string why, std::uint64_t now_ms) {
    rt.muse_model_req = 0;
    const bool stopped = rt.unsent_prompt.empty();
    rt.unsent_prompt.clear();
    rt.unsent_peer_text.clear();
    const std::uint64_t turn = rt.snap.open_turn;
    if (turn == 0) return Status::ok();
    // The instructions the prompt carried go with the next one, and the notice of ended work.
    take_back_ended_notice(rt);
    rt.snap.owe_cut_instructions();
    if (stopped) {
        proto::Done done;
        done.turn = turn;
        done.outcome = proto::Outcome::Stopped;
        return apply_driver_message(rt, done, now_ms);
    }
    proto::Error failed;
    failed.turn = turn;
    failed.code = proto::ErrorCode::Harness;
    failed.cause = std::move(why);
    return apply_driver_message(rt, failed, now_ms);
}

// v1's 45 s for a call (driver.py Rpc._call): the turn fails, and a host that answers nothing is not asked again: the next
// turn starts another.
Status DriverSessionManager::check_muse_model_deadline(Runtime& rt, std::uint64_t now_ms) {
    if (rt.muse_model_req == 0 || now_ms < rt.muse_model_since_ms + kCodexBootStepTimeoutMs) return Status::ok();
    rt.refused_login = true;  // end_refused_driver: no turn opens on this driver any more
    return end_unbegun_muse_turn(rt, "The harness failed to start or returned an invalid or late RPC response (no answer "
                                     "to session/setModel within 45 s).", now_ms);
}

}  // namespace nexus::app::drivers
