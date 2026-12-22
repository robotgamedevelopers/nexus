// nexus_asked and nexus_rough_edge. The house itself is v1's (src/server/house.cpp); this file is the driver's
// checks (drivers/rpc/nexus_rpc/house_tool.py house_fields) and the server's "no house" sentence.
#include "app/broker/missing_tools.h"

#include "server/house.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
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

struct PortedTools::House {
    bool configured_absent = false;
    bool absent = false;
    bool own_dir = false;
    std::string dir;
    std::string fail_next;
    nexus::server::house::Source running;
    nexus::server::house::Disk disk;
    std::unique_ptr<nexus::server::house::House> house;

    void bind_disk() {
        const nexus::server::house::Disk base = nexus::server::house::posixDisk();
        disk.read = base.read;
        disk.list = base.list;
        disk.append = [this, append = base.append](const std::string& path, const std::string& header,
                                                   const std::string& text, std::string* why) {
            if (!fail_next.empty()) {
                if (why) *why = fail_next;
                fail_next.clear();
                return false;
            }
            return append(path, header, text, why);
        };
    }

    void open(std::uint64_t now) {
        house.reset();
        if (configured_absent) {
            absent = true;
            return;
        }
        absent = false;
        if (dir.empty()) {
            static std::atomic<unsigned> seq{0};
            const unsigned n = seq.fetch_add(1);
            dir = (std::filesystem::temp_directory_path() / ("nexus-house-" + std::to_string(n))).string();
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            own_dir = true;
        }
        bind_disk();
        house = std::make_unique<nexus::server::house::House>(dir, disk, running);
        std::string why;
        if (!house->load(now, &why)) {
            house.reset();
            absent = true;
        }
    }

