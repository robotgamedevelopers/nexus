#include "sync.h"

#include <cstdio>
#include <memory>

namespace replica = nexus::app::sync;
namespace storage = nexus::app::store;

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "line %d: %s failed\n", __LINE__, #expr); \
    return 1; \
} } while (false)

int main() {
    storage::MemFs fs;
    std::unique_ptr<storage::Store> store;
    CHECK(storage::Store::open(fs, "replica-identity", storage::OpenOptions{}, store).is_ok());
    replica::MemoryChannelPair channels;
    replica::ServerSync server(*store, channels.server_side());
    CHECK(server.start().is_ok());
    replica::WindowSync window(channels.window_side());

    // Replace a valid row with a well-formed cursor for another session, then repair it.
    for (const auto id : {7u, 8u, 7u}) {
        const auto bytes = replica::encode_session_cursor_record({id, "stella"});
        CHECK(store->transact([&](storage::Transaction& tx) {
            return tx.put(replica::kKindSessionCursor, "7", bytes);
        }).is_ok());
        for (int i = 0; i < 6; ++i) {
            CHECK(window.tick().is_ok());
            CHECK(server.tick().is_ok());
            CHECK(window.tick().is_ok());
        }

        const auto raw = window.get(replica::kKindSessionCursor, "7");
        CHECK(raw && raw->value == bytes);
        const auto cursor = replica::read_replicated_session_cursor(window, 7);
        const auto live = replica::read_replicated_live_sessions(window, "stella");
        if (id == 7) {
            CHECK(cursor && cursor->session_id == 7);
            CHECK(live.size() == 1 && live.front().session_id == 7);
        } else {
            CHECK(!cursor);
            CHECK(live.empty());
        }
    }
    return 0;
}
