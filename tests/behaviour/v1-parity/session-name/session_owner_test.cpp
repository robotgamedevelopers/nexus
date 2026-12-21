#include "sync.h"

#include <cstdio>
#include <memory>

namespace replica = nexus::app::sync;
namespace storage = nexus::app::store;

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "line %d: %s failed\n", __LINE__, #expr); \
    return 1; \
} } while (false)

static bool owners_preserved(const replica::SessionCursorEngine& engine) {
    const auto first = engine.record_for(7);
    const auto second = engine.record_for(8);
    return first && first->ai == "stella" && engine.primary_of("stella") == 7 &&
           second && second->ai == "rowan" && engine.primary_of("rowan") == 8 &&
           engine.is_open(7) && engine.is_open(8);
}

int main() {
    storage::MemFs fs;
    std::unique_ptr<storage::Store> store;
    CHECK(storage::Store::open(fs, "session-owner", storage::OpenOptions{}, store).is_ok());
    {
        replica::SessionCursorEngine engine(*store);
        CHECK(engine.open().is_ok());
        CHECK(engine.register_session("stella", 7, true).is_ok());
        CHECK(engine.register_session("rowan", 8, true).is_ok());
        CHECK(owners_preserved(engine));

        CHECK(engine.register_session("rowan", 7, true).code == replica::Code::Refused);
        CHECK(owners_preserved(engine));

        replica::SessionActivityInputs state{};
        state.session_id = 7;
        state.ai = "stella";
        CHECK(engine.set_session_state(state).is_ok());
        state.ai = "rowan";
        CHECK(engine.set_session_state(state).code == replica::Code::Refused);
        CHECK(owners_preserved(engine));
    }

    replica::SessionCursorEngine reopened(*store);
    CHECK(reopened.open().is_ok());
    CHECK(owners_preserved(reopened));
    return 0;
}