    ~House() {
        house.reset();
        if (own_dir && !dir.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    }
};

PortedTools::PortedTools(const BrokerConfig& cfg)
    : house_(std::make_unique<House>()),
      source_dir_(cfg.source_dir),
      source_build_(cfg.source_build),
      source_version_(cfg.source_version),
      project_root_(cfg.project_root),
      project_home_(cfg.project_home),
      work_base_(cfg.directory.ai_work_root_base),
      clock_(cfg.clock_ms) {
    house_->configured_absent = cfg.house_absent;
    house_->dir = cfg.house_dir;
    house_->running.version = cfg.house_version;
    house_->running.build = cfg.house_build;
    house_->running.fixed = cfg.house_fixed;
    house_->open(now());
}

PortedTools::~PortedTools() = default;

void PortedTools::fail_next_write(std::string problem) { house_->fail_next = std::move(problem); }

std::vector<McpServer::HouseTell> PortedTools::pass(std::uint64_t at, const std::vector<std::string>& ais) {
    std::vector<McpServer::HouseTell> out;
    if (!house_->house) return out;
    const auto owed = house_->house->pass(at, 0, ais);
    out.reserve(owed.size());
    for (const auto& m : owed) {
        McpServer::HouseTell t;
        t.to = m.to;
        t.id = m.id;
        t.from = nexus::server::house::kSender;
        t.body = m.body;
        out.push_back(std::move(t));
    }
    return out;
}

bool PortedTools::delivered(const std::string& to, const std::string& edge, std::uint64_t at) {
    if (!house_->house) return false;
    nexus::server::house::Message m;
    m.kind = nexus::server::house::Message::Kind::Tell;
    m.to = to;
    m.id = "house-edge-" + edge;
    m.edge = edge;
    return house_->house->delivered(m, at, nullptr);
}

void PortedTools::restart(std::string version, std::string build, std::map<std::string, std::string> fixed) {
    house_->running.version = std::move(version);
    house_->running.build = std::move(build);
    house_->running.fixed = std::move(fixed);
    house_->open(now());
}

BrokerInfraResult PortedTools::house_call(const CallerContext& caller, const std::string& tool, const JsonValue& args) {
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
            if (house_->absent || !house_->house) return err_text(kNoHouse);
            const auto reply = house_->house->mine(caller.ai_name);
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
        if (house_->absent || !house_->house) return err_text(kNoHouse);
        const auto reply = house_->house->report(caller.ai_name, "", field_or_empty(args, "did"),
                                                 field_or_empty(args, "happened"), field_or_empty(args, "expected"),
                                                 often, now());
        return reply.error.empty() ? ok_text(reply.receipt) : err_text(reply.error);
    }
    const JsonValue* action_v = args.find("action");
    const std::string action = action_v == nullptr ? "" : json_word(*action_v);
    if (action == "show") {
        if (house_->absent || !house_->house) return err_text(kNoHouse);
        const auto reply = house_->house->show(caller.ai_name);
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
    if (house_->absent || !house_->house) return err_text(kNoHouse);
    const auto reply = house_->house->answer(caller.ai_name, "", round->string_val, field_or_empty(args, "good"),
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
const std::string kDesc_ask_secret = "Ask the person, in the nexus window's secret dialog, to paste a secret for an account this AI is linked to (for a claude account, what is \"oauth-token\"). Writes ask-secret and waits for the person's answer, returning \"stored\" once the file is saved or \"refused: <reason>\" (\"no-client\", \"busy\", \"cancelled\", \"timeout\" or \"malformed\"); the secret value never crosses this tool.";
const char* kSchema_ask_secret = "{\"type\":\"object\",\"required\":[\"account\",\"what\",\"why\"],\"additionalProperties\":false,\"properties\":{\"account\":{\"type\":\"string\",\"description\":\"The account name in accounts.json (1 to 64 letters, digits, -, _ or .)\"},\"what\":{\"type\":\"string\",\"description\":\"The secret file the account's provider documents (for claude, \\\"oauth-token\\\")\"},\"why\":{\"type\":\"string\",\"description\":\"One short line shown in the dialog saying why the secret is needed (at most 200 UTF-8 bytes)\"}}}";
const std::string kDesc_project_shell = "Run a shell command in your home, the assigned project, with write access: read and edit files, git commit, pull and push, build and test here. Your harness's own shell and file tools may be off in nexus; this one is not. The command is stopped, its process group with it, after timeoutSeconds (default 600; any length you want, there is no upper limit); the result then says it timed out, with the limit it had, so a build that needs longer is run again with a higher timeoutSeconds (a harness may end one tool call sooner on its own).";
const char* kSchema_project_shell = "{\"type\":\"object\",\"properties\":{\"command\":{\"type\":\"string\"},\"timeoutSeconds\":{\"type\":\"integer\",\"minimum\":1,\"description\":\"How long the command may run before it is stopped (default 600; no upper limit)\"}},\"required\":[\"command\"],\"additionalProperties\":false}";
}  // namespace

void PortedTools::append(std::vector<ToolSpec>& tools) const {
    tools.push_back(tool_spec("nexus_asked", kDesc_asked, kSchema_asked));
    tools.push_back(tool_spec("nexus_rough_edge", kDesc_rough_edge, kSchema_rough_edge));
    if (!source_dir_.empty()) tools.push_back(tool_spec("nexus_source", kDesc_source, kSchema_source));
    tools.push_back(tool_spec("nexus_ask_secret", kDesc_ask_secret, kSchema_ask_secret));
    tools.push_back(tool_spec("project_shell", kDesc_project_shell, kSchema_project_shell));
}

bool PortedTools::handle(const CallerContext& caller, const std::string& tool, const JsonValue& args,
                         ProcessRunner* runner, VaultPromptHost* prompt, VaultSecretStore* store,
                         SecretRedactor* redactor, BrokerInfraResult& out) {
    if (tool == "nexus_asked" || tool == "nexus_rough_edge") {
        out = house_call(caller, tool, args);
        return true;
    }
    if (tool == "nexus_source") {
        out = source_call(args);
        return true;
    }
    if (tool == "nexus_ask_secret") {
        out = ask_secret(caller, args, prompt, store, redactor);
        return true;
    }
    if (tool == "project_shell") {
        out = project_shell(caller, args, runner);
        return true;
    }
    return false;
}

void McpServer::house_fail_next_write(std::string problem) {
    if (ported_) ported_->fail_next_write(std::move(problem));
}

std::vector<McpServer::HouseTell> McpServer::house_pass(std::uint64_t at, const std::vector<std::string>& ais) {
    return ported_ ? ported_->pass(at, ais) : std::vector<HouseTell>{};
}

bool McpServer::house_delivered(const std::string& to, const std::string& edge, std::uint64_t at) {
    return ported_ && ported_->delivered(to, edge, at);
}

void McpServer::house_restart(std::string version, std::string build, std::map<std::string, std::string> fixed) {
    if (ported_) ported_->restart(std::move(version), std::move(build), std::move(fixed));
}

}  // namespace nexus::app::broker
