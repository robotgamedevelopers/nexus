// v1-parity behaviour test: the board (nexus_bus_status board, board all, board post, board read, board save,
// board take), driven through v2's MCP surface and compared with v1's text, case by case.
//
// The cases are data: tests/fixtures/v1-parity/board/cases.json, transcribed from nexus main 01058c7a5 (its README
// cites the source line of every string). This file only runs them: it makes each scenario's files, calls the tool as
// each AI, and compares isError and the text exactly, but for the placeholders:
//   {X}        an id the scenario bound from an earlier "Posted <id> on ..." receipt (checked as nb-<16 hex>-<n>)
//   {T}        a UTC time as v1 prints it (YYYY-MM-DDTHH:MM:SSZ): any value, that exact shape
//   {work:ai}  that AI's work directory (board_surface.h)
//   {winner}   in a race step, the one taker that won
// No real network or sockets; the server's own clock is never compared, only the shape of what it prints.
// overrides.json beside cases.json names v2's deliberate differences (common/overrides.h); a step whose answer is
// "Posted {X} ..." with {X} not yet bound binds {X}, as a recorded "bind" does.
//
// Usage: board_parity_test [cases.json] (default: NEXUS_BOARD_CASES, set by CMakeLists.txt).
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

#include "../common/overrides.h"
#include "app/broker/json.h"
#include "board_surface.h"

#ifndef NEXUS_BOARD_CASES
#define NEXUS_BOARD_CASES "tests/fixtures/v1-parity/board/cases.json"
#endif

namespace {

namespace fs = std::filesystem;
using nexus::app::broker::JsonValue;
using nexus::app::broker::parse_json;
using nexus::app::broker::dump_json;
using nexus::behaviour::board::Reply;
using nexus::behaviour::board::Surface;

struct Tally {
    int pass = 0, fail = 0;
};

std::string clip(const std::string& s, std::size_t n = 1600) {
    return s.size() <= n ? s : s.substr(0, n) + "... (" + std::to_string(s.size()) + " bytes)";
}

bool is_time(const std::string& s, std::size_t at) {
    // YYYY-MM-DDTHH:MM:SSZ (src/sync/notes.cpp utcTime).
    static const char* shape = "dddd-dd-ddTdd:dd:ddZ";
    if (at + 20 > s.size()) return false;
    for (std::size_t i = 0; i < 20; ++i) {
        const char c = s[at + i];
        if (shape[i] == 'd' ? (c < '0' || c > '9') : c != shape[i]) return false;
    }
    return true;
}

bool is_note_id(const std::string& id) {
    // nb-<16 hex>-<n> (src/sync/notes.cpp numbered; docs/notes.md "Ids").
    if (id.size() < 3 + 16 + 2 || id.compare(0, 3, "nb-") != 0 || id[19] != '-') return false;
    for (std::size_t i = 3; i < 19; ++i)
        if (!std::isxdigit(static_cast<unsigned char>(id[i])) || std::isupper(static_cast<unsigned char>(id[i])))
            return false;
    if (id[20] < '1' || id[20] > '9') return false;
    for (std::size_t i = 21; i < id.size(); ++i)
        if (id[i] < '0' || id[i] > '9') return false;
    return true;
}

// Expected text with its {T}s, against the actual text: literal runs exact, each {T} a time.
bool matches(const std::string& want, const std::string& got) {
    std::size_t w = 0, g = 0;
    while (w < want.size()) {
        if (want.compare(w, 3, "{T}") == 0) {
            if (!is_time(got, g)) return false;
            w += 3;
            g += 20;
            continue;
        }
        const std::size_t next = std::min(want.find("{T}", w), want.size());
        if (got.compare(g, next - w, want, w, next - w) != 0) return false;
        g += next - w;
        w = next;
    }
    return g == got.size();
}

struct Scope {
    Surface* surface = nullptr;
    std::map<std::string, std::string> binds;
    std::string winner;
};

// Replaces {X}, {work:ai} and {winner}; leaves {T}. False (with the token) when one is unbound.
bool substitute(const std::string& in, const Scope& sc, std::string& out, std::string& missing) {
    out.clear();
    for (std::size_t i = 0; i < in.size();) {
        if (in[i] != '{') {
            out += in[i++];
            continue;
        }
        // {work:{winner}}: the inner one first.
        if (in.compare(i, 15, "{work:{winner}}") == 0) {
            if (sc.winner.empty()) return missing = "{winner}", false;
            out += sc.surface->work_dir(sc.winner);
            i += 15;
            continue;
        }
        const std::size_t close = in.find('}', i);
        if (close == std::string::npos) {
            out += in.substr(i);
            break;
        }
        const std::string tok = in.substr(i + 1, close - i - 1);
        if (tok == "T") {
            out += "{T}";
        } else if (tok == "winner") {
            if (sc.winner.empty()) return missing = "{winner}", false;
            out += sc.winner;
        } else if (tok.compare(0, 5, "work:") == 0) {
            out += sc.surface->work_dir(tok.substr(5));
        } else if (!tok.empty() && std::all_of(tok.begin(), tok.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)); })) {
            const auto it = sc.binds.find(tok);
            if (it == sc.binds.end()) return missing = "{" + tok + "}", false;
            out += it->second;
        } else {
            out += in.substr(i, close - i + 1);
        }
        i = close + 1;
    }
    return true;
}

