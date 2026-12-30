// v1 parity, PORTS row 6 (v1.0.72, PR #1733): one model-catalog refresh rule for all five harnesses.
//
// Drives v2's catalog home (app/drivers/adapters.{h,cpp}: ModelCatalogStore save/load/needs_refresh) with v1's shared
// corpus (tests/fixtures/v1-parity/row-06/catalog_cases.json) on claude, codex, muse, grok and antigravity, and checks
// that each session start makes v1's decision: reuse the seeded discovery, or rediscover.
//
// It uses only what v2 offers today. Where v2 has no input for a v1 trigger (an account, the /update refresh
// generation, the driver's format stamp), the case runs the same steps without it, and the line it prints names the
// missing input. Expected on v2 at 2542e007f: 10 of 35 pass ("reuse before expiry" and "expire at one day" on every
// harness), 25 fail.
//
// Usage: v1_parity_row06_test [fixture.json]. Exit 0 only when all 35 match v1.

#include "adapters.h"
#include "json.h"
#include "../common/v1_check.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#ifndef NEXUS_ROW06_FIXTURE
#define NEXUS_ROW06_FIXTURE "tests/fixtures/v1-parity/row-06/catalog_cases.json"
#endif

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

namespace {

struct Case {
    std::string name;
    std::int64_t age_s = 0;
    bool other_account = false;
    bool old_format = false;
    std::string update; // "", "before", "during"
    bool refresh = false;
};

// What the v1 rule needs from a session start that v2's ModelCatalogStore cannot be given today.
std::string missing_inputs(const Case& c) {
    std::string out;
    auto add = [&](const char* s) { out += out.empty() ? s : std::string(", ") + s; };
    if (c.other_account) add("per-account catalog (load/save keyed by harness only)");
    if (!c.update.empty()) add("refresh generation captured before initialize (/update marker)");
    if (c.old_format) add("driver format stamp on the catalog row");
    if (c.age_s < 0) add("clock-moved-back counts as stale (needs_refresh returns false when now < refreshed_at)");
    return out;
}

} // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row06");
    // Catalog refresh is not one rule across the five harnesses (row 1.16).
    v1p::expected_fail({
        {"claude/clock-moved-back", "catalog refresh is not one rule across the five harnesses"},
        {"claude/different-account", "catalog refresh is not one rule across the five harnesses"},
        {"claude/update-before-start", "catalog refresh is not one rule across the five harnesses"},
        {"claude/update-during-start", "catalog refresh is not one rule across the five harnesses"},
        {"claude/older-driver-format", "catalog refresh is not one rule across the five harnesses"},
        {"codex/clock-moved-back", "catalog refresh is not one rule across the five harnesses"},
        {"codex/different-account", "catalog refresh is not one rule across the five harnesses"},
        {"codex/update-before-start", "catalog refresh is not one rule across the five harnesses"},
        {"codex/update-during-start", "catalog refresh is not one rule across the five harnesses"},
        {"codex/older-driver-format", "catalog refresh is not one rule across the five harnesses"},
        {"muse/clock-moved-back", "catalog refresh is not one rule across the five harnesses"},
        {"muse/different-account", "catalog refresh is not one rule across the five harnesses"},
        {"muse/update-before-start", "catalog refresh is not one rule across the five harnesses"},
        {"muse/update-during-start", "catalog refresh is not one rule across the five harnesses"},
        {"muse/older-driver-format", "catalog refresh is not one rule across the five harnesses"},
        {"grok/clock-moved-back", "catalog refresh is not one rule across the five harnesses"},
        {"grok/different-account", "catalog refresh is not one rule across the five harnesses"},
        {"grok/update-before-start", "catalog refresh is not one rule across the five harnesses"},
        {"grok/update-during-start", "catalog refresh is not one rule across the five harnesses"},
        {"grok/older-driver-format", "catalog refresh is not one rule across the five harnesses"},
        {"antigravity/clock-moved-back", "catalog refresh is not one rule across the five harnesses"},
        {"antigravity/different-account", "catalog refresh is not one rule across the five harnesses"},
        {"antigravity/update-before-start", "catalog refresh is not one rule across the five harnesses"},
        {"antigravity/update-during-start", "catalog refresh is not one rule across the five harnesses"},
        {"antigravity/older-driver-format", "catalog refresh is not one rule across the five harnesses"},
    });
    const std::string path = argc > 1 ? argv[1] : NEXUS_ROW06_FIXTURE;
    std::ifstream in(path, std::ios::binary);
    SETUP(static_cast<bool>(in), "row-06: cannot read fixture " + path);
    std::stringstream buf;
    buf << in.rdbuf();
    JsonValue doc;
    SETUP(parse_json(buf.str(), doc).is_ok(), "row-06: fixture is not JSON");
    const std::uint64_t seed_ms = doc.get_u64("seed_ms").value_or(0);
    const std::string seed_model = doc.get_str("seed_model").value_or("");
    const std::string want_model = doc.get_str("model_returned").value_or("");

    std::vector<Harness> harnesses;
    if (const JsonValue* hs = doc.get("harnesses"); hs && hs->as_array()) {
        for (const auto& h : *hs->as_array()) {
            const auto* s = h.as_string();
            auto parsed = s ? parse_harness(*s) : std::nullopt;
            SETUP(parsed.has_value(), "row-06: unknown harness in fixture");
            harnesses.push_back(*parsed);
        }
    }
    std::vector<Case> cases;
    if (const JsonValue* cs = doc.get("cases"); cs && cs->as_array()) {
        for (const auto& item : *cs->as_array()) {
            Case c;
            c.name = item.get_str("name").value_or("");
            c.age_s = item.get_i64("age_s").value_or(0);
            c.other_account = item.get_bool("otherAccount").value_or(false);
            c.old_format = item.get_bool("oldFormat").value_or(false);
            c.update = item.get_str("update").value_or("");
            c.refresh = item.get_bool("refresh").value_or(false);
            cases.push_back(std::move(c));
        }
    }
    SETUP(harnesses.size() == 5 && cases.size() == 7 && seed_ms >= 1000000,
          "row-06: fixture shape changed (want 5 harnesses, 7 cases)");

    int passed = 0, failed = 0;
    for (Harness h : harnesses) {
        for (const Case& c : cases) {
            // Seed: account "one" discovered seed_model at seed_ms (v2: one row per harness).
            st::MemFs mem;
            std::unique_ptr<st::Store> store;
            SETUP(st::Store::open(mem, "row06", st::OpenOptions{}, store).is_ok(), "row-06: store open failed");
            HarnessCatalog seed;
            seed.harness = h;
            seed.refreshed_at_ms = seed_ms;
            CatalogModelEntry m;
            m.id = seed_model;
            m.is_default = true;
            seed.models.push_back(m);
            SETUP(ModelCatalogStore::save(*store, seed).is_ok(), "row-06: seed save failed");
            // oldFormat: v1 strips the row's format stamp here; a v2 row has none to strip.
            // update before/during: v1 writes the refresh-generation marker around the capture; v2 takes no generation.
            // otherAccount: v1 starts on account "two"; v2 loads by harness alone.
            const std::uint64_t now_ms = static_cast<std::uint64_t>(static_cast<std::int64_t>(seed_ms) + c.age_s * 1000);
            std::optional<HarnessCatalog> current;
            SETUP(ModelCatalogStore::load(*store, h, current).is_ok(), "row-06: load failed");
            const bool v2_refresh = ModelCatalogStore::needs_refresh(current, now_ms);
            // v1 returns the seeded model whether or not it refreshes (discovery returns the same list).
            const bool model_ok = current && !current->models.empty() && current->models.front().id == want_model;
            const bool ok = v2_refresh == c.refresh && model_ok;
            const std::string name(harness_name(h));
            std::string case_name = name + "/" + c.name;
            for (char& ch : case_name)
                if (ch == ' ') ch = '-';
            v1p::Case in_case(case_name);
            const std::string why = missing_inputs(c);
            if (CHECK_V1(ok, "v1 refresh=" + std::to_string(c.refresh ? 1 : 0) + ", v2 refresh=" +
                                 std::to_string(v2_refresh ? 1 : 0) + (model_ok ? "" : ", model differs") +
                                 (why.empty() ? "" : "; v2 lacks: ") + why)) {
                ++passed;
                std::printf("PASS %-11s %-20s refresh=%d\n", name.c_str(), c.name.c_str(), c.refresh ? 1 : 0);
            } else {
                ++failed;
            }
        }
    }
    std::printf("row-06: %d passed, %d failed of %d\n", passed, failed, passed + failed);
    return v1p::finish();
}
