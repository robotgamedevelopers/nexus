// nexus_asked's records in the A2 store (app/engine/asked_store.h): a round, its answers and who was asked survive the
// store closed and opened again (a server restart), an append is all its records or none, and the order kept is the
// order appended. In memory (store::MemFs); no clock, process, socket or network.
#include "app/engine/asked_store.h"
#include "app/store/fs.h"
#include "tests/check.h"

#include <memory>
#include <string>

namespace asked = nexus::app::broker::asked;
namespace store = nexus::app::store;
using nexus::app::engine::A2AskedStore;

namespace {

constexpr std::uint64_t kT0 = 1795996800000ULL;   // 2026-12-01 00:00 UTC

bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

}  // namespace

int main() {
    store::MemFs mem;
    std::string round;
    {
        std::unique_ptr<store::Store> s;
        CHECK(store::Store::open(mem, "store", store::OpenOptions{}, s).is_ok());
        A2AskedStore a2(*s);
        asked::Running running{"b1", "2.0.0", {{"t-fa-a", {"A thing", "doing"}}}};
        asked::AskedRounds rounds(a2, running);
        CHECK(rounds.load(nullptr));
        (void)rounds.pass(kT0, 7, {});
        const auto owed = rounds.pass(kT0 + 7 * asked::kDayMs, 7, {"ada", "bo"});
        CHECK(owed.size() == 2);
        round = rounds.rounds().back().id;
        CHECK(rounds.delivered(owed[0], kT0 + 7 * asked::kDayMs, nullptr));
        CHECK(rounds.answer("ada", "claude", round, "yes\twith a tab", "", "not yet\nsecond line", kT0 + 7 * asked::kDayMs + 1)
                  .error.empty());
        CHECK(s->close().is_ok());
    }
    {
        std::unique_ptr<store::Store> s;
        CHECK(store::Store::open(mem, "store", store::OpenOptions{}, s).is_ok());
        A2AskedStore a2(*s);
        asked::AskedRounds rounds(a2, asked::Running{"b2", "2.0.1", {{"t-fa-a", {"A thing", "done"}}}});
        CHECK(rounds.load(nullptr));
        const auto kept = rounds.rounds();
        CHECK(kept.size() == 1 && kept.back().id == round && kept.back().build == "b1" && kept.back().why == "asked weekly");
        CHECK(kept.back().rows.at("t-fa-a").state == "doing");
        CHECK(kept.back().asked.count("ada") == 1 && kept.back().asked.count("bo") == 0);
        const auto& a = kept.back().answers.at("ada");
        CHECK(a.good == "yes\twith a tab" && a.love == "not yet\nsecond line" && a.harness == "claude");
        // bo was never delivered: still owed after the restart, ada is not.
        const auto owed = rounds.pass(kT0 + 7 * asked::kDayMs + 2, 7, {"ada", "bo"});
        CHECK(owed.size() == 1 && owed[0].to == "bo");
        // The next round, after the restart, appends after what was kept and compares with it.
        const auto next = rounds.pass(kT0 + 14 * asked::kDayMs, 7, {"ada"});
        CHECK(next.size() == 1 && contains(next[0].body, "- A thing") && contains(next[0].body, "Last round (" + round + ")"));
        CHECK(s->list(A2AskedStore::kKind).size() >= 6);
        CHECK(s->close().is_ok());
    }
    {
        std::unique_ptr<store::Store> s;
        CHECK(store::Store::open(mem, "store", store::OpenOptions{}, s).is_ok());
        A2AskedStore a2(*s);
        asked::AskedRounds rounds(a2, asked::Running{});
        CHECK(rounds.load(nullptr));
        CHECK(rounds.rounds().size() == 2 && rounds.rounds().front().id == round);
        CHECK(s->close().is_ok());
    }
    return check::finish("app_engine_asked_store_test");
}
