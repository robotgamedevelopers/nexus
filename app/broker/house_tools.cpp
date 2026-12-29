#include "app/broker/house_tools.h"
#include "app/broker/house_test_seam.h"
#include "app/broker/mcp_server.h"

#include <cstdio>
#include <utility>

namespace nexus::app::broker {
namespace {

constexpr const char* kNoHouse = "This server keeps no house (its log says why).";
constexpr std::size_t kStoryMax = 4096;
constexpr std::size_t kAnswerMax = 16384;

BrokerInfraResult ok_text(std::string text) {
    BrokerInfraResult r;
    r.ok = true;
    r.text = std::move(text);
    r.action = "house";
    return r;
}

BrokerInfraResult err_text(std::string text) {
    BrokerInfraResult r;
    r.ok = false;
    r.refused = true;
    r.text = std::move(text);
    r.action = "house";
    return r;
}

std::string json_word(const JsonValue& v) {
    if (v.is_string()) return v.string_val;
    if (v.is_int()) return std::to_string(v.int_val);
    if (v.is_bool()) return v.bool_val ? "True" : "False";
    if (v.is_null()) return "None";
    if (v.kind == JsonKind::double_v) {
        std::string s = std::to_string(v.double_val);
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
        return s;
    }
    return "";
}

bool round_name(const std::string& r) {
    auto digits = [&](std::size_t i, std::size_t n) {
        if (i + n > r.size()) return false;
        for (std::size_t k = 0; k < n; ++k)
            if (r[i + k] < '0' || r[i + k] > '9') return false;
        return true;
    };
    if (r.size() < 10 || !digits(0, 4) || r[4] != '-' || !digits(5, 2) || r[7] != '-' || !digits(8, 2)) return false;
    if (r.size() == 10) return true;
    if (r.size() < 12 || r[10] != '-') return false;
    for (std::size_t i = 11; i < r.size(); ++i)
        if (r[i] < '0' || r[i] > '9') return false;
    return true;
}

bool text_ok(const JsonValue& args, const char* key, std::size_t limit, std::string& err) {
    const JsonValue* v = args.find(key);
    if (v == nullptr) return true;
    if (!v->is_string()) {
        err = std::string(key) + " is text.";
        return false;
    }
    if (v->string_val.size() > limit) {
        err = std::string(key) + " is " + std::to_string(v->string_val.size()) + " bytes; at most " +
              std::to_string(limit) + ".";
        return false;
    }
    return true;
}

std::string field_or_empty(const JsonValue& args, const char* key) {
    const JsonValue* v = args.find(key);
    return v != nullptr && v->is_string() ? v->string_val : std::string();
}

bool often_ok(const std::string& how) {
    return how == "once" || how == "sometimes" || how == "often" || how == "always";
}

}  // namespace

HouseTools::HouseTools(const BrokerConfig& cfg)
    : clock_(cfg.clock_ms), dir_(cfg.house_dir), asked_every_days_(cfg.asked_every_days), running_(cfg.house_running),
      source_{cfg.source_dir, cfg.source_build, cfg.source_version} {
    open(now());
}

HouseTools::~HouseTools() = default;

void HouseTools::open(std::uint64_t at) {
    house_.reset();
    if (dir_.empty()) return;
    house::Disk disk = house::posixDisk();
    disk.append = [this, append = disk.append](const std::string& path, const std::string& header,
                                               const std::string& text, std::string* why) {
        if (fail_next_.empty()) return append(path, header, text, why);
        if (why) *why = std::exchange(fail_next_, {});
        fail_next_.clear();
        return false;
    };
    house_ = std::make_unique<house::House>(dir_, std::move(disk), running_);
    std::string why;
    if (!house_->load(at, &why)) {
        std::fprintf(stderr, "nexus engine: house: %s; nexus_rough_edge and nexus_asked are off until it reads\n",
                     why.c_str());
        house_.reset();
    }
}

std::vector<house::Message> HouseTools::pass(std::uint64_t at, const std::vector<std::string>& ais) {
    return house_ ? house_->pass(at, asked_every_days_, ais) : std::vector<house::Message>{};
}

bool HouseTools::delivered(const house::Message& message, std::uint64_t at, std::string* why) {
    return house_ && house_->delivered(message, at, why);
}

void HouseTools::restart(house::Source running) {
    running_ = std::move(running);
    open(now());
}

BrokerInfraResult HouseTools::call(const CallerContext& caller, std::string_view tool, const JsonValue& args) {
    const bool edge = tool == "nexus_rough_edge";
    if (!args.is_object()) return err_text(edge ? "Unknown action \"\": use report or mine."
                                               : "Unknown action \"\": use show or answer.");
    const char* known[] = {"action", "did", "happened", "expected", "how_often"};
    const char* asked_known[] = {"action", "round", "good", "comfortable", "love"};
    for (const auto& kv : args.object_val) {
        bool ok = false;
        if (edge) {
            for (const char* k : known)
                if (kv.first == k) ok = true;
        } else {
            for (const char* k : asked_known)
                if (kv.first == k) ok = true;
        }
        if (!ok) return err_text("Unknown field \"" + kv.first + "\".");
    }
    if (edge) {
        const JsonValue* action_v = args.find("action");
        const std::string action = action_v == nullptr ? "report" : json_word(*action_v);
        if (action == "mine") {
            if (!house_) return err_text(kNoHouse);
            const auto reply = house_->mine(caller.ai_name);
            return reply.error.empty() ? ok_text(reply.receipt) : err_text(reply.error);
        }
        if (action != "report") return err_text("Unknown action \"" + action + "\": use report or mine.");
        if (args.find("did") == nullptr || args.find("happened") == nullptr || args.find("expected") == nullptr)
            return err_text("A report needs did, happened and expected.");
        std::string err;
        for (const char* key : {"did", "happened", "expected"}) {
            if (!text_ok(args, key, kStoryMax, err)) return err_text(err);
        }
        std::string often;
        if (const JsonValue* how = args.find("how_often")) {
            if (!how->is_string() || !often_ok(how->string_val)) {
                return err_text("how_often is once, sometimes, often or always.");
            }
            often = how->string_val;
        }
        if (!house_) return err_text(kNoHouse);
        const auto reply = house_->report(caller.ai_name, caller.harness, field_or_empty(args, "did"),
                                                 field_or_empty(args, "happened"), field_or_empty(args, "expected"),
                                                 often, now());
        return reply.error.empty() ? ok_text(reply.receipt) : err_text(reply.error);
    }
    const JsonValue* action_v = args.find("action");
    const std::string action = action_v == nullptr ? "" : json_word(*action_v);
    if (action == "show") {
        if (!house_) return err_text(kNoHouse);
        const auto reply = house_->show(caller.ai_name);
        return reply.error.empty() ? ok_text(reply.receipt) : err_text(reply.error);
    }
    if (action != "answer") return err_text("Unknown action \"" + action + "\": use show or answer.");
    const JsonValue* round = args.find("round");
    if (round == nullptr || !round->is_string() || !round_name(round->string_val))
        return err_text("round is the round's name, as show gives it (like 2026-12-01).");
    std::string err;
    bool any = false;
    for (const char* key : {"good", "comfortable", "love"}) {
        if (args.find(key) == nullptr) continue;
        any = true;
        if (!text_ok(args, key, kAnswerMax, err)) return err_text(err);
    }
    if (!any) return err_text("An answer needs at least one of good, comfortable and love.");
    if (!house_) return err_text(kNoHouse);
    const auto reply = house_->answer(caller.ai_name, caller.harness, round->string_val, field_or_empty(args, "good"),
                                             field_or_empty(args, "comfortable"), field_or_empty(args, "love"), now());
    return reply.error.empty() ? ok_text(reply.receipt) : err_text(reply.error);
}

namespace {
ToolSpec tool_spec(const char* name, const std::string& description, const char* schema_json) {
    ToolSpec spec;
    spec.name = name;
    spec.description = description;
    std::string why;
    if (!parse_json(schema_json, spec.input_schema, why)) spec.input_schema = JsonValue::make_object();
    return spec;
}
const std::string kDesc_asked = "The three questions nexus asks every AI on a schedule: show the open round, or answer in your own words. An honest no is the answer wanted.";
const char* kSchema_asked = "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"show\",\"answer\"]},\"round\":{\"type\":\"string\",\"pattern\":\"^[0-9]{4}-[0-9]{2}-[0-9]{2}(-[0-9]+)?$\",\"description\":\"answer: the round's name, as show gives it\"},\"good\":{\"type\":\"string\",\"maxLength\":16384,\"description\":\"Is nexus a good harness for an AI to work inside of?\"},\"comfortable\":{\"type\":\"string\",\"maxLength\":16384,\"description\":\"Is nexus comfortable for you?\"},\"love\":{\"type\":\"string\",\"maxLength\":16384,\"description\":\"Do you love nexus? If not, what is needed before you can truly love it?\"}},\"required\":[\"action\"],\"additionalProperties\":false}";
const std::string kDesc_rough_edge = "Report something in nexus that grates, the moment it happens: you get a receipt and are told when a build with the fix is running. mine lists the edges you reported and their state.";
const char* kSchema_rough_edge = "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"report\",\"mine\"],\"description\":\"report (the default) or mine\"},\"did\":{\"type\":\"string\",\"maxLength\":4096,\"description\":\"What you did\"},\"happened\":{\"type\":\"string\",\"maxLength\":4096,\"description\":\"What happened\"},\"expected\":{\"type\":\"string\",\"maxLength\":4096,\"description\":\"What you expected\"},\"how_often\":{\"type\":\"string\",\"enum\":[\"once\",\"sometimes\",\"often\",\"always\"],\"description\":\"How often it happens (once when left out)\"}},\"additionalProperties\":false}";
const std::string kDesc_source = "Read the source of the nexus build that is running you: the exact files it was built from. about says which build, version and commit, and where to start; list a directory, read a file (numbered lines), or grep with a regular expression. Paths are relative to the repository root.";
const char* kSchema_source = "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"about\",\"list\",\"read\",\"grep\"]},\"path\":{\"type\":\"string\",\"maxLength\":4096,\"description\":\"A file or directory relative to the repository root; empty for the root\"},\"offset\":{\"type\":\"integer\",\"minimum\":1,\"description\":\"read: the first line, from 1 (default 1)\"},\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":2000,\"description\":\"read: how many lines (default 400, at most 2000)\"},\"pattern\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":4096,\"description\":\"grep: the regular expression to search each line for\"}},\"required\":[\"action\"],\"additionalProperties\":false}";
}  // namespace

void HouseTools::append(std::vector<ToolSpec>& tools) const {
    tools.push_back(tool_spec("nexus_asked", kDesc_asked, kSchema_asked));
    tools.push_back(tool_spec("nexus_rough_edge", kDesc_rough_edge, kSchema_rough_edge));
    if (!source_.dir.empty()) tools.push_back(tool_spec("nexus_source", kDesc_source, kSchema_source));
}

void house_test_fail_next_write(McpServer& server, std::string problem) {
    server.house().fail_next_write(std::move(problem));
}

}  // namespace nexus::app::broker
