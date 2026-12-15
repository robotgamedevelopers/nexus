// v1-parity behaviour test, card child-batch: v2's side of the test, kept apart from the test's logic.
//
// The test (child_batch_parity_test.cpp) replays v1's recorded behaviour of nexus_child_batch
// (tests/fixtures/v1-parity/child-batch/cases.json) and asks this binding to do each step on v2. Every method answers
// "" when v2 did the step, or why v2 cannot ("missing: ..."): a missing step fails its scenario with that reason, and
// the scenario's later steps are not run (their state would be v2's, not the fixture's).
//
// v2_binding.cpp is today's binding: the MCP surface (app/broker McpServer::handle_json) and Grok's session/new
// (app/drivers HarnessAdapter::encode_session_open) are real; the batch's workers, clock-driven durations and the
// driver restart have no v2 seam yet, and say so. The port (rowan/v2w-p-child-batch) fills those in, in
// v2_binding.cpp alone; the test and the fixture stay as they are.
#pragma once

#include <memory>
#include <string>
#include <vector>

namespace nexus::v1parity::child_batch {

struct Rig {
    std::string harness;        // "grok": v1 serves nexus_child_batch to a Grok AI only (project_tools.py:796-797)
    std::string conversation;   // the conversation whose batch ledger a restart restores
    int ceiling = 16;           // the AI's max_subagents (the batch's configured ceiling)
    double clock_start = 0;     // seconds; durations and throughput in the fixture are read on this clock
    std::string home;           // an empty private (0700) directory the binding may keep the batch's state in
};

class Binding {
public:
    virtual ~Binding() = default;

    // A fresh v2 for one AI on rig.harness, with nothing submitted.
    virtual std::string open(const Rig& rig) = 0;
    // One JSON-RPC 2.0 request through v2's MCP surface, as the AI's harness sends it; `response` the raw answer.
    virtual std::string mcp(const std::string& request, std::string& response) = 0;
    // The ids of every child worker v2 started since open() or the last restart(), in start order.
    virtual std::string started(std::vector<std::string>& ids) = 0;
    // The running child `task` answers `result` (its last message) and ends.
    virtual std::string finish(const std::string& task, const std::string& result) = 0;
    // The running child `task`'s worker fails with `error` (as Grok refusing its session/new).
    virtual std::string fail(const std::string& task, const std::string& error) = 0;
    // The running child `task` reports a tool call titled `title` (ACP session/update tool_call).
    virtual std::string tool_call(const std::string& task, const std::string& title) = 0;
    // The clock moves on.
    virtual std::string advance(double seconds) = 0;
    // The driver is killed (SIGKILL: nothing more is written) and started again on the same conversation.
    // `swept_old_workers`: whether the new driver looked for and ended worker processes the old one left running.
    virtual std::string restart(bool& swept_old_workers) = 0;
    // The batch's saved state is spoiled before the next restart: "mode-0644" (not the driver's private file) or
    // "not-json" (not a record the driver wrote).
    virtual std::string spoil(const std::string& how) = 0;
    // session/new's params (a JSON object) v2 sends a Grok host whose project tools are reached by `mcp_json`
    // ({"command","args"}; "null" for no project tools), with working directory `cwd`: the parent's session...
    virtual std::string parent_session_new(const std::string& cwd, const std::string& mcp_json,
                                           std::string& params_json) = 0;
    // ...and a child worker's, which v1 builds with the same constructor (account_runtime.acp_session_params).
    virtual std::string child_session_new(const std::string& cwd, const std::string& mcp_json,
                                          std::string& params_json) = 0;
};

std::unique_ptr<Binding> make_v2_binding();

}  // namespace nexus::v1parity::child_batch
