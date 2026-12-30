// v1 parity, PORTS row 7 (v1.0.72, #1747, roadmap t-fn-parity-images): Muse image delivery on prompts, steers and
// MCP results, with one typed input shared by turns and steers.
//
// Drives v2's Muse HarnessAdapter (app/drivers/adapters.cpp) with tests/fixtures/v1-parity/row-07/cases.json and
// compares the wire messages it writes with what v1 (main 01058c7a) writes. Synthetic data only: two invented PNGs
// written into a fresh temporary work directory's incoming/<24 hex>/ folders. No network, no clock, no sockets.
//
// Each check prints PASS or FAIL with its case id; the exit status is 1 when any check fails. The checks expected to
// fail on v2 at 2542e007f are listed in tests/behaviour/v1-parity/row-07/README.md.

#include "adapters.h"
#include "json.h"
#include "../common/v1_check.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include <unistd.h>

#ifndef ROW07_FIXTURE
#error "ROW07_FIXTURE must name tests/fixtures/v1-parity/row-07/cases.json"
#endif

namespace fs = std::filesystem;
using nexus::app::drivers::Harness;
using nexus::app::drivers::HarnessAdapter;
using nexus::app::drivers::JsonValue;
using nexus::app::drivers::CodexImageScope;
using nexus::app::drivers::parse_json;

namespace {

// Each fixture case is a case of its own (its id).
void check(bool ok, const std::string& case_id, const std::string& what, const std::string& detail = {}) {
    v1p::Case kase(case_id);
    if (CHECK_V1(ok, what + (detail.empty() ? "" : "\n     " + detail)))
        std::printf("PASS %s: %s\n", case_id.c_str(), what.c_str());
}

std::string base64_decode(const std::string& in) {
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::string out;
    int buf = 0, bits = 0;
    for (char c : in) {
        const int v = val(c);
        if (v < 0) continue;
        buf = (buf << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buf >> bits) & 0xff));
        }
    }
    return out;
}

JsonValue parse_or_die(const std::string& text, const char* what) {
    JsonValue v;
    SETUP(parse_json(text, v).is_ok(), std::string(what) + " is not JSON: " + text);
    return v;
}

// The fixture's "@<image>" placeholders replaced by that image's base64.
JsonValue resolve(const JsonValue& v, const std::map<std::string, std::string>& b64) {
    if (const auto* s = v.as_string()) {
        if (!s->empty() && (*s)[0] == '@') {
            const auto it = b64.find(s->substr(1));
            if (it != b64.end()) return JsonValue(it->second);
        }
        return v;
    }
    if (const auto* a = v.as_array()) {
        JsonValue::Array out;
        for (const auto& e : *a) out.push_back(resolve(e, b64));
        return JsonValue(std::move(out));
    }
    if (const auto* o = v.as_object()) {
        JsonValue::Object out;
        for (const auto& [k, e] : *o) out[k] = resolve(e, b64);
        return JsonValue(std::move(out));
    }
    return v;
}

const JsonValue* path(const JsonValue* v, std::initializer_list<const char*> keys) {
    for (const char* k : keys) {
        if (v == nullptr) return nullptr;
        v = v->get(k);
    }
    return v;
}

std::string str_of(const JsonValue* v) { return v == nullptr ? std::string("<absent>") : v->dump(); }

bool nonempty_string(const JsonValue* v) { return v != nullptr && v->as_string() && !v->as_string()->empty(); }

