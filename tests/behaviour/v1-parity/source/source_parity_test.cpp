#include "../common/parity_line.h"
// v1 parity, nexus_source: drives v2's MCP surface (app/broker McpServer, JSON-RPC tools/list and tools/call) with
// v1's behaviour as data and compares every answer word for word.
//
//   tests/driver/tool_cases.json "source"          the 27 cases both v1 drivers answer word for word
//   tests/fixtures/v1-parity/source/cases.json     the rest of v1's behaviour (README.md there: each case's v1 source)
//
// How the source folder reaches v2: v1's server line names it (`source`, with `build` and `version`). This test
// binds the same three onto BrokerConfig as source_dir, source_build and source_version when BrokerConfig has them
// (detected at compile time, so the test builds before the port lands and binds once it does). A port that names
// them otherwise changes bind_source below and nothing else.
//
// No network, no real services, no secrets: temp folders only. A call that hangs is reported as timed out, with its
// limit, and the test exits.

#include "app/broker/json.h"
#include "app/broker/mcp_server.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>
#if !defined(_WIN32)
#include <stdlib.h>
#endif

#ifndef NEXUS_V1_PARITY_REPO_ROOT
#define NEXUS_V1_PARITY_REPO_ROOT "."
#endif

namespace fs = std::filesystem;
using nexus::app::broker::BrokerConfig;
using nexus::app::broker::CallerContext;
using nexus::app::broker::JsonKind;
using nexus::app::broker::JsonValue;
using nexus::app::broker::McpServer;
using nexus::app::broker::dump_json;
using nexus::app::broker::parse_json;

namespace {

constexpr std::size_t kParseMax = 64u * 1024u * 1024u;  // a read answer is up to 1 MiB of text, escaped
constexpr int kCallLimitMs = 60000;                      // any one call; within_ms narrows it

// ---- binding the source folder (the one place a port's naming matters) ----

template <class C, class = void> struct has_source_dir : std::false_type {};
template <class C> struct has_source_dir<C, std::void_t<decltype(std::declval<C&>().source_dir)>> : std::true_type {};
template <class C, class = void> struct has_source_build : std::false_type {};
template <class C> struct has_source_build<C, std::void_t<decltype(std::declval<C&>().source_build)>> : std::true_type {};
template <class C, class = void> struct has_source_version : std::false_type {};
template <class C> struct has_source_version<C, std::void_t<decltype(std::declval<C&>().source_version)>> : std::true_type {};

struct Binding {
    bool named = false;  // false: the server names no source (v1: nexus_source not offered)
    std::string source, build, version;
};

template <class C>
bool bind_source(C& cfg, const Binding& b) {
    if constexpr (has_source_dir<C>::value) {
        if (b.named) cfg.source_dir = b.source;
        if constexpr (has_source_build<C>::value) cfg.source_build = b.build;
        if constexpr (has_source_version<C>::value) cfg.source_version = b.version;
        return true;
    } else {
        (void)cfg;
        (void)b;
        return false;
    }
}

// ---- small helpers ----

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void spit(const fs::path& p, const std::string& bytes) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << bytes;
}

JsonValue load(const fs::path& p) {
    JsonValue v;
    std::string why;
    if (!parse_json(slurp(p), v, why, false, kParseMax)) {
        std::cerr << "cannot parse " << p << ": " << why << "\n";
        std::exit(2);
    }
    return v;
}

std::string str(const JsonValue* v) { return v != nullptr && v->is_string() ? v->string_val : std::string(); }

std::int64_t num(const JsonValue* v, std::int64_t dflt) { return v != nullptr && v->is_int() ? v->int_val : dflt; }

bool truthy(const JsonValue* v) { return v != nullptr && v->is_bool() && v->bool_val; }

