// nexus_ssh and nexus_github through the walled runner (row 1.12): see broker_walled_run.h.
#include "app/engine/broker_walled_run.h"

#include <utility>

namespace nexus::app::engine {

WalledRunRequest broker_run_request(const broker::CallerContext& caller, AsyncConnectionTag conn,
                                    const broker::BrokerRunPlan& plan) {
    WalledRunRequest req;
    req.caller_ai = caller.ai_name;
    req.conn = conn;
    req.tool_name = plan.tool;
    // The runner runs the admin's seat unwalled and every other seat inside its own wall; the seat is the server's
    // record for this connection, never the plan's.
    req.mode = WalledRunMode::SeatWorkspace;
    req.argv = plan.spec.argv;
    if (req.argv.empty()) req.argv.push_back(plan.spec.program);
    else req.argv[0] = plan.spec.program;
    req.server_env = plan.spec.env;
    req.working_directory = plan.spec.cwd;
    // ssh and gh reach the network: at most the ports the seat's own session has.
    req.inherit_session_net_tcp = true;
    req.timeout_ms = plan.timeout_ms;
    req.command_hint = plan.what.empty() ? plan.tool : plan.what;
    return req;
}

broker::CommandOutput broker_output_from(const WalledRunResult& r) {
    broker::CommandOutput out;
    out.stdout_text = r.stdout_text;
    out.stderr_text = r.stderr_text;
    if (r.timed_out) {
        out.timed_out = true;
        out.exit_code = -1;
        return out;
    }
    if (!r.launched || r.cancelled || r.stopped || !r.error.empty()) {
        out.spawn_error = r.error.empty() ? std::string("the program did not start") : r.error;
        out.exit_code = -1;
        return out;
    }
    out.exit_code = r.signaled ? 128 + r.exit_code : r.exit_code;
    return out;
}

bool submit_broker_run(WalledProcessRunner& runner, AsyncConnectionTag conn, const broker::CallerContext& caller,
                       const broker::BrokerRunPlan& plan, const BrokerSecretLookup& secrets,
                       broker::BrokerRunDone done, std::string& why) {
    why.clear();
    if (!plan.ready) {
        why = "the call was not planned";
        return false;
    }
    if (!done) {
        why = "no one to answer the call";
        return false;
    }
    WalledRunRequest req = broker_run_request(caller, conn, plan);
    for (const auto& [env_name, vault_name] : plan.secret_env) {
        vault::SecretBytes value;
        std::string lookup_why;
        if (!secrets || !secrets(vault_name, value, lookup_why) || value.empty()) {
            value.clear();
            why = "the secret " + vault_name + " for " + plan.tool + " is not in the server's vault" +
                  (lookup_why.empty() ? std::string() : (": " + lookup_why));
            return false;
        }
        req.injected_secrets.emplace_back(env_name, std::move(value));
    }
    const core::platform::Status st = runner.submit(
        std::move(req), [done = std::move(done)](WalledRunResult r) { done(broker_output_from(r)); });
    if (!st.ok()) {
        why = st.what.empty() ? std::string("the walled runner refused the run") : st.what;
        return false;
    }
    return true;
}

}  // namespace nexus::app::engine
