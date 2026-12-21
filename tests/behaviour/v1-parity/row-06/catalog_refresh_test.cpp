// v1 parity, PORTS row 6 (v1.0.72, PR #1733): one model-catalog refresh rule for all five harnesses.
//
// Exercise ModelCatalogStore::refresh with v1's shared corpus. Discovery always reports the
// original model, so count calls and check the persisted timestamp independently of the result.
//
// Usage: v1_parity_row06_test [fixture.json]. Exit 0 only when all 35 match v1.

#include "adapters.h"
#include "json.h"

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

} // namespace

int main(int argc, char** argv) {
    const std::string path = argc > 1 ? argv[1] : NEXUS_ROW06_FIXTURE;
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "row-06: cannot read fixture %s\n", path.c_str());
        return 2;
    }
    std::stringstream buf;
    buf << in.rdbuf();
    JsonValue doc;
    if (!parse_json(buf.str(), doc).is_ok()) {
        std::fprintf(stderr, "row-06: fixture is not JSON\n");
        return 2;
    }
    const std::uint64_t seed_ms = doc.get_u64("seed_ms").value_or(0);
    const std::string seed_model = doc.get_str("seed_model").value_or("");
    const std::string want_model = doc.get_str("model_returned").value_or("");

    std::vector<Harness> harnesses;
    if (const JsonValue* hs = doc.get("harnesses"); hs && hs->as_array()) {
        for (const auto& h : *hs->as_array()) {
            const auto* s = h.as_string();
            auto parsed = s ? parse_harness(*s) : std::nullopt;
            if (!parsed) {
                std::fprintf(stderr, "row-06: unknown harness in fixture\n");
                return 2;
            }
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
    if (harnesses.size() != 5 || cases.size() != 7 || seed_ms < 1000000) {
        std::fprintf(stderr, "row-06: fixture shape changed (want 5 harnesses, 7 cases)\n");
        return 2;
    }

    int passed = 0, failed = 0;
    for (Harness h : harnesses) {
        for (const Case& c : cases) {
            // Each session starts with a fresh store and one prior discovery.
            st::MemFs mem;
            std::unique_ptr<st::Store> store;
            if (!st::Store::open(mem, "row06", st::OpenOptions{}, store).is_ok()) {
                std::fprintf(stderr, "row-06: store open failed\n");
                return 2;
            }
            HarnessCatalog seed;
            seed.harness = h;
            seed.account = "one";
            if (c.old_format) seed.format = 0;
            seed.refreshed_at_ms = seed_ms;
            CatalogModelEntry m;
            m.id = seed_model;
            m.is_default = true;
            seed.models.push_back(m);
            if (!ModelCatalogStore::save(*store, seed).is_ok()) {
                std::fprintf(stderr, "row-06: seed save failed\n");
                return 2;
            }
            const std::string account = c.other_account ? "two" : "one";
            if (c.update == "before" && !ModelCatalogStore::mark_due(*store, h).is_ok()) {
                std::fprintf(stderr, "row-06: update before start failed\n");
                return 2;
            }
            const auto captured = ModelCatalogStore::generation(*store, h);
            if (c.update == "during" && !ModelCatalogStore::mark_due(*store, h).is_ok()) {
                std::fprintf(stderr, "row-06: update during start failed\n");
                return 2;
            }
            const std::uint64_t now_ms = static_cast<std::uint64_t>(static_cast<std::int64_t>(seed_ms) + c.age_s * 1000);
            int calls = 0;
            const auto discover = [&](HarnessCatalog& result) {
                ++calls;
                result = seed;
                return Status::ok();
            };
            std::optional<HarnessCatalog> current;
            const bool refresh_ok = ModelCatalogStore::refresh(*store, h, account, captured, now_ms,
                                                                discover, current).is_ok();
            const bool model_ok = current && !current->models.empty() && current->models.front().id == want_model;
            std::optional<HarnessCatalog> saved;
            const auto expected_ms = c.refresh ? now_ms : seed_ms;
            const bool saved_ok = ModelCatalogStore::load(*store, h, account, saved).is_ok() && saved &&
                                  saved->refreshed_at_ms == expected_ms && saved->account == account &&
                                  saved->generation == captured && saved->format == 1 &&
                                  !saved->models.empty() && saved->models.front().id == want_model;
            bool isolation_ok = true;
            if (c.other_account) {
                std::optional<HarnessCatalog> original;
                isolation_ok = ModelCatalogStore::load(*store, h, "one", original).is_ok() && original &&
                               original->account == "one" && original->refreshed_at_ms == seed_ms;
            }
            if (c.update == "during") {
                // A second update races with the next discovery itself. Its late result
                // must not replace the prior success or consume the newer marker.
                const auto next = ModelCatalogStore::generation(*store, h);
                int races = 0;
                const auto race = [&](HarnessCatalog& result) {
                    ++races;
                    result = seed;
                    result.models.front().id = "obsolete";
                    return ModelCatalogStore::mark_all_due(*store);
                };
                isolation_ok = ModelCatalogStore::refresh(*store, h, account, next, now_ms, race, current).is_ok() &&
                               races == 1 && current && current->refreshed_at_ms == seed_ms &&
                               ModelCatalogStore::load(*store, h, account, saved).is_ok() && saved &&
                               saved->refreshed_at_ms == seed_ms && !saved->models.empty() &&
                               saved->models.front().id == seed_model &&
                               ModelCatalogStore::generation(*store, h) != next;
            }
            const bool ok = refresh_ok && calls == (c.refresh ? 1 : 0) && model_ok && saved_ok && isolation_ok;
            const std::string name(harness_name(h));
            if (ok) {
                ++passed;
                std::printf("PASS %-11s %-20s refresh=%d\n", name.c_str(), c.name.c_str(), c.refresh ? 1 : 0);
            } else {
                ++failed;
                std::printf("FAIL %-11s %-20s expected calls=%d actual=%d%s%s%s\n", name.c_str(), c.name.c_str(),
                            c.refresh ? 1 : 0, calls, refresh_ok ? "" : ", refresh failed",
                            model_ok ? "" : ", model differs",
                            saved_ok && isolation_ok ? "" : ", persisted catalog differs");
            }
        }
    }
    std::printf("row-06: %d passed, %d failed of %d\n", passed, failed, passed + failed);
    return failed == 0 ? 0 : 1;
}