// JSON equality with objects compared by key, not order.
bool same(const JsonValue& a, const JsonValue& b) {
    if (a.is_number() && b.is_number()) return a.as_double() == b.as_double();
    if (a.kind != b.kind) return false;
    switch (a.kind) {
        case JsonKind::null_v: return true;
        case JsonKind::bool_v: return a.bool_val == b.bool_val;
        case JsonKind::int_v: return a.int_val == b.int_val;
        case JsonKind::double_v: return a.double_val == b.double_val;
        case JsonKind::string_v: return a.string_val == b.string_val;
        case JsonKind::array_v:
            if (a.array_val.size() != b.array_val.size()) return false;
            for (std::size_t i = 0; i < a.array_val.size(); ++i)
                if (!same(a.array_val[i], b.array_val[i])) return false;
            return true;
        case JsonKind::object_v:
            if (a.object_val.size() != b.object_val.size()) return false;
            for (const auto& [k, v] : a.object_val) {
                const JsonValue* o = b.find(k);
                if (o == nullptr || !same(v, *o)) return false;
            }
            return true;
    }
    return false;
}

std::string from_hex(const std::string& hex) {
    std::string out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) out.push_back(static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return out;
}

std::string repeat(const std::string& unit, std::int64_t n) {
    std::string out;
    out.reserve(unit.size() * static_cast<std::size_t>(n > 0 ? n : 0));
    for (std::int64_t i = 0; i < n; ++i) out += unit;
    return out;
}

std::string shown(const std::string& s, std::size_t most = 240) {
    std::string t = s.size() > most ? s.substr(0, most) + "...(" + std::to_string(s.size()) + " bytes)" : s;
    std::string out;
    for (char c : t) {
        if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else out.push_back(c);
    }
    return out;
}

// ---- the source folder, as tests/driver/tool_cases.json "source" builds it ----

