// nexus application, layer A7: nexus_roadmap, ported from v1 (main) at parity. See roadmap_tool.h.
#include "app/broker/roadmap_tool.h"

#include <set>
#include <utility>

namespace nexus::app::broker {
namespace {

bool one_of(std::string_view v, std::initializer_list<std::string_view> allowed) {
    for (std::string_view a : allowed) if (v == a) return true;
    return false;
}

bool has_ctrl_or_slash(std::string_view s) {
    for (unsigned char c : s) if (c < 0x20 || c == 0x7f || c == '/' || c == '\\') return true;
    return false;
}

std::string trimmed(std::string_view s) {
    const auto ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; };
    std::size_t b = 0, e = s.size();
    while (b < e && ws(s[b])) ++b;
    while (e > b && ws(s[e - 1])) --e;
    return std::string(s.substr(b, e - b));
}

BrokerInfraResult refusal(const CallerContext& caller, std::string action, std::string cap, std::string why) {
    return BrokerInfraResult{false, true, std::move(why), std::move(cap), std::string(kRoadmapHelper), std::move(action),
                             caller.access_domain(), {}};
}

}  // namespace

const char* roadmap_tool_description() {
    return "Generate an example roadmap, render Markdown, or check a page for drift. Without pagePath, render returns "
           "the Markdown: save it with your project file tools.";
}

const char* roadmap_tool_schema() {
    return R"({"type":"object","required":["action"],"additionalProperties":false,"properties":{)"
           R"("action":{"enum":["example","render","check","help","version"],"type":"string"},)"
           R"("topic":{"type":"string","enum":["example","render","check","form"]},)"
           R"("data":{"type":"string","description":"Contents of roadmap.sexp for render or check"},)"
           R"("page":{"type":"string","description":"Existing Markdown, including hand-written prose"},)"
           R"("dataPath":{"type":"string","description":"The roadmap data's path in your project, e.g. docs/roadmap.sexp, in place of data"},)"
           R"("pagePath":{"type":"string","description":"The page's path in your project, e.g. ROADMAP.md, in place of page; render writes it"},)"
           R"("source":{"type":"string","description":"Relative link from the page to the source data"},)"
           R"("evidence":{"type":"object","additionalProperties":{"type":"string"},"description":"Evidence filenames mapped to contents, applied in filename order"}}})";
}

std::string roadmap_project_dir(const CallerContext& caller, const BrokerDirectory& dir) {
    if (dir.ai_work_root_base.empty() || caller.ai_name.empty() || caller.ai_name == "." || caller.ai_name == ".." ||
        has_ctrl_or_slash(caller.ai_name) || dir.ai_work_root_base.find('\0') != std::string::npos) {
        return {};
    }
    std::string base = dir.ai_work_root_base;
    while (base.size() > 1 && base.back() == '/') base.pop_back();
    return base + "/" + caller.ai_name;
}

bool prepare_roadmap_call(const CallerContext& caller, const JsonValue& args, const BrokerDirectory& dir,
                          RoadmapCall& out, std::string& why) {
    out = RoadmapCall{};
    if (!args.is_object()) {
        why = "nexus_roadmap: arguments must be a JSON object";
        return false;
    }
    static const std::set<std::string_view> kStrings = {"data", "page", "dataPath", "pagePath", "source"};
    for (const auto& kv : args.object_val) {
        const std::string& k = kv.first;
        const JsonValue& v = kv.second;
        if (k == "action") {
            if (!v.is_string() || !one_of(v.string_val, {"example", "render", "check", "help", "version"})) {
                why = "nexus_roadmap: action is one of example, render, check, help and version";
                return false;
            }
        } else if (k == "topic") {
            if (!v.is_string() || !one_of(v.string_val, {"example", "render", "check", "form"})) {
                why = "nexus_roadmap: topic is one of example, render, check and form";
                return false;
            }
        } else if (kStrings.count(k)) {
            if (!v.is_string()) {
                why = "nexus_roadmap: " + k + " must be a string";
                return false;
            }
        } else if (k == "evidence") {
            if (!v.is_object()) {
                why = "nexus_roadmap: evidence maps filenames to contents";
                return false;
            }
            for (const auto& ev : v.object_val) {
                if (!ev.second.is_string()) {
                    why = "nexus_roadmap: evidence '" + ev.first + "' must be a string";
                    return false;
                }
            }
        } else {
            // v1's own wording (tools/roadmap call.go mcpCall), so the next call is right.
            why = "Invalid roadmap request (unknown field \"" + k +
                  "\"): nexus_roadmap takes action, topic, data, dataPath, page, pagePath, source and evidence";
            return false;
        }
    }
    if (!args.get_string("action", out.action)) {
        why = "nexus_roadmap: action is required (example, render, check, help or version)";
        return false;
    }
    std::string page_path;
    out.writes = out.action == "render" && args.get_string("pagePath", page_path) && !page_path.empty();
    out.argv_tail.emplace_back("mcp-call");
    const std::string project = roadmap_project_dir(caller, dir);
    if (!project.empty()) out.argv_tail.push_back(project);
    out.stdin_json = dump_json(args);
    // v1's driver bound (drivers/claude/src/tool-helper.ts, tool_helper.py call): the request it hands the helper.
    if (out.stdin_json.size() > kRoadmapRequestLimitBytes) {
        why = "Tool request exceeds 1 MiB";
        return false;
    }
    return true;
}

RoadmapAnswer roadmap_answer(const CommandOutput& out, int timeout_seconds) {
    if (out.timed_out) {
        return {false, "Timed out after " + std::to_string(timeout_seconds) + " s (the limit), killed: " +
                           std::string(kRoadmapHelper) + " did not answer in time."};
    }
    if (!out.spawn_error.empty()) {
        return {false, "NOVA BRIDGE ERROR (" + std::string(kRoadmapHelper) + "): " + out.spawn_error};
    }
    if (out.exit_code != 0) return {false, trimmed(out.stderr_text)};
    return {true, out.stdout_text};
}

BrokerInfraResult handle_roadmap(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                 const BrokerDirectory& dir, ProcessRunner& runner, const std::string& bin_dir,
                                 std::vector<std::string> env) {
    const std::string cap = "bridge." + std::string(kRoadmapToolName);
    RoadmapCall call;
    std::string why;
    if (!prepare_roadmap_call(caller, args, dir, call, why)) {
        std::string action;
        if (args.is_object()) args.get_string("action", action);
        return refusal(caller, action, cap, why);
    }
    PolicyQuery pq{caller, std::string(kRoadmapToolName), call.action, std::string(kRoadmapHelper), call.writes, args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) {
        return BrokerInfraResult{false, true, dec.reason, dec.capability, std::string(kRoadmapHelper), call.action,
                                 dec.domain, dec.key_names};
    }
    CommandSpec spec;
    spec.program = bin_dir + "/" + std::string(kRoadmapHelper);
    spec.argv.push_back(spec.program);
    spec.argv.insert(spec.argv.end(), call.argv_tail.begin(), call.argv_tail.end());
    spec.env = std::move(env);
    const RoadmapAnswer a = roadmap_answer(runner.run(spec, kRoadmapTimeoutSeconds, call.stdin_json),
                                           kRoadmapTimeoutSeconds);
    return BrokerInfraResult{a.ok, false, a.text.empty() && !a.ok ? std::string("nova-roadmap failed") : a.text,
                             dec.capability, std::string(kRoadmapHelper), call.action, dec.domain, dec.key_names};
}

}  // namespace nexus::app::broker
