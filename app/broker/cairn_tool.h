// nexus application, layer A7: nexus_cairn, the session's durable notes, at parity with v1 (main).
//
// v1 serves nexus_cairn by running its packaged helper, `nexus-cairn mcp-call <store> [<session> <previous store>]`,
// with the call's arguments as JSON on standard input (tools/cairn/call.go). This module ports the server's half of
// that (v1 src/server/drivers.cpp, "Cairns come home", and drivers/claude/src/tool-helper.ts): the store is chosen by
// the server from the caller's bound session, never from an argument, and the helper does the rest, unchanged. So
// every v1 action keeps its exact behaviour and words: append, receipt, index, search, open, stats, check, verify,
// document-search, self-talk, version and import.
//
// The store (docs/one-home.md): an AI whose roster entry names its own Cairn store (ais.json "cairns", the cairns/ of
// its home) writes this session there as the session "nexus-<id>", search reads every session it kept, and nexus's
// per-session store <store_root>/<id> stays readable beside it (receipt, index, search) and is copied in by import.
// An AI with no cairns of its own keeps its notes in <store_root>/<id>, as before.
#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

// v1's tool, word for word (drivers/rpc/nexus_rpc/tools.json "nexus_cairn"): its description, its input schema and
// the helper's wait (timeoutSeconds "*").
extern const char* const kCairnToolDescription;
extern const char* const kCairnInputSchema;
inline constexpr int kCairnTimeoutSeconds = 15;
// The most of one request the helper takes (tools/cairn/call.go maxRequest), as v1's driver refuses past it.
inline constexpr std::size_t kCairnMaxRequestBytes = 1024u * 1024u;

struct CairnToolConfig {
    // The packaged helper (v1: <bin>/nexus-cairn). Empty: the tool refuses, naming why.
    std::string helper;
    // Parent of nexus's per-session stores (v1: <state>/cairn); a session's store is <store_root>/<session id>.
    std::string store_root;
    // The AI's own Cairn store, from its roster entry (ais.json "cairns"); "" when it names none. Unset: none.
    std::function<std::string(const std::string& ai_name)> own_cairns;
};

// One helper run: its argument vector (helper first) and what it reads on standard input.
struct CairnInvocation {
    std::vector<std::string> argv;
    std::string stdin_json;
    std::string action;
    bool writes = false;
};

// v1's ID rule for a session (tools/cairn/store.go validID): 1..128 bytes of UTF-8, no "..", not only dots, no
// trailing dot, none of / \ : * ? " < > |, no space or control character, not a Windows device name.
bool cairn_valid_id(const std::string& s);

// The session name a nexus session writes in the AI's own store (v1 src/server/home.cpp cairnSessionName).
std::string cairn_session_name(const std::string& session_id);

// Plans one call: picks the stores from the caller's bound session and the roster, never from args. False with why
// when the call cannot run (no helper or store root, a session ID that is not a safe path part, args that are not an
// object, a request past 1 MiB, or a child sub-agent asking to write).
bool plan_cairn_call(const CallerContext& caller, const JsonValue& args, const CairnToolConfig& cfg,
                     CairnInvocation& out, std::string& why);

// Answers one nexus_cairn call: plan_cairn_call, the policy, then the helper. Its standard output is the answer; a
// failure is its standard error, trimmed (v1 tool-helper.ts); a run past the wait is a timeout with its limit.
BrokerInfraResult handle_cairn(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                               const CairnToolConfig& cfg, ProcessRunner& runner,
                               const std::vector<std::string>& inherited_env);

}  // namespace nexus::app::broker