struct Tmp {
    fs::path dir;
    Tmp() {
        // A unique directory. mkdtemp is not declared under -std=c++17 without a feature macro.
        static unsigned seq = 0;
        const fs::path base = fs::temp_directory_path();
        std::error_code ec;
        for (int n = 0; n < 1000; ++n) {
            fs::path candidate = base / ("v1-parity-source-" + std::to_string(++seq) + "-" + std::to_string(n));
            if (fs::create_directory(candidate, ec)) {
                dir = fs::canonical(candidate);
                return;
            }
        }
        std::fprintf(stderr, "v1-parity source: could not make a temp directory\n");
        std::exit(2);
    }
    ~Tmp() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

fs::path make_source(const fs::path& repo, const JsonValue& corpus, const fs::path& tmp) {
    const fs::path root = tmp / "source";
    fs::copy(repo / str(corpus.find("fixture")), root, fs::copy_options::recursive);
    if (const JsonValue* outside = corpus.find("outside"))
        for (const auto& [name, text] : outside->object_val) spit(tmp / name, text.string_val);
    if (const JsonValue* links = corpus.find("links"))
        for (const auto& [link, target] : links->object_val) fs::create_symlink(target.string_val, root / link);
    if (const JsonValue* large = corpus.find("large"))
        for (const auto& [name, size] : large->object_val) spit(root / name, repeat("turn\n", size.int_val / 5 + 1));
    return root;
}

void apply(const fs::path& root, const JsonValue* setup) {
    if (setup == nullptr) return;
    for (const JsonValue& op : setup->array_val) {
        if (const JsonValue* d = op.find("mkdir")) {
            fs::create_directories(root / d->string_val);
        } else if (const JsonValue* u = op.find("unlink")) {
            fs::remove(root / u->string_val);
        } else if (const JsonValue* m = op.find("many")) {
            const std::int64_t n = num(op.find("count"), 0);
            for (std::int64_t i = 0; i < n; ++i) {
                char name[32];
                std::snprintf(name, sizeof name, "f%03lld.txt", static_cast<long long>(i));
                spit(root / m->string_val / name, str(op.find("text")));
            }
        } else if (const JsonValue* w = op.find("write")) {
            if (const JsonValue* hex = op.find("hex")) spit(root / w->string_val, from_hex(hex->string_val));
            else
                spit(root / w->string_val, str(op.find("text")) + repeat(str(op.find("unit")), num(op.find("count"), 0)) +
                                               str(op.find("tail")));
        } else {
            std::cerr << "unknown setup op " << dump_json(op) << "\n";
            std::exit(2);
        }
    }
}

Binding binding_for(const fs::path& tmp, const fs::path& root, const JsonValue& b) {
    Binding out;
    const std::string kind = b.find("source") != nullptr ? str(b.find("source")) : "root";
    out.build = str(b.find("build"));
    out.version = str(b.find("version"));
    if (kind == "none") return out;
    out.named = true;
    if (kind == "root") {
        out.source = root.string();
    } else if (kind == "link") {
        fs::create_symlink(root, tmp / "via");
        out.source = (tmp / "via").string();
    } else if (kind == "gone") {
        out.source = (tmp / "gone").string();
    } else {
        std::cerr << "unknown binding " << kind << "\n";
        std::exit(2);
    }
    return out;
}

// ---- the MCP surface ----

CallerContext caller() {
    CallerContext c;
    c.ai_name = "wren";
    c.owner = "tester";
    c.workspace_org = "robotgamedevelopers";
    c.session_id = "v1-parity-source";
    return c;
}

struct Reply {
    bool rpc_error = false;  // a JSON-RPC error, not a tool result
    bool is_error = false;   // result.isError
    std::string text;        // result.content[0].text, or the JSON-RPC error message
    std::string raw;
};

Reply decode(const std::string& raw) {
    Reply r;
    r.raw = raw;
    JsonValue doc;
    std::string why;
    if (!parse_json(raw, doc, why, false, kParseMax)) {
        r.rpc_error = true;
        r.text = "unparsable reply: " + why;
        return r;
    }
    if (const JsonValue* err = doc.find("error")) {
        r.rpc_error = true;
        r.text = str(err->find("message"));
        return r;
    }
    const JsonValue* res = doc.find("result");
    if (res == nullptr) {
        r.rpc_error = true;
        r.text = "no result";
        return r;
    }
    r.is_error = truthy(res->find("isError"));
    const JsonValue* content = res->find("content");
    if (content != nullptr && content->is_array() && !content->array_val.empty())
        r.text = str(content->array_val[0].find("text"));
    return r;
}

int g_failed = 0, g_passed = 0;

void fail(const std::string& name, const std::string& why) {
    ++g_failed;
    std::cout << "FAIL  " << name << "\n      " << why << "\n";
}

void pass(const std::string& name) {
    ++g_passed;
    std::cout << "ok    " << name << "\n";
}

// One call, bounded: a call that does not answer within limit_ms is reported as timed out and the test exits (the
// call's thread cannot be stopped, so nothing after it would be trustworthy).
std::string bounded_call(McpServer& srv, const CallerContext& who, const std::string& rpc, int limit_ms,
                         const std::string& name, std::int64_t& elapsed_ms) {
    auto task = std::make_shared<std::packaged_task<std::string()>>([&srv, who, rpc] { return srv.handle_json(who, rpc); });
    std::future<std::string> fut = task->get_future();
    const auto t0 = std::chrono::steady_clock::now();
    std::thread([task] { (*task)(); }).detach();
    if (fut.wait_for(std::chrono::milliseconds(limit_ms)) != std::future_status::ready) {
        std::cout << "TIMED OUT  " << name << " (limit " << limit_ms << " ms)\n";
        std::cout << "\nsummary: " << g_passed << " passed, " << g_failed + 1 << " failed (one timed out, limit "
                  << limit_ms << " ms); stopped there\n";
        std::cout.flush();
        parity_line("v1_parity_source_test", g_passed, g_failed + 1);
        std::_Exit(1);
    }
    elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    return fut.get();
}

const JsonValue* listed(const JsonValue& list_doc, const std::string& tool) {
    const JsonValue* res = list_doc.find("result");
    const JsonValue* tools = res != nullptr ? res->find("tools") : nullptr;
    if (tools == nullptr || !tools->is_array()) return nullptr;
    for (const JsonValue& t : tools->array_val)
        if (str(t.find("name")) == tool) return &t;
    return nullptr;
}

struct Case {
    std::string name;
    JsonValue setup, binding, arguments;
    bool has_want = false, has_shape = false, schema_excluded = false, error_any = false, offered = true;
    std::string want, error, error_starts;
    JsonValue shape;
    std::int64_t within_ms = 0;
};

Case read_case(const JsonValue& c, const JsonValue& default_binding, bool schema_excluded) {
    Case k;
    k.name = str(c.find("name"));
    if (const JsonValue* s = c.find("setup")) k.setup = *s;
    k.binding = c.find("binding") != nullptr ? *c.find("binding") : default_binding;
    k.arguments = c.find("arguments") != nullptr ? *c.find("arguments") : JsonValue::make_object();
    if (const JsonValue* w = c.find("want")) {
        k.has_want = true;
        k.want = w->string_val;
    }
    if (const JsonValue* s = c.find("want_shape")) {
        k.has_shape = true;
        k.shape = *s;
    }
    k.error = str(c.find("error"));
    k.error_starts = str(c.find("error_starts"));
    k.error_any = truthy(c.find("error_any"));
    k.schema_excluded = schema_excluded || truthy(c.find("schema_excluded"));
    if (const JsonValue* o = c.find("offered"); o != nullptr && o->is_bool()) k.offered = o->bool_val;
    k.within_ms = num(c.find("within_ms"), 0);
    return k;
}

void run_case(const fs::path& repo, const JsonValue& corpus, const JsonValue& tool, const Case& k, int id) {
    Tmp tmp;
    const fs::path root = make_source(repo, corpus, tmp.dir);
    apply(root, k.setup.is_array() ? &k.setup : nullptr);
    const Binding b = binding_for(tmp.dir, root, k.binding);

    BrokerConfig cfg;
    cfg.directory.owner = "tester";
    bind_source(cfg, b);
    McpServer srv(std::move(cfg));
    const CallerContext who = caller();

    // Offered (or not), with v1's description and input schema.
    JsonValue list_doc;
    std::string why;
    parse_json(srv.handle_json(who, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})"), list_doc, why, false, kParseMax);
    const JsonValue* t = listed(list_doc, "nexus_source");
    if (!k.offered) {
        if (t != nullptr) return fail(k.name, "nexus_source is offered though the server names no source folder");
    } else {
        if (t == nullptr) return fail(k.name, "tools/list does not offer nexus_source");
        if (str(t->find("description")) != str(tool.find("description")))
            return fail(k.name, "description differs from v1's: " + shown(str(t->find("description"))));
        const JsonValue* schema = t->find("inputSchema");
        if (schema == nullptr || !same(*schema, *tool.find("inputSchema")))
            return fail(k.name, "inputSchema differs from v1's: " + (schema ? dump_json(*schema) : std::string("none")));
    }

    JsonValue req = JsonValue::make_object();
    req.set("jsonrpc", JsonValue::make_string("2.0"));
    req.set("id", JsonValue::make_int(id));
    req.set("method", JsonValue::make_string("tools/call"));
    JsonValue params = JsonValue::make_object();
    params.set("name", JsonValue::make_string("nexus_source"));
    params.set("arguments", k.arguments);
    req.set("params", std::move(params));

    // within_ms is checked below; the hard stop is three times it, so a slow answer is a fail, not an exit.
    const int limit = k.within_ms > 0 ? static_cast<int>(k.within_ms * 3) : kCallLimitMs;
    std::int64_t elapsed = 0;
    const Reply r = decode(bounded_call(srv, who, dump_json(req), limit, k.name, elapsed));
    const bool errored = r.rpc_error || r.is_error;

    if (k.has_want || k.has_shape) {
        if (errored) return fail(k.name, std::string(r.rpc_error ? "JSON-RPC error: " : "error: ") + shown(r.text));
        if (k.has_want && r.text != k.want)
            return fail(k.name, "want  \"" + shown(k.want) + "\"\n      got   \"" + shown(r.text) + "\"");
        if (k.has_shape) {
            std::vector<std::string> lines;
            std::string cur;
            for (char c : r.text) {
                if (c == '\n') {
                    lines.push_back(cur);
                    cur.clear();
                } else {
                    cur.push_back(c);
                }
            }
            lines.push_back(cur);
            const bool ok = static_cast<std::int64_t>(lines.size()) == num(k.shape.find("lines"), -1) &&
                            static_cast<std::int64_t>(r.text.size()) == num(k.shape.find("bytes"), -1) &&
                            lines.front() == str(k.shape.find("head")) && lines.back() == str(k.shape.find("tail"));
            if (!ok)
                return fail(k.name, "shape: want " + dump_json(k.shape) + "\n      got lines " + std::to_string(lines.size()) +
                                        ", bytes " + std::to_string(r.text.size()) + ", tail \"" + shown(lines.back()) + "\"");
        }
        return pass(k.name);
    }

    // An error is wanted.
    if (!errored) return fail(k.name, "answered, but v1 refuses: \"" + shown(r.text) + "\"");
    if (k.within_ms > 0 && elapsed > k.within_ms)
        return fail(k.name, "answered after " + std::to_string(elapsed) + " ms; v1 answers within " + std::to_string(k.within_ms));
    if (k.error_any) return pass(k.name);
    if (k.schema_excluded) {
        // v1's input schema refuses these arguments: any refusal passes, but say when it is not v1's handler's.
        if (!k.error.empty() && r.text != k.error)
            std::cout << "      (refused as \"" << shown(r.text) << "\"; v1's handler says \"" << shown(k.error) << "\")\n";
        return pass(k.name);
    }
    if (r.rpc_error) return fail(k.name, "JSON-RPC error, but v1 answers a refusal as the tool's text: " + shown(r.text));
    if (r.text.find('\n') != std::string::npos) return fail(k.name, "a refusal is one line: \"" + shown(r.text) + "\"");
    if (!k.error.empty() && r.text != k.error)
        return fail(k.name, "want  \"" + shown(k.error) + "\"\n      got   \"" + shown(r.text) + "\"");
    if (!k.error_starts.empty() && r.text.rfind(k.error_starts, 0) != 0)
        return fail(k.name, "want a refusal starting \"" + shown(k.error_starts) + "\"\n      got   \"" + shown(r.text) + "\"");
    return pass(k.name);
}

}  // namespace

