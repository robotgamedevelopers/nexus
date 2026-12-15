// nexus application, layer A7: nexus_cairn at parity with v1 (main), through v1's own nexus-cairn helper.
#include "app/broker/cairn_tool.h"

#include <cctype>
#include <cstdint>
#include <set>
#include <string_view>

namespace nexus::app::broker {

const char* const kCairnToolDescription =
    "Keep and search private notes for this nexus session. Append with a stable entry ID, read its exact text with "
    "receipt, list recent IDs with index, or search by keywords. When your home keeps its own cairns, notes go there "
    "(session nexus-<id>), search covers every session you kept, and import copies in this session's notes nexus "
    "held before.";

const char* const kCairnInputSchema =
    R"J({"type":"object","required":["action"],"additionalProperties":false,"properties":{)J"
    R"J("action":{"type":"string","enum":["append","receipt","index","search","open","stats","check","verify","document-search","self-talk","version","import"]},)J"
    R"J("files":{"type":"object","additionalProperties":{"type":"string"},"description":"Relative Markdown filenames mapped to document text for inspection"},)J"
    R"J("links":{"type":"string","enum":["gate","info"]},)J"
    R"J("coverage":{"type":"array","items":{"type":"string"}},)J"
    R"J("frontmatter":{"type":"array","items":{"type":"string"}},)J"
    R"J("exclude":{"type":"array","items":{"type":"string"}},)J"
    R"J("exempt":{"type":"array","items":{"type":"string"}},)J"
    R"J("entry":{"type":"string","description":"Note ID for append or receipt"},)J"
    R"J("text":{"type":"string","description":"Exact note or draft text for append, check or self-talk"},)J"
    R"J("query":{"type":"string","description":"Keywords for search"},)J"
    R"J("limit":{"type":"integer","minimum":1,"maximum":100,"description":"Maximum index or search results (default 20)"}}})J";

namespace {

// Decodes one UTF-8 code point at s[i]; false on a malformed, overlong or surrogate sequence.
bool next_rune(const std::string& s, std::size_t& i, std::uint32_t& r) {
    const auto b = [&](std::size_t k) { return static_cast<unsigned char>(s[k]); };
    const unsigned char c = b(i);
    std::size_t n = 0;
    if (c < 0x80) { r = c; i += 1; return true; }
    if ((c & 0xE0) == 0xC0) { r = c & 0x1Fu; n = 1; }
    else if ((c & 0xF0) == 0xE0) { r = c & 0x0Fu; n = 2; }
    else if ((c & 0xF8) == 0xF0) { r = c & 0x07u; n = 3; }
    else return false;
    if (i + n >= s.size()) return false;
    for (std::size_t k = 1; k <= n; ++k) {
        if ((b(i + k) & 0xC0) != 0x80) return false;
        r = (r << 6) | (b(i + k) & 0x3Fu);
    }
    static constexpr std::uint32_t kMin[4] = {0, 0x80, 0x800, 0x10000};
    if (r < kMin[n] || r > 0x10FFFF || (r >= 0xD800 && r <= 0xDFFF)) return false;
    i += n + 1;
    return true;
}

// Go's unicode.IsSpace or unicode.IsControl.
bool space_or_control(std::uint32_t r) {
    if (r < 0x20 || (r >= 0x7F && r <= 0x9F)) return true;
    switch (r) {
        case 0x20: case 0xA0: case 0x1680: case 0x2028: case 0x2029: case 0x202F: case 0x205F: case 0x3000:
            return true;
        default:
            return r >= 0x2000 && r <= 0x200A;
    }
}

std::string lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool windows_device(std::string_view base) {
    const std::string b = lower_ascii(base);
    if (b == "con" || b == "prn" || b == "aux" || b == "nul") return true;
    return b.size() == 4 && (b.rfind("com", 0) == 0 || b.rfind("lpt", 0) == 0) && b[3] >= '1' && b[3] <= '9';
}

// A run's environment: nothing of the server's but what the helper needs (v1 tool-helper.ts helperEnv): the wall's
// own settings, and TMPDIR, where inspection of an own store builds its documents.
std::vector<std::string> cairn_env(const std::vector<std::string>& inherited) {
    std::vector<std::string> env = {"PATH=/usr/bin:/bin"};
    for (const std::string& kv : inherited) {
        for (const char* k : {"HOME=", "TMPDIR=", "NEXUS_WALL_READ=", "NEXUS_WALL_WRITE=", "NEXUS_WALL_DENY="}) {
            if (kv.rfind(k, 0) == 0) env.push_back(kv);
        }
    }
    return env;
}

std::string trim(std::string s) {
    const auto ws = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; };
    while (!s.empty() && ws(s.back())) s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && ws(s[i])) ++i;
    return s.substr(i);
}