bool substitute_json(JsonValue& v, const Scope& sc, std::string& missing) {
    if (v.is_string()) {
        std::string out;
        if (!substitute(v.string_val, sc, out, missing)) return false;
        v.string_val = out;
    } else if (v.is_array()) {
        for (JsonValue& e : v.array_val)
            if (!substitute_json(e, sc, missing)) return false;
    } else if (v.is_object()) {
        for (auto& kv : v.object_val)
            if (!substitute_json(kv.second, sc, missing)) return false;
    }
    return true;
}

std::string str(const JsonValue& o, const char* key) {
    std::string s;
    o.get_string(key, s);
    return s;
}

bool write_file(const fs::path& p, const std::string& content) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << content;
    return static_cast<bool>(out);
}

bool read_file(const fs::path& p, std::string& out) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

// A setup step: files in an AI's work directory, made by the test (synthetic content only).
bool setup(const JsonValue& st, const Scope& sc, std::string& why) {
    const std::string kind = str(st, "setup");
    const fs::path at = fs::path(sc.surface->work_dir(str(st, "ai"))) / str(st, "path");
    std::error_code ec;
    fs::create_directories(at.parent_path(), ec);
    if (kind == "file") {
        if (!write_file(at, str(st, "content"))) return why = "cannot write " + at.string(), false;
    } else if (kind == "symlink") {
        fs::create_symlink(str(st, "target"), at, ec);
    } else if (kind == "hardlink") {
        fs::create_hard_link(at.parent_path() / str(st, "target"), at, ec);
    } else if (kind == "dir") {
        fs::create_directories(at, ec);
    } else if (kind == "remove") {
        fs::remove(at, ec);
    } else if (kind == "sparse") {
        std::int64_t size = 0;
        st.get_int("size", size);
        const int fd = ::open(at.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
        if (fd < 0 || ::ftruncate(fd, static_cast<off_t>(size)) != 0) ec = std::error_code(errno, std::generic_category());
        if (fd >= 0) ::close(fd);
    } else {
        return why = "unknown setup " + kind, false;
    }
    if (ec) return why = kind + " " + at.string() + ": " + ec.message(), false;
    return true;
}

bool expect_files(const JsonValue& st, const Scope& sc, std::string& why) {
    const fs::path at = fs::path(sc.surface->work_dir(str(st, "ai"))) / str(st, "path");
    std::string got;
    const bool there = read_file(at, got);
    if (str(st, "expect") == "no-file") {
        if (there) return why = at.string() + " exists (wanted none)", false;
        return true;
    }
    if (!there) return why = at.string() + " is missing", false;
    if (got != str(st, "content")) return why = at.string() + " holds \"" + clip(got, 200) + "\", wanted \"" + str(st, "content") + "\"", false;
    return true;
}

// One tool step: call, compare, bind.
bool call_step(const JsonValue& st, Scope& sc, const std::string& bind_prefix, std::string& why) {
    JsonValue args = *st.find("args");
    std::string missing;
    if (!substitute_json(args, sc, missing)) return why = "unbound " + missing + " (an earlier step failed)", false;
    const std::string as = str(st, "as");
    const Reply r = sc.surface->bus_status(as, dump_json(args));
    std::string bind = str(st, "bind");
    if (bind.empty()) {
        // An override's answer may be an accepted post where v1 refused: its {X} is bound here.
        const std::string text = str(st, "text");
        const std::string head = bind_prefix + "{";
        const std::size_t close = text.find('}', head.size());
        if (text.compare(0, head.size(), head) == 0 && close != std::string::npos) {
            const std::string tok = text.substr(head.size(), close - head.size());
            if (!tok.empty() && tok != "T" && tok != "winner" && sc.binds.count(tok) == 0 &&
                std::all_of(tok.begin(), tok.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)); }))
                bind = tok;
        }
    }
    Scope expected = sc;
    if (!bind.empty()) {
        if (!r.rpc_ok || r.is_error || r.text.compare(0, bind_prefix.size(), bind_prefix) != 0)
            return why = "no id to bind in " + clip(r.text), false;
        const std::size_t end = r.text.find(' ', bind_prefix.size());
        const std::string id = r.text.substr(bind_prefix.size(), end - bind_prefix.size());
        if (!is_note_id(id)) return why = "id " + id + " is not nb-<16 hex>-<n>", false;
        for (const auto& kv : sc.binds)
            if (kv.second == id) return why = "id " + id + " given twice ({" + kv.first + "} and {" + bind + "})", false;
        expected.binds[bind] = id;
    }
    std::string want;
    if (!substitute(str(st, "text"), expected, want, missing))
        return why = "unbound " + missing + " (an earlier step failed)", false;
    bool want_error = false;
    st.get_bool("isError", want_error);
    const bool text_ok = matches(want, r.text);
    if (!r.rpc_ok || r.is_error != want_error || !text_ok) {
        why = as + " " + dump_json(args) + "\n      wanted " + (want_error ? "isError " : "ok ") + "\"" + clip(want) +
              "\"\n      got    " + (!r.rpc_ok ? "JSON-RPC error " : r.is_error ? "isError " : "ok ") + "\"" + clip(r.text) + "\"";
        return false;
    }
    if (!bind.empty()) sc.binds[bind] = expected.binds.at(bind);
    return true;
}

