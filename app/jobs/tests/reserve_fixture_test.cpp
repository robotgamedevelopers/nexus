// v1's own nexus_reserve answers (tests/fixtures/v1-parity/reserve/cases.json, verified against main's tools/reserve)
// replayed against the A6 port, reserve_tool_call, byte for byte: the same scenarios, callers, clock and grants file
// as the broker-level behaviour test (tests/behaviour/v1-parity/reserve), with the command answered by a scripted job
// host instead of a process runner. No processes, sockets or real time. Usage: app_jobs_reserve_fixture_test <cases>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "jobs/jobs.h"
#include "jobs/reserve_tool.h"
#include "starlark/json_lite.h"

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace jl = nexus::starlark::detail;
using namespace nexus::app::jobs;
using nexus::core::platform::Status;

namespace {

const jl::JsonValue* find(const jl::JsonValue& o, const char* k) {
    const jl::JsonObject* m = o.as_object();
    if (m == nullptr) return nullptr;
    auto it = m->find(k);
    return it == m->end() ? nullptr : &it->second;
}

std::string str(const jl::JsonValue* v) { return v != nullptr && v->as_string() != nullptr ? *v->as_string() : ""; }

std::int64_t num(const jl::JsonValue* v) {
    if (v == nullptr) return 0;
    if (const auto* i = std::get_if<std::int64_t>(&v->data)) return *i;
    return 0;
}

class ScriptedJobs final : public ReserveJobHost {
public:
    std::vector<std::string> want_argv;
    int exit = 0;
    std::string output;
    int runs = 0;
    std::vector<std::string> unexpected;
    Status start(const JobSpec& spec, std::uint64_t& id) override {
        if (spec.argv != want_argv) {
            std::string line;
            for (const auto& a : spec.argv) line += " " + a;
            unexpected.push_back(line);
            return Status{nexus::core::platform::Code::invalid, 0, "no process expected here:" + line};
        }
        ++runs;
        id = 1;
        return Status{};
    }
    Status poll(std::uint64_t, Progress& p) override {
        p.ended = true;
        p.exit = exit;
        p.output = output;
        p.truncated = false;
        return Status{};
    }
    Status cancel(std::uint64_t) override { return Status{}; }
};

jl::JsonValue bind_leases(const jl::JsonValue& v, const std::map<std::string, std::string>& leases) {
    if (const std::string* s0 = v.as_string()) {
        std::string s = *s0;
        const std::string open = "{{lease:";
        for (std::size_t p = s.find(open); p != std::string::npos; p = s.find(open, p)) {
            const std::size_t close = s.find("}}", p);
            if (close == std::string::npos) break;
            auto it = leases.find(s.substr(p + open.size(), close - p - open.size()));
            const std::string token = it != leases.end() ? it->second : "";
            s.replace(p, close + 2 - p, token);
            p += token.size();
        }
        return jl::JsonValue(s);
    }
    if (const jl::JsonArray* a = v.as_array()) {
        jl::JsonArray out;
        for (const auto& e : *a) out.push_back(bind_leases(e, leases));
        return jl::JsonValue(out);
    }
    if (const jl::JsonObject* o = v.as_object()) {
        jl::JsonObject out;
        for (const auto& kv : *o) out[kv.first] = bind_leases(kv.second, leases);
        return jl::JsonValue(out);
    }
    return v;
}

bool hex32(const std::string& s, std::size_t at) {
    if (s.size() < at + 32) return false;
    for (std::size_t i = at; i < at + 32; ++i) {
        const char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

bool match(const std::string& want, const std::string& got, std::int64_t start, const std::string& pool,
           const std::string& grants, std::map<std::string, std::string>& leases, std::string& why) {
    std::size_t w = 0, g = 0;
    while (w < want.size()) {
        const std::size_t open = want.find("{{", w);
        const std::size_t lit_end = open == std::string::npos ? want.size() : open;
        const std::string lit = want.substr(w, lit_end - w);
        if (got.compare(g, lit.size(), lit) != 0) {
            why = "text differs at byte " + std::to_string(g);
            return false;
        }
        g += lit.size();
        if (open == std::string::npos) break;
        const std::size_t close = want.find("}}", open);
        const std::string name = want.substr(open + 2, close - open - 2);
        std::string value;
        if (name == "pool") value = pool;
        else if (name == "grants") value = grants;
        else if (name.rfind("t+", 0) == 0) value = std::to_string(start + std::stoll(name.substr(2)));
        else if (name.rfind("lease:", 0) == 0) {
            const std::string key = name.substr(6);
            auto it = leases.find(key);
            if (it != leases.end()) value = it->second;
            else if (hex32(got, g)) leases[key] = value = got.substr(g, 32);
            else {
                why = "no lease token for " + key;
                return false;
            }
        }
        if (got.compare(g, value.size(), value) != 0) {
            why = "{{" + name + "}} differs at byte " + std::to_string(g);
            return false;
        }
        g += value.size();
        w = close + 2;
    }
    if (g != got.size()) {
        why = "extra text from byte " + std::to_string(g);
        return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: app_jobs_reserve_fixture_test <cases.json>\n");
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    jl::JsonValue doc;
    std::string err;
    if (!jl::parse_json(ss.str(), doc, err)) {
        std::fprintf(stderr, "cannot read %s: %s\n", argv[1], err.c_str());
        return 2;
    }
    const std::int64_t start = num(find(*find(doc, "clock"), "start_unix"));
    const std::string pool_text = str(find(doc, "pool"));
    const jl::JsonValue& callers = *find(doc, "callers");
    const fs::path base = fs::temp_directory_path() / ("nexus-reserve-fixture-" +
#if !defined(_WIN32)
                                                       std::to_string(::getpid())
#else
                                                       std::string("w")
#endif
                                                      );
    int passed = 0, failed = 0;
    for (const auto& sc : *find(doc, "scenarios")->as_array()) {
        const std::string name = str(find(sc, "name"));
        const fs::path state = base / name / "state";
        fs::create_directories(state / "work");
        const std::string grants = (state / "tool-grants").string();
        if (const jl::JsonValue* lines = find(sc, "grants")) {
            std::ofstream out(grants, std::ios::binary);
            for (const auto& l : *lines->as_array()) out << *l.as_string() << "\n";
            out.close();
#if !defined(_WIN32)
            ::chmod(grants.c_str(), 0600);
#endif
        }
        ManualClock clock{start};
        AuditLog audit(clock);
        ToolGrantsFile caps(state.string());
        MemoryReserveStore store;
        ReservePool pool(clock, audit, &store, &caps);
        ScriptedJobs jobs;
        std::int64_t ms = start * 1000;
        ReserveToolEnv env;
        env.pool = &pool;
        env.jobs = &jobs;
        env.now_ms = [&ms]() { return ms; };
        env.sleep_ms = [&](int d) {
            ms += d;
            clock.set(ms / 1000);
        };
        std::map<std::string, std::string> leases;
        int index = 0;
        for (const auto& st : *find(sc, "steps")->as_array()) {
            ++index;
            if (const jl::JsonValue* at = find(st, "at")) {
                ms = (start + num(at)) * 1000;
                clock.set(start + num(at));
            }
            const jl::JsonValue& who = *find(callers, str(find(st, "as")).c_str());
            ReserveCaller caller;
            caller.principal = str(find(who, "ai"));
            caller.owner = str(find(who, "session"));
            caller.state_dir = state.string();
            caller.work_root = (state / "work").string();
            caller.project = (state / "work" / caller.principal).string();
            fs::create_directories(caller.project);
            jobs.want_argv.clear();
            jobs.runs = 0;
            jobs.unexpected.clear();
            if (const jl::JsonValue* p = find(st, "process")) {
                for (const auto& a : *find(*p, "argv")->as_array()) jobs.want_argv.push_back(*a.as_string());
                jobs.exit = static_cast<int>(num(find(*p, "exit")));
                jobs.output = str(find(*p, "output"));
            }
            const std::string args = jl::json_dump(bind_leases(*find(st, "args"), leases));
            const ReserveToolAnswer got = reserve_tool_call(env, caller, args);
            const jl::JsonValue& expect = *find(st, "expect");
            const bool want_error = find(expect, "isError") != nullptr && std::get<bool>(find(expect, "isError")->data);
            const std::string want_text = str(find(expect, "text"));
            std::vector<std::string> problems;
            if (got.is_error != want_error) problems.push_back("isError differs");
            std::string why;
            if (!match(want_text, got.text, start, pool_text, grants, leases, why)) problems.push_back(why);
            if (const jl::JsonValue* ran = find(st, "ran")) {
                const bool want_ran = std::get<bool>(ran->data);
                if (want_ran != (jobs.runs == 1)) problems.push_back("ran " + std::to_string(jobs.runs) + " times");
            }
            for (const auto& u : jobs.unexpected) problems.push_back("unexpected process:" + u);
            if (problems.empty()) {
                ++passed;
                continue;
            }
            ++failed;
            std::printf("FAIL %s step %d (%s %s)\n", name.c_str(), index, caller.principal.c_str(), args.c_str());
            for (const auto& p : problems) std::printf("  - %s\n", p.c_str());
            std::printf("  want %s\n  got  %s\n", want_text.c_str(), got.text.c_str());
        }
    }
    std::error_code ec;
    fs::remove_all(base, ec);
    std::printf("reserve v1-parity (A6 port): %d passed, %d failed, of %d steps\n", passed, failed, passed + failed);
    return failed == 0 && passed > 0 ? 0 : 1;
}
