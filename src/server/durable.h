// nexus-server's sessions on disk: the sync::SessionStore the server's Hub writes to, over the store
// (src/store/store.h). Each commit is one record of the store's journal, synced before commit returns or, in a batch,
// by the batch's flush, so the server acknowledges an action, and sends the state it made, only once it is durable. The sessions are kept in memory too,
// as the shared entries the down state is made of (sync/sessions.h). A store in an older format (ai tabs) opens
// as sessions, one per tab (store.h).

#pragma once

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "server/batch_writer.h"
#include "store/fs.h"
#include "store/store.h"
#include "sync/hub.h"

namespace nexus::server {

class DurableStore : public sync::SessionStore {
public:
    // Opens (or makes) the store in `dir` on `fs`, its lock first (store::Store::open). False, with why, when the store
    // cannot be opened; busy() then says whether that was another process holding its lock.
    bool open(store::Fs& fs, const std::string& dir, std::string* why, const store::StoreOptions& options = {});
    bool busy() const { return busy_; }
    // The descriptor the store's lock is held on (store::Store::lock_descriptor), for a swap's record: -1 when none.
    int lockDescriptor() const { return store_ ? store_->lock_descriptor() : -1; }

    // The open sessions are held in memory; a closed one is only its id here (its transcript stays in the store).
    const sync::StoredSession* find(sync::SessionId id) const override;
    std::size_t size() const override {
        return sessions_.size() + (fault_ == TestFault::CountClosed ? closed_.size() : 0);
    }
    std::vector<sync::SessionId> ids() const override;
    std::vector<sync::SessionId> closedIds() const override { return {closed_.begin(), closed_.end()}; }
    bool closed(sync::SessionId id) const override { return closed_.contains(id); }
    bool archived(sync::SessionId id) const override { return archived_.contains(id); }
    std::vector<sync::ArchivedSession> archivedPage(const std::string& ai, sync::SessionId before,
                                                    std::size_t count) const override;
    std::optional<sync::StoredSession> archivedSession(sync::SessionId id) const override;
    sync::SessionId nextId() const override { return store_ == nullptr ? 1 : store_->next_session(); }
    bool commit(sync::SessionId id, const std::vector<sync::SessionChange>& changes, const std::string& client,
                std::uint64_t num, std::string* why) override;
    std::uint64_t applied(const std::string& client) const override;
    std::vector<std::pair<std::string, std::uint64_t>> appliedFrom(const std::string& prefix) const override;
    bool failed() const override { return store_ == nullptr || store_->failed(); }

    const store::OpenReport& report() const { return report_; }

    // Test-only, for the trace binding's negative checks (tests/store/session_close_walk.cpp --fault), which TLC must
    // reject (models/SessionLife.tla): CountClosed counts closed sessions toward the limit, as before closing existed;
    // VolatileClose closes a session here but writes it to the store still open; VolatileLoad loads one here but
    // writes it to the store still archived; StaleLoad loads one without the step's driver change, so its turn as
    // archived stays; NeverDirty keeps a session clean here whatever goes into it, so Command-W would archive a dirty
    // session with no question. Never set by the server.
    enum class TestFault { None, CountClosed, VolatileClose, VolatileLoad, StaleLoad, NeverDirty };
    void testFault(TestFault fault) { fault_ = fault; }

    // Group commit (store::Store::begin_batch, flush): every commit until flush() is applied here and appended, and
    // all of them are made durable by flush()'s one sync. Nothing made by a step of the batch may leave the server
    // until flush() has returned true. False, with why, when the sync failed: then nothing of the batch may be told.
    // Enable once serving begins. The callback can only tick already staged links and must
    // never access the store, the hub, or anything that can call back into the writer.
    void serveWithWriter(std::function<void()> pump) {
        writer_ = std::make_unique<BatchWriter>(std::move(pump));
    }
    void beginBatch();
    bool flush(std::string* why);
    bool batching() const { return store_ != nullptr && store_->batching(); }
    std::uint64_t durableSeq() const { return store_ == nullptr ? 0 : store_->journal().durable_seq(); }
    std::uint64_t unflushed() const {
        return store_ == nullptr ? 0 : store_->journal().last_seq() - store_->journal().durable_seq();
    }

private:
    void sayNote();
    static sync::StoredSession held(const store::Session& session);

    std::unique_ptr<store::Store> store_;
    store::OpenReport report_;
    bool busy_ = false;
    std::map<sync::SessionId, sync::StoredSession> sessions_;
    std::set<sync::SessionId> closed_;
    std::set<sync::SessionId> archived_;     // the closed sessions that were archived: a load may open them again
    TestFault fault_ = TestFault::None;
    std::unique_ptr<BatchWriter> writer_;
};

} // namespace nexus::server