// A race step: every taker calls at once; exactly one wins with winnerText, each other gets loserText, and only the
// winner holds the note's file.
bool race_step(const JsonValue& st, Scope& sc, std::string& why) {
    const JsonValue& race = *st.find("race");
    std::vector<std::string> takers;
    for (const JsonValue& t : race.find("takers")->array_val) takers.push_back(t.string_val);
    JsonValue args = *race.find("args");
    std::string missing;
    if (!substitute_json(args, sc, missing)) return why = "unbound " + missing + " (an earlier step failed)", false;
    const std::string args_json = dump_json(args);
    std::vector<Reply> replies(takers.size());
    std::mutex mu;
    std::condition_variable cv;
    bool go = false;
    std::vector<std::thread> threads;
    for (std::size_t i = 0; i < takers.size(); ++i)
        threads.emplace_back([&, i] {
            {
                std::unique_lock<std::mutex> lock(mu);
                cv.wait(lock, [&] { return go; });
            }
            replies[i] = sc.surface->bus_status(takers[i], args_json);
        });
    {
        std::lock_guard<std::mutex> lock(mu);
        go = true;
    }
    cv.notify_all();
    for (std::thread& t : threads) t.join();

    std::vector<std::size_t> winners;
    for (std::size_t i = 0; i < replies.size(); ++i)
        if (replies[i].rpc_ok && !replies[i].is_error) winners.push_back(i);
    if (winners.size() != 1) {
        why = std::to_string(winners.size()) + " takers won (wanted exactly 1):";
        for (std::size_t i = 0; i < replies.size(); ++i)
            why += "\n      " + takers[i] + ": " + (replies[i].is_error ? "isError " : "ok ") + "\"" + clip(replies[i].text, 300) + "\"";
        return false;
    }
    sc.winner = takers[winners[0]];
    std::string want_win, want_lose;
    substitute(str(st, "winnerText"), sc, want_win, missing);
    substitute(str(st, "loserText"), sc, want_lose, missing);
    bool ok = true;
    for (std::size_t i = 0; i < replies.size(); ++i) {
        const std::string& want = i == winners[0] ? want_win : want_lose;
        if (!matches(want, replies[i].text)) {
            why += "\n      " + takers[i] + " wanted \"" + clip(want, 300) + "\"\n      " + std::string(takers[i].size(), ' ') +
                   " got    \"" + clip(replies[i].text, 300) + "\"";
            ok = false;
        }
    }
    if (const JsonValue* f = st.find("winnerFile")) {
        for (std::size_t i = 0; i < takers.size(); ++i) {
            const fs::path p = fs::path(sc.surface->work_dir(takers[i])) / str(*f, "path");
            std::string got;
            const bool there = read_file(p, got);
            if (i == winners[0] && (!there || got != str(*f, "content"))) {
                why += "\n      the winner " + takers[i] + " lacks " + p.string();
                ok = false;
            } else if (i != winners[0] && there) {
                why += "\n      the loser " + takers[i] + " kept a copy at " + p.string();
                ok = false;
            }
        }
    }
    return ok;
}

