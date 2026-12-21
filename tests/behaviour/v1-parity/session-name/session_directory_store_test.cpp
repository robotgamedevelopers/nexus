#include "app/broker/store_session_directory.h"

#include <cstdio>
#include <memory>

namespace broker = nexus::app::broker;
namespace replica = nexus::app::sync;
namespace storage = nexus::app::store;

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "line %d: %s failed\n", __LINE__, #expr); \
    return 1; \
} } while (false)

int main() {
    storage::MemFs fs;
    std::unique_ptr<storage::Store> store;
    CHECK(storage::Store::open(fs, "directory", storage::OpenOptions{}, store).is_ok());
    replica::SessionCursorEngine cursor(*store);
    CHECK(cursor.open().is_ok());
    CHECK(cursor.register_session("ada", 4, true).is_ok());
    CHECK(cursor.register_session("bea", 7, true).is_ok());
    std::vector<replica::SyncedTranscriptEntry> entries(2);
    entries[0].entry_seq = 1;
    entries[0].kind = replica::SyncedTranscriptKind::Person;
    entries[0].peer = true;
    entries[0].text = "private peer note";
    entries[1].entry_seq = 2;
    entries[1].kind = replica::SyncedTranscriptKind::Person;
    entries[1].text = "Ordinary prompt";
    CHECK(store->transact([&](storage::Transaction& tx) {
        return tx.put(replica::kKindSessionTranscript, "4", replica::encode_synced_transcript(4, 0, entries));
    }).is_ok());

    broker::CallerContext caller;
    caller.owner = "owner-x";
    caller.ai_name = "ada";
    caller.session_id = "4";
    auto list = broker::JsonValue::make_object();
    list.set("action", broker::JsonValue::make_string("show sessions"));
    auto name = broker::JsonValue::make_object();
    name.set("action", broker::JsonValue::make_string("name"));
    name.set("text", broker::JsonValue::make_string("My Notes"));
    auto call = [&](const broker::JsonValue& args) {
        return broker::store_session_directory(*store, {"ada", "bea"}, caller, args);
    };
    const auto page = call(list);
    CHECK(page.first && page.second.find("Ordinary prompt") != std::string::npos);
    CHECK(page.second.find("private peer note") == std::string::npos);
    CHECK(call(name).first);
    CHECK(call(list).second.find("my notes") != std::string::npos);
    caller.session_id = "7";
    CHECK(!call(name).first && !call(list).first);
    CHECK(!store->get(replica::kKindSessionName, "7"));
    caller.session_id = "4";
    CHECK(cursor.close_session(4).is_ok());
    CHECK(!call(name).first && !call(list).first);
    return 0;
}
