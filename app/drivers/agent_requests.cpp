#include "agent_requests.h"
#include "muse_admission.h"

#include "adapters.h"

#include <charconv>
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <utility>

namespace nexus::app::drivers {

namespace agent_requests {

namespace {

const JsonValue& empty_object() {
    static const JsonValue kEmpty = JsonValue::object();
    return kEmpty;
}

// The member as an object, or the empty object (v1 read a missing member as {}; v2 reads a wrong-typed one so too,
// where v1 raised).
const JsonValue& object_or_empty(const JsonValue& v, std::string_view key) {
    const JsonValue* m = v.get(key);
    return (m && m->is_object()) ? *m : empty_object();
}

bool str_eq(const JsonValue* v, std::string_view s) {
    const std::string* p = v ? v->as_string() : nullptr;
    return p && *p == s;
}

bool served_with_prefix(const JsonValue* name, std::string_view prefix, const std::set<std::string>& served) {
    const std::string* s = name ? name->as_string() : nullptr;
    if (!s || s->compare(0, prefix.size(), prefix) != 0) return false;
    return served.count(s->substr(prefix.size())) != 0;
}

// v1.0.80 project_tools.SERVER_ALIAS: nexus_project(?:_[0-9a-f]{8})?, matched whole.
bool is_nexus_project_server(const JsonValue* v) {
    const std::string* s = v ? v->as_string() : nullptr;
    if (!s) return false;
    constexpr std::string_view kBase = "nexus_project";
    if (s->compare(0, kBase.size(), kBase) != 0) return false;
    if (s->size() == kBase.size()) return true;
    if (s->size() != kBase.size() + 9 || (*s)[kBase.size()] != '_') return false;
    for (std::size_t i = kBase.size() + 1; i < s->size(); ++i) {
        const char c = (*s)[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

// One line, at most 300 characters, of a refusal's own words (v1 driver.py refused()): runs of whitespace are one
// space, control characters are spaces.
std::string refusal_words(const JsonValue& err) {
    const JsonValue* m = err.is_object() ? err.get("message") : nullptr;
    const std::string* text = m ? m->as_string() : nullptr;
    std::string out;
    if (!text) return out;
    bool gap = false;
    for (char c : *text) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u <= 0x20 || u == 0x7f) {
            gap = !out.empty();
            continue;
        }
        if (gap) out.push_back(' ');
        gap = false;
        out.push_back(c);
    }
    return out.size() > 300 ? out.substr(0, 300) : out;
}

// Every line nexus owes the harness passes here: one over what the harness's stdin takes would be cut by the session
// manager and never arrive. It is replaced by the fallback (a refusal of that one request) when that fits, and when
// even that does not (an id too long to echo), only the server's log says so: nothing can answer it.
void push_line(const Context& ctx, Answer& out, std::string line, std::string fallback, std::string_view what) {
    const std::size_t max = ctx.max_reply_bytes;
    if (!max || line.size() <= max) {
        out.replies.push_back(std::move(line));
    } else if (!fallback.empty() && fallback.size() <= max) {
        out.replies.push_back(std::move(fallback));
    } else {
        out.log.push_back("nexus-driver: " + std::string(harness_name(ctx.harness)) + ": " + std::string(what) +
                          " is " + std::to_string(line.size()) + " bytes, over the " + std::to_string(max) +
                          " its stdin takes, so it is not sent");
    }
}

void push_rpc(const Context& ctx, Answer& out, std::string line, const JsonValue& id, std::string_view what) {
    std::string refusal = jsonrpc_error_line(id, kInvalidParamsCode, kInvalidParamsMessage);
    if (refusal == line) refusal.clear();
    push_line(ctx, out, std::move(line), std::move(refusal), what);
}

// v1 driver.py refused(): the harness's own words for a refusal of one of nexus's calls.
std::string refused(std::string_view method, const JsonValue& err) {
    const std::string words = refusal_words(err);
    return "The harness refused " + std::string(method) + (words.empty() ? std::string(".") : ": " + words);
}

// The number of one of nexus's own requests, from its id; nothing for an id nexus never makes.
std::optional<std::uint64_t> own_number(std::string_view id, std::string_view prefix) {
    const std::string_view digits = id.substr(prefix.size());
    std::uint64_t n = 0;
    const auto r = std::from_chars(digits.data(), digits.data() + digits.size(), n);
    if (r.ec != std::errc{} || r.ptr != digits.data() + digits.size() || std::to_string(n) != digits) return std::nullopt;
    return n;
}

} // namespace

bool is_grok_worker_type(std::string_view type_name) {
    constexpr std::string_view kWorker = "nexus-worker";
    if (type_name.compare(0, kWorker.size(), kWorker) != 0) return false;
    if (type_name.size() == kWorker.size()) return true;
    const std::string_view rest = type_name.substr(kWorker.size());
    if (rest.size() < 2 || rest.size() > 17 || rest.front() != '-') return false;
    for (char c : rest.substr(1)) {
        if (c < 'a' || c > 'z') return false;
    }
    return true;
}

JsonValue acp_permission_outcome(const JsonValue& params, std::string_view session,
                                 const std::set<std::string>& served) {
    const JsonValue& call = object_or_empty(params, "toolCall");
    const JsonValue& args = object_or_empty(call, "args");
    const JsonValue* name = call.get("name");
    const bool name_none = !name || name->is_null();
    // ACP uses a dispatcher for a fresh session and can name the tool directly on resume.
    bool registered = served_with_prefix(name, "mcp_nexus_project_", served);
    const JsonValue* raw = call.get("rawInput");
    if (str_eq(name, "call_mcp_tool")) {
        const JsonValue* tool = args.get("ToolName");
        const std::string* tool_s = tool ? tool->as_string() : nullptr;
        registered = is_nexus_project_server(args.get("ServerName")) && tool_s && served.count(*tool_s) &&
                     raw && *raw == args;
    }
    // Grok reaches MCP tools only through its use_tool meta-tool, naming the catalog key server__tool; a served
    // tool's bare name is let through (Grok fails that call itself, and the turn goes on).
    const JsonValue* meta = call.get("_meta");
    const bool meta_obj = meta && meta->is_object();
    const JsonValue* xtool = meta_obj ? meta->get("x.ai/tool") : nullptr;
    const bool xtool_obj = xtool && xtool->is_object();
    if (name_none && raw && raw->is_object() && str_eq(raw->get("variant"), "UseTool") && meta_obj) {
        const JsonValue* tool_name = raw->get("tool_name");
        const std::string* tn = tool_name ? tool_name->as_string() : nullptr;
        const bool bare = tn && served.count(*tn);
        registered = xtool_obj && str_eq(xtool->get("name"), "use_tool") && !served.empty() &&
                     (served_with_prefix(tool_name, "nexus_project__", served) || bare);
    }
    // Grok asks before its task tool starts a sub-agent: only the worker types, which have the parent's tools and no
    // others; Grok's general-purpose type (an omitted subagent_type) has every built-in tool, so it is refused.
    if (name_none && !served.empty() && raw && raw->is_object() && str_eq(raw->get("variant"), "Task") && meta_obj &&
        xtool_obj && str_eq(xtool->get("name"), "task")) {
        const JsonValue* type = raw->get("subagent_type");
        const std::string* ts = type ? type->as_string() : nullptr;
        registered = ts && is_grok_worker_type(*ts);
    }
    const bool allowed = !session.empty() && str_eq(params.get("sessionId"), session) && registered;
    // Anything else is rejected, and only that call: "cancelled" cancels the prompt.
    const std::string_view kind = allowed ? "allow_once" : "reject_once";
    if (const JsonValue* options = params.get("options"); options && options->is_array()) {
        for (const JsonValue& o : *options->as_array()) {
            if (!o.is_object() || !str_eq(o.get("kind"), kind)) continue;
            const JsonValue* id = o.get("optionId");
            if (!id || !id->is_string()) continue;
            JsonValue::Object outcome;
            outcome["outcome"] = "selected";
            outcome["optionId"] = *id;
            return JsonValue(std::move(outcome));
        }
    }
    JsonValue::Object outcome;
    outcome["outcome"] = "cancelled";
    return JsonValue(std::move(outcome));
}

std::optional<std::string> muse_choice(const JsonValue& params, std::string_view session,
                                       const std::set<std::string>& served) {
    std::vector<const JsonValue*> choices;
    if (const JsonValue* av = params.get("availableChoices"); av && av->is_array()) {
        for (const JsonValue& c : *av->as_array()) {
            const JsonValue* id = c.is_object() ? c.get("choiceId") : nullptr;
            if (id && id->is_string()) choices.push_back(&c);
        }
    }
    const JsonValue* subject = params.get("subject");
    const JsonValue* tool = params.get("toolName");
    const JsonValue* subject_tool = (subject && subject->is_object()) ? subject->get("toolName") : nullptr;
    // v1 compares subject.toolName with toolName as Python values: both missing compare equal, and then toolName is
    // not a served name, so the call is refused either way.
    const bool same_tool = (subject_tool == nullptr && tool == nullptr) ||
                           (subject_tool && tool && *subject_tool == *tool);
    if (!session.empty() && str_eq(params.get("sessionId"), session) && subject && subject->is_object() &&
        str_eq(subject->get("kind"), "tool") && same_tool && served_with_prefix(tool, "mcp__nexus__", served)) {
        for (const JsonValue* c : choices) {
            if (str_eq(c->get("decision"), "approved") && str_eq(c->get("scope"), "once")) {
                return *c->get("choiceId")->as_string();
            }
        }
    }
    const JsonValue* first_reject = nullptr;
    for (const JsonValue* c : choices) {
        if (!str_eq(c->get("decision"), "abort") && !str_eq(c->get("decision"), "denied")) continue;
        if (str_eq(c->get("scope"), "once")) return *c->get("choiceId")->as_string();
        if (!first_reject) first_reject = c;
    }
    if (first_reject) return *first_reject->get("choiceId")->as_string();
    return std::nullopt;
}

std::string jsonrpc_result_line(const JsonValue& id, JsonValue result) {
    JsonValue::Object o;
    o["jsonrpc"] = "2.0";
    o["id"] = id;
    o["result"] = std::move(result);
    return JsonValue(std::move(o)).dump();
}

std::string jsonrpc_error_line(const JsonValue& id, std::int64_t code, std::string_view message) {
    JsonValue::Object err;
    err["code"] = JsonValue(code);
    err["message"] = std::string(message);
    JsonValue::Object o;
    o["jsonrpc"] = "2.0";
    o["id"] = id;
    o["error"] = JsonValue(std::move(err));
    return JsonValue(std::move(o)).dump();
}

std::string claude_success_line(std::string_view request_id, JsonValue response) {
    JsonValue::Object r;
    r["subtype"] = "success";
    r["request_id"] = std::string(request_id);
    r["response"] = std::move(response);
    JsonValue::Object o;
    o["type"] = "control_response";
    o["response"] = JsonValue(std::move(r));
    return JsonValue(std::move(o)).dump();
}

std::string claude_error_line(std::string_view request_id, std::string_view error) {
    JsonValue::Object r;
    r["subtype"] = "error";
    r["request_id"] = std::string(request_id);
    r["error"] = std::string(error);
    JsonValue::Object o;
    o["type"] = "control_response";
    o["response"] = JsonValue(std::move(r));
    return JsonValue(std::move(o)).dump();
}

std::string muse_command_id(std::uint64_t now_ms, std::uint64_t n) {
    // UUIDv7 layout: 48 bits of Unix milliseconds, version 7, 12 bits, variant 10, 62 bits. The 74 bits after the
    // time carry n, which is unique per adapter.
    const unsigned long long ms = static_cast<unsigned long long>(now_ms & 0xFFFFFFFFFFFFULL);
    const unsigned rand_a = static_cast<unsigned>((n >> 62) & 0x0FFFu);
    const unsigned long long rand_b = static_cast<unsigned long long>(n & 0x3FFFFFFFFFFFFFFFULL);
    char buf[64];
    std::snprintf(buf, sizeof buf, "%08llx-%04llx-7%03x-%04llx-%012llx", ms >> 16, ms & 0xFFFFULL, rand_a,
                  0x8000ULL | ((rand_b >> 48) & 0x3FFFULL), rand_b & 0xFFFFFFFFFFFFULL);
    return buf;
}

bool answer_jsonrpc_request(const JsonValue& doc, const Context& ctx, Answer& out) {
    const JsonValue* id = doc.get("id");
    const JsonValue* method = doc.get("method");
    if (!id || !method) return false;
    const std::string* m = method->as_string();
    const JsonValue* params = doc.get("params");
    static const std::set<std::string> kNone;
    const std::set<std::string>& served = ctx.served ? *ctx.served : kNone;

    if (m && *m == "session/request_permission") {
        if (!params || !params->is_object()) {
            push_rpc(ctx, out, jsonrpc_error_line(*id, kInvalidParamsCode, kInvalidParamsMessage), *id,
                     "the refusal of a malformed session/request_permission");
            return true;
        }
        JsonValue outcome = acp_permission_outcome(*params, ctx.session, served);
        if (auto said = format_grok_permission_refusal(*params, outcome)) out.log.push_back(std::move(*said));
        JsonValue::Object result;
        result["outcome"] = std::move(outcome);
        push_rpc(ctx, out, jsonrpc_result_line(*id, JsonValue(std::move(result))), *id,
                 "the answer to session/request_permission");
        return true;
    }
    if (m && *m == "approval/request" && params && params->is_object()) {
        // Muse asks, takes a receipt, and waits for approval/decide naming one of its own choices.
        push_rpc(ctx, out, jsonrpc_result_line(*id, JsonValue::object()), *id, "the receipt of approval/request");
        if (ctx.muse) ctx.muse->decide(*params, "approval/request", ctx, out);
        return true;
    }
    push_rpc(ctx, out, jsonrpc_error_line(*id, kNoCapabilityCode, kNoCapabilityMessage), *id,
             "the refusal of an unknown request");
    out.log.push_back("nexus-driver: " + std::string(harness_name(ctx.harness)) + " asked " +
                      (m ? "for " + proto::sanitize_child_label(*m) : std::string("with a method that is no string")) +
                      ", which nexus does not serve: refused (" + std::to_string(kNoCapabilityCode) + ")");
    return true;
}

bool MuseApprovals::sweeping(const Context& ctx) {
    return ctx.harness == Harness::Muse && !ctx.session.empty() && ctx.served && !ctx.served->empty();
}

std::vector<MuseApprovals::Decided> MuseApprovals::decided() const {
    std::vector<Decided> out;
    for (const auto& [_, d] : decided_) out.push_back(d);
    return out;
}

std::vector<MuseApprovals::Deciding> MuseApprovals::deciding() const {
    std::vector<Deciding> out;
    for (const auto& [_, d] : deciding_) out.push_back(d);
    return out;
}

void MuseApprovals::forget(const std::string& approval) {
    ++entries_read_;
    const auto at = decided_at_.find(approval);
    if (at == decided_at_.end()) return;
    decided_.erase(at->second);
    decided_at_.erase(at);
}

void MuseApprovals::decide(const JsonValue& params, std::string_view source, const Context& ctx, Answer& out) {
    const JsonValue* approval_v = params.get("approvalId");
    const std::string* approval = approval_v ? approval_v->as_string() : nullptr;
    if (!approval) return;
    const JsonValue* requirement_v = params.get("currentRequirementId");
    const JsonValue requirement = requirement_v ? *requirement_v : JsonValue(nullptr);
    const std::string key = requirement.dump();  // objects keep their keys sorted: v1's json.dumps(sort_keys=True)
    ++entries_read_;
    const auto had = decided_at_.find(*approval);
    if (!faults_.no_dedupe && had != decided_at_.end() && decided_.at(had->second).requirement == key) return;
    static const std::set<std::string> kNone;
    const auto choice = muse_choice(params, ctx.session, ctx.served ? *ctx.served : kNone);
    if (!choice) return;
    const std::uint64_t n = decisions_ + 1;
    const std::string ident = std::string(kDecideIdPrefix) + std::to_string(n);
    const JsonValue* tool_v = params.get("toolName");
    const std::string tool = (tool_v && tool_v->is_string()) ? *tool_v->as_string() : "?";
    JsonValue::Object p;
    p["sessionId"] = params.get("sessionId") ? *params.get("sessionId") : JsonValue(nullptr);
    p["approvalId"] = *approval;
    p["choiceId"] = *choice;
    p["commandId"] = muse_command_id(ctx.now_ms, n);
    p["requirementId"] = requirement;
    JsonValue::Object o;
    o["jsonrpc"] = "2.0";
    o["id"] = ident;
    o["method"] = "approval/decide";
    o["params"] = JsonValue(std::move(p));
    std::string line = JsonValue(std::move(o)).dump();
    // A decide too long to send is said and not recorded, so nothing claims it was decided.
    if (ctx.max_reply_bytes && line.size() > ctx.max_reply_bytes) {
        push_line(ctx, out, std::move(line), {}, "the approval/decide for approval " +
                                                     proto::sanitize_child_label(*approval));
        return;
    }
    // v1: the oldest go first while the ledger is at its capacity, then the approval's requirement is set (in its
    // place when it is there still, else at the end).
    while (faults_.evict_late ? decided_.size() > capacity_ : decided_.size() >= capacity_)
        forget(std::string(decided_.begin()->second.approval));
    ++entries_read_;
    if (const auto at = decided_at_.find(*approval); at != decided_at_.end()) {
        decided_.at(at->second).requirement = key;
    } else {
        decided_at_[*approval] = ++decided_seq_;
        decided_.emplace(decided_seq_, Decided{*approval, key});
    }
    decisions_ = n;
    while (faults_.evict_late ? deciding_.size() > capacity_ : deciding_.size() >= capacity_)
        deciding_.erase(deciding_.begin());
    deciding_.emplace(n, Deciding{ident, *approval, tool});
    if (source != "approval/request") {
        out.log.push_back("muse: approval " + proto::sanitize_child_label(*approval) + " for " +
                          proto::sanitize_child_label(tool) +
                          " came with no approval/request from the harness; decided " +
                          proto::sanitize_child_label(*choice) + " from " + std::string(source));
    }
    out.replies.push_back(std::move(line));
}

void MuseApprovals::sweep(const Context& ctx, Answer& out) {
    if (faults_.no_sweep) return;
    JsonValue::Object p;
    p["sessionId"] = std::string(ctx.session);
    JsonValue::Object o;
    o["jsonrpc"] = "2.0";
    o["id"] = std::string(kPendingIdPrefix) + std::to_string(sweeps_ + 1);
    o["method"] = "approval/listPending";
    o["params"] = JsonValue(std::move(p));
    std::string line = JsonValue(std::move(o)).dump();
    ++sweeps_;
    if (!ctx.max_reply_bytes || line.size() <= ctx.max_reply_bytes) open_sweeps_.insert(sweeps_);
    while (open_sweeps_.size() > kMaxDecided) open_sweeps_.erase(open_sweeps_.begin());
    last_sweep_ms_ = ctx.now_ms;
    sweep_due_ms_.reset();
    push_line(ctx, out, std::move(line), {}, "the approval/listPending read");
}

void MuseApprovals::tick(const Context& ctx, Answer& out) {
    if (!sweeping(ctx)) return;
    // A decide Muse could not admit is decided again by a sweep soon
    // (muse_admission.h, v1 ADMISSION_REDECIDE_SECONDS), not at the next
    // quiet sweep. A cancel ends the waiting (cancel_admission).
    if (sweep_due_ms_ && ctx.now_ms >= *sweep_due_ms_) {
        sweep_due_ms_.reset();
        sweep(ctx, out);
        return;
    }
    // v1 Rpc.readline: the first read starts the clock; then the sweep is due after kQuietMs with no line since the
    // later of the last line and the last sweep, and after kSweepMs since the last sweep however busy Muse is.
    if (!last_sweep_ms_) {
        last_sweep_ms_ = ctx.now_ms;
        return;
    }
    const auto since = [&](std::uint64_t t) { return ctx.now_ms > t ? ctx.now_ms - t : 0; };
    const std::uint64_t quiet_from = std::max(*last_sweep_ms_, last_line_ms_.value_or(0));
    if (since(*last_sweep_ms_) >= kSweepMs || since(quiet_from) >= kQuietMs) sweep(ctx, out);
}

bool MuseApprovals::on_line(const JsonValue& doc, const Context& ctx, Answer& out) {
    last_line_ms_ = ctx.now_ms;
    if (sweeping(ctx) && !last_sweep_ms_) last_sweep_ms_ = ctx.now_ms;
    const JsonValue* method = doc.get("method");
    const JsonValue* id = doc.get("id");
    const std::string* sid = id ? id->as_string() : nullptr;
    if (!method && sid && sid->compare(0, kDecideIdPrefix.size(), kDecideIdPrefix) == 0) {
        // The answer to one of nexus's decides: the outcome comes as events. A refusal leaves the approval pending:
        // it is said, and forgotten so the next sweep decides it again.
        std::string approval = "None", tool = "?";
        bool known = false;
        ++entries_read_;
        const auto n = own_number(*sid, kDecideIdPrefix);
        if (const auto it = n ? deciding_.find(*n) : deciding_.end(); it != deciding_.end()) {
            approval = it->second.approval;
            tool = it->second.tool;
            known = true;
            deciding_.erase(it);
        }
        if (const JsonValue* err = doc.get("error")) {
            if (known && !faults_.no_forget) forget(approval);
            if (muse_admission::is_muse_host_busy(*err)) {
                // Not a refusal: Muse could not admit it yet. Decided again
                // by a sweep soon (muse_admission.h), in v1's words.
                ++admission_waits_;
                // Steady refusals never push the retry later: the earliest due time stands (v1 kept the earlier).
                const std::uint64_t due = ctx.now_ms + muse_admission::kAdmissionRedecideMs;
                if (!sweep_due_ms_ || due < *sweep_due_ms_) sweep_due_ms_ = due;
                out.log.push_back(
                    muse_admission::decide_waits_log(approval, tool, muse_admission::busy_words(*err)));
            } else {
                out.log.push_back("muse: the harness refused approval/decide for approval " +
                                  proto::sanitize_child_label(approval) + " (" + proto::sanitize_child_label(tool) +
                                  "): " + refused("approval/decide", *err));
            }
        }
        return true;
    }
    if (!method && sid && sid->compare(0, kPendingIdPrefix.size(), kPendingIdPrefix) == 0) {
        // The answer to a sweep nexus sent, once: each pending approval not yet decided is decided now. Any other line that
        // says it is one is nobody's answer.
        const auto n = own_number(*sid, kPendingIdPrefix);
        if (!n || open_sweeps_.erase(*n) == 0) {
            out.log.push_back("muse: an answer to an approval/listPending nexus did not ask was not read");
            return true;
        }
        if (const JsonValue* err = doc.get("error")) out.log.push_back("muse: " + refused("approval/listPending", *err));
        const JsonValue* result = doc.get("result");
        const JsonValue* rows = (result && result->is_object()) ? result->get("approvals") : nullptr;
        if (rows && rows->is_array()) {
            // The log has the first few, and how many more there were.
            constexpr std::size_t kSaid = 16;
            const std::size_t before = out.log.size();
            std::size_t more = 0;
            for (const JsonValue& row : *rows->as_array()) {
                if (row.is_object()) decide(row, "approval/listPending", ctx, out);
                for (; out.log.size() > before + kSaid; ++more) out.log.pop_back();
            }
            if (more) out.log.push_back("muse: and " + std::to_string(more) + " more from the same approval/listPending");
        }
        return true;
    }
    const JsonValue* params = doc.get("params");
    if (str_eq(method, "approval/requested") && !id && params && params->is_object()) {
        // The view event of an approval that opened, with the request's own params: decided here when its
        // approval/request never came; then read on like any event.
        decide(*params, "approval/requested", ctx, out);
    } else if (str_eq(method, "approval/resolved") && !id && params && params->is_object()) {
        if (const JsonValue* a = params->get("approvalId"); a && a->is_string()) forget(*a->as_string());
    }
    return false;
}

bool answer_claude_control_request(const JsonValue& doc, const Context& ctx, Answer& out) {
    if (!str_eq(doc.get("type"), "control_request")) return false;
    const JsonValue* req = doc.get("request");
    const std::string* subtype = (req && req->is_object() && req->get("subtype")) ? req->get("subtype")->as_string()
                                                                                    : nullptr;
    // A hook_callback is the admin guards' to answer (their PreToolUse hook, hook_calls.h): Claude sends one only for a
    // hook nexus registered in its initialize, so it is left, untaken, for them.
    if (subtype && *subtype == "hook_callback") return false;
    const JsonValue* rid = doc.get("request_id");
    const std::string* request_id = rid ? rid->as_string() : nullptr;
    // With no request_id there is nothing to answer to: the CLI cannot be waiting on it.
    if (!request_id) {
        out.log.push_back("nexus-driver: claude sent a control_request with no request_id; nothing to answer");
        return true;
    }
    if (subtype && *subtype == "can_use_tool") {
        const JsonValue* input = req->get("input");
        if (!input || !input->is_object()) {
            push_line(ctx, out, claude_error_line(*request_id, "can_use_tool without an input object"), {},
                      "the refusal of a malformed can_use_tool");
            return true;
        }
        JsonValue::Object r;
        if (ctx.claude_bypass) {
            r["behavior"] = "allow";
            r["updatedInput"] = *input;
        } else {
            r["behavior"] = "deny";
            r["message"] = "nexus allows no tool call that asks: this session runs without the permission bypass.";
        }
        if (const JsonValue* tu = req->get("tool_use_id"); tu && tu->is_string()) r["toolUseID"] = *tu;
        push_line(ctx, out, claude_success_line(*request_id, JsonValue(std::move(r))),
                  claude_error_line(*request_id, "can_use_tool input too large to allow"), "the answer to can_use_tool");
        return true;
    }
    const std::string what = subtype ? proto::sanitize_child_label(*subtype) : std::string();
    push_line(ctx, out,
              claude_error_line(*request_id,
                                subtype ? "Unsupported control request subtype: " + what : "Malformed control request"),
              {}, "the refusal of a control request");
    out.log.push_back("nexus-driver: claude asked " + (subtype ? "for " + what : std::string("a malformed request")) +
                      ", which nexus does not serve: refused");
    return true;
}

} // namespace agent_requests

JsonValue answer_acp_permission(const JsonValue& params, std::string_view session,
                                const std::vector<std::string>& tools) {
    return agent_requests::acp_permission_outcome(params, session, std::set<std::string>(tools.begin(), tools.end()));
}

} // namespace nexus::app::drivers