BrokerInfraResult cairn_refusal(const std::string& action, const CallerContext& caller, std::string why) {
    return BrokerInfraResult{false, true, std::move(why), "cairn" + (action.empty() ? std::string() : "." + action),
                             "nexus-cairn", action, caller.access_domain(), {}};
}

}  // namespace

bool cairn_valid_id(const std::string& s) {
    if (s.empty() || s.size() > 128 || s.find("..") != std::string::npos || s.back() == '.') return false;
    if (s.find_first_not_of('.') == std::string::npos) return false;
    if (s.find_first_of("/\\:*?\"<>|") != std::string::npos) return false;
    for (std::size_t i = 0; i < s.size();) {
        std::uint32_t r = 0;
        if (!next_rune(s, i, r) || space_or_control(r)) return false;
    }
    return !windows_device(std::string_view(s).substr(0, s.find('.')));
}

std::string cairn_session_name(const std::string& session_id) { return "nexus-" + session_id; }

bool plan_cairn_call(const CallerContext& caller, const JsonValue& args, const CairnToolConfig& cfg,
                     CairnInvocation& out, std::string& why) {
    out = CairnInvocation{};
    if (!args.is_object()) {
        why = "arguments must be a JSON object";
        return false;
    }
    args.get_string("action", out.action);
    out.writes = out.action == "append" || out.action == "open" || out.action == "import";
    // A child sub-agent reads its parent's notes and never writes them (v2 security floor, kept here as a guard).
    if (caller.is_child && out.writes) {
        why = "SEC REFUSED: child subagents cannot open, append or import session cairns";
        return false;
    }
    if (cfg.helper.empty() || cfg.store_root.empty()) {
        why = "nexus_cairn is not available: this server has no nexus-cairn helper or cairn store";
        return false;
    }
    // The session is the server's binding: a path part under the store root, so held to the store's own ID rule.
    if (!cairn_valid_id(caller.session_id)) {
        why = "nexus_cairn: this session has no valid ID for its notes";
        return false;
    }
    out.stdin_json = dump_json(args);
    if (out.stdin_json.size() > kCairnMaxRequestBytes) {
        why = "Tool request exceeds 1 MiB";
        return false;
    }
    std::string root = cfg.store_root;
    while (root.size() > 1 && root.back() == '/') root.pop_back();
    const std::string per_session = root + "/" + caller.session_id;
    const std::string own = cfg.own_cairns ? cfg.own_cairns(caller.ai_name) : std::string();
    out.argv = {cfg.helper, "mcp-call"};
    if (own.empty()) {
        out.argv.push_back(per_session);
    } else {
        out.argv.push_back(own);
        out.argv.push_back(cairn_session_name(caller.session_id));
        out.argv.push_back(per_session);
    }
    return true;
}

BrokerInfraResult handle_cairn(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                               const CairnToolConfig& cfg, ProcessRunner& runner,
                               const std::vector<std::string>& inherited_env) {
    CairnInvocation inv;
    std::string why;
    if (!plan_cairn_call(caller, args, cfg, inv, why)) return cairn_refusal(inv.action, caller, why);

    const PolicyQuery pq{caller, "nexus_cairn", inv.action, "nexus-cairn", inv.writes, args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) {
        return BrokerInfraResult{false, true, dec.reason, dec.capability, "nexus-cairn", inv.action, dec.domain,
                                 dec.key_names};
    }

    CommandSpec spec;
    spec.program = inv.argv.front();
    spec.argv = inv.argv;
    spec.env = cairn_env(inherited_env);
    const CommandOutput run = runner.run(spec, kCairnTimeoutSeconds, inv.stdin_json);
    BrokerInfraResult res{false, false, {}, dec.capability, "nexus-cairn", inv.action, dec.domain, dec.key_names};
    if (!run.spawn_error.empty()) {
        res.text = "nexus-cairn could not start: " + run.spawn_error;
    } else if (run.timed_out) {
        res.text = "Timed out after " + std::to_string(kCairnTimeoutSeconds) +
                   " s (the limit), killed: nexus-cairn did not answer in time.";
    } else if (run.exit_code != 0) {
        res.text = trim(run.stderr_text);
        if (res.text.empty()) res.text = "Tool helper failed";
    } else {
        res.ok = true;
        res.text = run.stdout_text;
    }
    return res;
}

}  // namespace nexus::app::broker