bool schema_check(Surface& s, const JsonValue& schema, std::string& why) {
    JsonValue doc;
    std::string perr;
    if (!parse_json(s.tools_list("ada"), doc, perr)) return why = "tools/list is not JSON: " + perr, false;
    const JsonValue* tools = doc.find("result") ? doc.find("result")->find("tools") : nullptr;
    if (tools == nullptr || !tools->is_array()) return why = "tools/list has no tools", false;
    const std::string name = str(schema, "tool");
    for (const JsonValue& t : tools->array_val) {
        if (str(t, "name") != name) continue;
        const JsonValue* props = t.find("inputSchema") ? t.find("inputSchema")->find("properties") : nullptr;
        if (props == nullptr) return why = name + " has no inputSchema.properties", false;
        const JsonValue* action = props->find("action");
        const JsonValue* en = action ? action->find("enum") : nullptr;
        bool ok = true;
        for (const JsonValue& a : schema.find("actions")->array_val) {
            const bool has = en != nullptr && std::any_of(en->array_val.begin(), en->array_val.end(),
                                                          [&](const JsonValue& e) { return e.string_val == a.string_val; });
            if (!has) why += " action \"" + a.string_val + "\" missing;", ok = false;
        }
        for (const JsonValue& p : schema.find("properties")->array_val)
            if (props->find(p.string_val) == nullptr) why += " property " + p.string_val + " missing;", ok = false;
        std::int64_t want_max = 0, got_max = -1;
        schema.get_int("attachMaxItems", want_max);
        if (const JsonValue* at = props->find("attach")) at->get_int("maxItems", got_max);
        if (got_max != want_max) why += " attach.maxItems " + std::to_string(got_max) + ", wanted " + std::to_string(want_max) + ";", ok = false;
        return ok;
    }
    return why = "no tool " + name, false;
}

}  // namespace