struct Workdir {
    fs::path root;
    Workdir() {
        std::string tmpl = (fs::temp_directory_path() / "v1-parity-row07-XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        SETUP(::mkdtemp(buf.data()) != nullptr, "mkdtemp");
        root = fs::canonical(buf.data());  // macOS: /var is a symlink; v2 opens the work dir without following one
    }
    ~Workdir() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    void put(const std::string& relative, const std::string& bytes) const {
        const fs::path p = root / relative;
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
};

// turn/start and turn/steer: the MSP input carries the text, then one image part per paste.
void run_msp_case(const JsonValue& c, const std::map<std::string, std::string>& b64, const Workdir& wd) {
    const std::string id = *c.get_str("id");
    const std::string method = *c.get_str("method");
    const std::string text = *c.get_str("text");
    const JsonValue expect = resolve(*c.get("expect"), b64);

    HarnessAdapter muse(Harness::Muse);
    muse.set_image_scope(CodexImageScope{wd.root.string(), "", {}});
    const std::string line = method == "turn/start"
                                 ? muse.encode_turn_start(11, 1, *c.get_str("sessionId"), text)
                                 : muse.encode_steer(12, 1, 1, *c.get_str("sessionId"), text);
    const JsonValue msg = parse_or_die(line, id.c_str());
    check(msg.get_str("method") == method, id, "method is " + method, "got " + str_of(msg.get("method")));
    const JsonValue* params = msg.get("params");
    check(params != nullptr && params->get_str("sessionId") == expect.get_str("sessionId"), id, "sessionId",
          "got " + str_of(path(params, {"sessionId"})));

    // The image-bearing tail of the input: the prompt or steer text, then its image parts, exactly.
    const auto* want = expect.get("input")->as_array();
    const JsonValue* got_input = path(params, {"input"});
    const auto* got = got_input ? got_input->as_array() : nullptr;
    bool tail_ok = got != nullptr;
    std::size_t want_from = 0;
    // The instructions part is v1's take_instructions (prompt-fresh); its v2 home is the startup context, another
    // row. This row asks for the text and image parts, so compare the parts after it.
    if (c.get("instructions") && c.get("instructions")->as_string()) want_from = 1;
    const std::size_t tail = want->size() - want_from;
    if (tail_ok) tail_ok = got->size() >= tail;
    if (tail_ok) {
        for (std::size_t i = 0; i < tail; ++i) {
            if ((*got)[got->size() - tail + i] != (*want)[want_from + i]) tail_ok = false;
        }
    }
    check(tail_ok, id, "input carries the text then each pasted image as an MSP image part (mediaType, base64Data, "
                       "width, height)",
          "want tail " + JsonValue(JsonValue::Array(want->begin() + static_cast<long>(want_from), want->end())).dump() +
              "\n     got " + str_of(got_input));
    if (want_from == 1) {
        const bool has_instructions = got != nullptr && got->size() == want->size() && (*got)[0] == (*want)[0];
        std::printf("NOTE %s: instructions part %s (v1 sends it on a fresh session; not scored by this row)\n",
                    id.c_str(), has_instructions ? "present" : "absent");
    }

    if (expect.get("displayText")) {
        check(params != nullptr && params->get_str("displayText") == expect.get_str("displayText"), id,
              "displayText is the prompt as typed", "got " + str_of(path(params, {"displayText"})));
    }
    if (expect.get("commandId")) {
        check(nonempty_string(path(params, {"commandId"})), id, "commandId (a fresh UUIDv7) is present",
              "got " + str_of(path(params, {"commandId"})));
    }
    if (expect.get("expectedTurnId")) {
        check(params != nullptr && params->get_str("expectedTurnId") == expect.get_str("expectedTurnId"), id,
              "expectedTurnId names the Muse turn being steered", "got " + str_of(path(params, {"expectedTurnId"})));
    }
}

// The route an MCP image result takes to Muse: nexus's tools served to the session as a line-delimited MCP server.
void run_session_mcp_case(const JsonValue& c, const Workdir& wd) {
    const std::string id = *c.get_str("id");
    const JsonValue& expect = *c.get("expect");
    HarnessAdapter muse(Harness::Muse);

    const JsonValue init = parse_or_die(muse.encode_initialize(1), "initialize");
    const JsonValue* req = path(&init, {"params", "capabilities", "requestedCapabilities"});
    check(req != nullptr && *req == *expect.get("initialize.capabilities.requestedCapabilities"), id,
          "initialize requests the sessionMcp capability", "got " + str_of(req));

    const JsonValue open = parse_or_die(muse.encode_session_open(2, wd.root.string(), "", true), "session/start");
    const JsonValue* want = path(&expect, {"config", "mcpServers", "nexus"});
    const JsonValue* got = path(&open, {"params", "config", "mcpServers", "nexus"});
    const bool framing = got != nullptr && got->get_str("framing") == want->get_str("framing");
    const bool transport = got != nullptr && got->get_str("transport") == want->get_str("transport");
    const JsonValue* args = got ? got->get("args") : nullptr;
    const bool dials = args != nullptr && args->as_array() && !args->as_array()->empty() &&
                       (*args->as_array())[0].as_string() && *(*args->as_array())[0].as_string() == "-U";
    check(framing && transport && dials, id,
          "session/start serves nexus's tools as config.mcpServers.nexus (stdio, nc -U <socket>, lineDelimitedJson)",
          "want " + want->dump() + "\n     got " + str_of(got));
}

// MCP tool replies to Muse. v2 at 2542e007f has no session tool server for Muse to drive: the only tools/call
// surface is the A7 broker (app/broker/mcp_server.cpp make_tool_response), which answers one text item, reached
// through app/engine/engine.cpp. Until a Muse session tool server exists these cases fail by name, with the v1
// expectation, so the port has a target; the port replaces this function with one that drives it.
void run_mcp_reply_case(const JsonValue& c, const std::map<std::string, std::string>& b64) {
    const std::string id = *c.get_str("id");
    check(false, id, "MCP reply to a Muse session keeps the v1 content blocks",
          "no v2 Muse session tool server to drive; v1 expects " + resolve(*c.get("expect"), b64).dump());
}

} // namespace

int main() {
    v1p::card("v1_parity_row07");
    // Muse images on prompts, steers and MCP results are not v1s (row 2.16).
    v1p::expected_fail({
        {"steer-different-paste", "Muse images on prompts, steers and MCP results are not v1s"},
        {"session-serves-mcp", "Muse images on prompts, steers and MCP results are not v1s"},
        {"mcp-image-through-spill-and-reconnect", "Muse images on prompts, steers and MCP results are not v1s"},
        {"mcp-path-is-not-a-paste", "Muse images on prompts, steers and MCP results are not v1s"},
    });
    {
    std::ifstream in(ROW07_FIXTURE, std::ios::binary);
    SETUP(static_cast<bool>(in), std::string("cannot read ") + ROW07_FIXTURE);
    const std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const JsonValue fixture = parse_or_die(raw, "cases.json");

    Workdir wd;
    std::map<std::string, std::string> b64;
    for (const auto& [name, img] : *fixture.get("images")->as_object()) {
        b64[name] = *img.get_str("base64");
        wd.put(*img.get_str("relative"), base64_decode(*img.get_str("base64")));
    }

    for (const auto& c : *fixture.get("cases")->as_array()) {
        const std::string method = *c.get_str("method");
        if (method == "turn/start" || method == "turn/steer") {
            run_msp_case(c, b64, wd);
        } else if (method == "session/start") {
            run_session_mcp_case(c, wd);
        } else {
            run_mcp_reply_case(c, b64);
        }
    }
    }  // the work directory is removed here, before the PARITY line
    return v1p::finish();
}
