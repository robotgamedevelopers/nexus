// v1 parity, PORTS row 70 (v1.0.72, #1778): a team-signed application module reload is refused unless the host runs
// with library validation, the file is the copy that was verified, and the mapped CodeDirectory hash equals the
// verified one. A refused reload never activates the candidate, so the previous module stays.
// Data: tests/fixtures/v1-parity/row-70/{reload-cases,code-directory}.tsv (synthetic; README there cites main).
// No signing, no dlopen, no files beyond the fixture, no clock.
//
// The v2 seam this drives is app/runtime/module_checks.h (see README.md beside this file). Until it exists the test
// compiles and fails with "v2 lacks ...". If the port names its seam differently, change only the ADAPTER block.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#if __has_include("app/runtime/module_checks.h")
#  include "app/runtime/module_checks.h"
#  define ROW70_HAVE_GATE 1
#else
#  define ROW70_HAVE_GATE 0
#endif

namespace {

using Hash = std::array<std::uint8_t, 20>;

// ---- ADAPTER: the only place that names v2 symbols. ----
#if ROW70_HAVE_GATE
// v1 composed the check as "pinned file unchanged, and on a team build live library validation"
// (src/client_reload.mm 273) and passed it to attemptModule (src/client_module_checks.h 46-53).
bool gate(bool team, bool validation, bool file_same, std::optional<Hash> verified, std::optional<Hash> mapped,
          int& opens, int& activations) {
    using namespace nexus::app::runtime;
    bool loaded = false;
    std::optional<ModuleHash> want;
    if (verified) {
        want.emplace();
        std::copy(verified->begin(), verified->end(), want->begin());
    }
    const auto status = attempt_module(
        team, want,
        [&] { return (!loaded || file_same) && (!team || validation); },
        [&] { ++opens; loaded = true; return true; },
        [&]() -> std::optional<ModuleHash> {
            if (!loaded || !mapped) return std::nullopt;
            ModuleHash h{};
            std::copy(mapped->begin(), mapped->end(), h.begin());
            return h;
        },
        [&] { ++activations; return nexus::core::platform::Status{}; });
    return status.ok();
}

std::optional<std::pair<std::size_t, std::size_t>> directory(const std::vector<std::uint8_t>& bytes) {
    return nexus::app::runtime::module_directory(bytes.data(), bytes.size());
}
#endif
// ---- end ADAPTER ----

int failures = 0;
int passes = 0;

void fail(const std::string& what) {
    ++failures;
    std::printf("row70:FAIL %s\n", what.c_str());
}

std::vector<std::vector<std::string>> rows(const std::string& path) {
    std::vector<std::vector<std::string>> out;
    std::ifstream in(path);
    if (!in) {
        fail("cannot read fixture " + path);
        return out;
    }
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> fields;
        std::stringstream ss(line);
        std::string field;
        while (std::getline(ss, field, '\t')) fields.push_back(field);
        out.push_back(fields);
    }
    return out;
}

[[maybe_unused]] std::vector<std::uint8_t> unhex(const std::string& hex) {
    std::vector<std::uint8_t> out;
    if (hex == "-") return out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
        out.push_back(static_cast<std::uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
    return out;
}

void reload_cases(const std::string& dir) {
    const auto table = rows(dir + "/reload-cases.tsv");
    if (table.size() != 9) fail("reload-cases.tsv: expected 9 cases, read " + std::to_string(table.size()));
#if !ROW70_HAVE_GATE
    for (const auto& r : table)
        fail("reload " + r[0] + ": v2 lacks the reload validation gate (app/runtime/module_checks.h attempt_module); "
             "AppModule::load dlopens application.dylib with no team, library-validation or CodeDirectory check");
#else
    const Hash verified_hash{1}, other_hash{2};
    for (const auto& r : table) {
        if (r.size() != 10) {
            fail("reload-cases.tsv: malformed row " + (r.empty() ? std::string("?") : r[0]));
            continue;
        }
        const bool team = r[1] == "yes", validation = r[2] == "on", file_same = r[3] == "same";
        const std::optional<Hash> verified = r[4] == "present" ? std::optional<Hash>(verified_hash) : std::nullopt;
        std::optional<Hash> mapped;
        if (r[5] == "same") mapped = verified_hash;
        if (r[5] == "different") mapped = other_hash;
        int opens = 0, activations = 0;
        const std::string previous = "previous";
        std::string current = previous;
        if (gate(team, validation, file_same, verified, mapped, opens, activations)) current = "candidate";
        const std::string outcome = current == previous ? "refused" : "loaded";
        if (outcome != r[6]) fail("reload " + r[0] + ": outcome " + outcome + ", v1 " + r[6]);
        if (std::to_string(opens) != r[7]) fail("reload " + r[0] + ": opens " + std::to_string(opens) + ", v1 " + r[7]);
        if (std::to_string(activations) != r[8])
            fail("reload " + r[0] + ": activations " + std::to_string(activations) + ", v1 " + r[8]);
        if ((current == previous ? "stays" : "replaced") != r[9]) fail("reload " + r[0] + ": previous module " + r[9]);
    }
#endif
}

void directory_cases(const std::string& dir) {
    const auto table = rows(dir + "/code-directory.tsv");
    if (table.size() != 72) fail("code-directory.tsv: expected 72 cases, read " + std::to_string(table.size()));
        else ++passes;
#if !ROW70_HAVE_GATE
    if (!table.empty())
        fail("code-directory: v2 lacks the bounded CodeDirectory parse (module_directory) for " +
             std::to_string(table.size()) + " cases; nothing hashes the mapped image before activation");
#else
    for (const auto& r : table) {
        if (r.size() != 3) {
            fail("code-directory.tsv: malformed row");
            continue;
        }
        const auto got = directory(unhex(r[1]));
        const std::string text = got ? std::to_string(got->first) + ":" + std::to_string(got->second) : "refused";
        if (text != r[2]) fail("code-directory " + r[0] + ": " + text + ", v1 " + r[2]);
    }
#endif
}

}  // namespace

#include "../common/parity_line.h"
int main(int argc, char** argv) {
    if (argc != 2) {
        std::printf("usage: %s <tests/fixtures/v1-parity/row-70>\n", argv[0]);
        return 2;
    }
    reload_cases(argv[1]);
    directory_cases(argv[1]);
    if (failures) {
        std::printf("row70: %d failure(s)\n", failures);
        parity_line("v1_parity_row70_reload_gate", passes, failures);
        return 1;
    }
    std::printf("row70:PASS reload gate and CodeDirectory parse match v1\n");
    parity_line("v1_parity_row70_reload_gate", passes, failures);
    return 0;
}