int main(int argc, char** argv) {
    const fs::path repo = argc > 1 ? fs::path(argv[1]) : fs::path(NEXUS_V1_PARITY_REPO_ROOT);
    const JsonValue cases_doc = load(repo / "tests/fixtures/v1-parity/source/cases.json");
    const JsonValue* shared_ref = cases_doc.find("shared");
    const JsonValue shared_doc = load(repo / str(shared_ref->find("corpus")));
    const JsonValue& corpus = *shared_doc.find(str(shared_ref->find("key")));
    const JsonValue& tool = *cases_doc.find("tool");

    std::cout << "nexus_source v1 parity on v2's MCP surface\n";
    BrokerConfig probe;
    if (!bind_source(probe, Binding{}))
        std::cout << "note: BrokerConfig has no source_dir: v2 cannot be told the source folder (expected before the port)\n";

    JsonValue default_binding = JsonValue::make_object();
    default_binding.set("source", JsonValue::make_string("root"));
    if (const JsonValue* server = corpus.find("server")) {
        default_binding.set("build", JsonValue::make_string(str(server->find("build"))));
        default_binding.set("version", JsonValue::make_string(str(server->find("version"))));
    }

    std::vector<std::string> shared_excluded;
    if (const JsonValue* ex = shared_ref->find("schema_excluded"))
        for (const JsonValue& n : ex->array_val) shared_excluded.push_back(n.string_val);

    int id = 10;
    for (const JsonValue& c : corpus.find("cases")->array_val) {
        bool ex = false;
        for (const auto& n : shared_excluded) ex = ex || n == str(c.find("name"));
        Case k = read_case(c, default_binding, ex);
        k.name = "shared: " + k.name;
        run_case(repo, corpus, tool, k, id++);
    }
    for (const JsonValue& c : cases_doc.find("cases")->array_val) run_case(repo, corpus, tool, read_case(c, default_binding, false), id++);

    std::cout << "\nsummary: " << g_passed << " passed, " << g_failed << " failed, of " << g_passed + g_failed << "\n";
    parity_line("v1_parity_source_test", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