#include "../common/parity_line.h"
int main(int argc, char** argv) {
    const std::string path = argc > 1 ? argv[1] : NEXUS_BOARD_CASES;
    std::string text;
    if (!read_file(path, text)) {
        std::fprintf(stderr, "board parity: cannot read %s\n", path.c_str());
        return 2;
    }
    JsonValue cases;
    std::string why;
    if (!parse_json(text, cases, why, false, 16u * 1024u * 1024u) || !cases.is_object()) {
        std::fprintf(stderr, "board parity: %s is not the cases file: %s\n", path.c_str(), why.c_str());
        return 2;
    }
    int named = 0;
    {
        std::string err;
        JsonValue* scenarios = cases.mutable_find("scenarios");
        if (scenarios == nullptr || !nexus::v1_parity::apply_case_overrides(
                *scenarios, fs::path(path).parent_path() / "overrides.json", "v1-parity board", err, named)) {
            std::fprintf(stderr, "board parity: %s\n", scenarios == nullptr ? "no scenarios" : err.c_str());
            return 2;
        }
    }
    std::vector<std::string> ais;
    for (const JsonValue& a : cases.find("ais")->array_val) ais.push_back(a.string_val);
    std::string bind_prefix = "Posted ";   // cases.json bindPattern: ^Posted (nb-[^ ]+) on

    std::error_code ec;
    const fs::path base = fs::temp_directory_path(ec) / ("nexus-board-parity-" + std::to_string(::getpid()));
    fs::remove_all(base, ec);
    int run = 0;
    std::map<std::string, Tally> by_scenario;
    Tally total;
    const auto fresh = [&](const std::string& name) {
        const fs::path root = base / (std::to_string(++run) + "-" + name);
        fs::create_directories(root, ec);
        return root;
    };

    {
        const fs::path root = fresh("schema");
        auto s = nexus::behaviour::board::make_v2_surface(root.string(), ais);
        Tally& t = by_scenario["tools-list-schema"];
        if (schema_check(*s, *cases.find("schema"), why)) ++t.pass, ++total.pass;
        else std::printf("FAIL tools-list-schema:%s\n", why.c_str()), ++t.fail, ++total.fail;
    }

    for (const JsonValue& scen : cases.find("scenarios")->array_val) {
        const std::string name = str(scen, "name");
        std::int64_t repeat = 1;
        scen.get_int("repeat", repeat);
        Tally& t = by_scenario[name];
        for (std::int64_t r = 0; r < repeat; ++r) {
            const fs::path root = fresh(name);
            auto surface = nexus::behaviour::board::make_v2_surface(root.string(), ais);
            Scope sc;
            sc.surface = surface.get();
            int step = 0;
            for (const JsonValue& st : scen.find("steps")->array_val) {
                ++step;
                why.clear();
                bool ok;
                if (st.find("setup")) {
                    if (!setup(st, sc, why)) {
                        std::fprintf(stderr, "board parity: %s step %d: setup failed: %s\n", name.c_str(), step, why.c_str());
                        return 2;   // the test's own fault, never v2's
                    }
                    continue;
                }
                if (st.find("expect")) ok = expect_files(st, sc, why);
                else if (st.find("race")) ok = race_step(st, sc, why);
                else ok = call_step(st, sc, bind_prefix, why);
                if (ok) {
                    ++t.pass, ++total.pass;
                } else {
                    ++t.fail, ++total.fail;
                    // Each failure once per scenario run; repeats report only the first run's.
                    if (r == 0 || st.find("race")) std::printf("FAIL %s step %d (run %lld): %s\n", name.c_str(), step,
                                                               static_cast<long long>(r + 1), why.c_str());
                }
            }
        }
    }
    fs::remove_all(base, ec);

    std::printf("\nboard v1 parity, by scenario (steps passed / run):\n");
    for (const auto& kv : by_scenario)
        std::printf("  %-32s %4d / %-4d %s\n", kv.first.c_str(), kv.second.pass, kv.second.pass + kv.second.fail,
                    kv.second.fail == 0 ? "PASS" : "FAIL");
    std::printf("board v1 parity: %d of %d checks pass, %d named differences; %s\n", total.pass,
                total.pass + total.fail, named, total.fail == 0 && total.pass > 0 ? "PASS" : "FAIL");
    parity_line("v1_parity_board", total.pass, total.fail);
    return total.fail == 0 && total.pass > 0 ? 0 : 1;
}
