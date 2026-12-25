// What one script call leaves behind: all of it, or nothing (app/engine/models/ScriptCommit.tla).
//
// A sprint tick makes many changes, and a script can be stopped between any two (its deadline, an error, the process
// ending). When each change was committed as it was made, a stopped tick left half: a card dealt whose seat was never
// told, a stream marked as announced that never was, and no later tick made it good.
//
// So a call works on a ScriptTx. Its sprint writes are staged there and its own reads see them; its messages and
// reservation claims are staged beside them. When the script has returned, everything is committed in one store
// transaction, the messages and claims as one outbox record. Only then are they carried out, from the outbox, and the
// record erased. Whatever stops the process in between, the next one takes the outbox up again; each message carries
// an upstream id made of the record's key and its place, so the bus takes it once.
//
// Two things are outside this. host_store_commit (the fleet's records) still commits when it is called. And an act on
// the world outside the store cannot be staged: land_card marks its card "landing" and then asks for a git merge, which
// inside one call would run before the mark is durable, so the engine refuses edges_fetch_and_merge in a script call.
// Whoever wires the merge makes it an effect, carried out after the commit, with its result a call of its own.
#pragma once

#include "app/store/store.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace nexus::app::engine {

struct ScriptEffect {
    enum class Op { BusSend, Claim, Release };
    Op op = Op::BusSend;
    std::string seat;      // the sender of a message, or the seat of a claim or release
    std::string to;        // BusSend
    std::string subject;   // BusSend
    std::string body;      // BusSend, as the bus's own scan left it
    std::string card;      // Claim
};

class ScriptTx {
public:
    struct Item {
        std::string key;
        std::string value;
        std::uint64_t version = 0;
    };

    static constexpr const char* kKind = "sprint";
    static constexpr const char* kOutboxKind = "sprint_outbox";
    static constexpr const char* kOutboxAsideKind = "sprint_outbox_aside";

    explicit ScriptTx(store::Store& store) : store_(store) {}
    ScriptTx(const ScriptTx&) = delete;
    ScriptTx& operator=(const ScriptTx&) = delete;

    [[nodiscard]] std::optional<Item> get(const std::string& key) const;
    [[nodiscard]] std::vector<Item> list(const std::string& prefix) const;

    // The caller read `key` at `version` (get's, or 0 for a record that was not there): the commit is refused as a
    // conflict if the store's record is another by then.
    void expect(const std::string& key, std::uint64_t version);
    // Stages every write (nullopt erases), or none: a write the store would refuse is refused here, in its words.
    [[nodiscard]] store::Status write(const std::map<std::string, std::optional<std::string>>& writes);
    void add(ScriptEffect effect) { effects_.push_back(std::move(effect)); }

    // The version a staged record has: that of the transaction it will be committed in.
    [[nodiscard]] std::uint64_t version() const { return version_; }
    [[nodiscard]] bool empty() const { return staged_.empty() && effects_.empty(); }
    [[nodiscard]] const std::vector<ScriptEffect>& effects() const { return effects_; }

    [[nodiscard]] store::Status commit();

private:
    store::Store& store_;
    std::uint64_t version_ = 0;
    std::map<std::string, std::uint64_t> base_;   // versions in the store when first read or written
    std::map<std::string, std::optional<std::string>> staged_;
    std::vector<ScriptEffect> effects_;
};

// The effects of one committed call, still to be carried out.
struct ScriptOutboxBatch {
    std::string key;
    std::vector<ScriptEffect> effects;
};

inline constexpr const char* kScriptUpstreamPrefix = "script/";   // bus::BusEngine::kOwnUpstreamPrefix
[[nodiscard]] std::string script_upstream_id(const ScriptOutboxBatch& batch, std::size_t place);

// The oldest batch, if there is one. A record that cannot be read is an error that names it.
[[nodiscard]] store::Status oldest_script_batch(const store::Store& store, std::optional<ScriptOutboxBatch>& out);

struct ScriptOutboxHands {
    enum class Outcome { Done, Refused, Owed };   // Owed: the store failed, which says nothing about the effect
    std::function<Outcome(const ScriptEffect& effect, const std::string& upstream_id, std::string& why)> carry_out;
    // An effect refused for good, or a record that cannot be read (an empty effect): it is dropped, and told here.
    std::function<void(const ScriptEffect& effect, const std::string& why)> refused;
    // No batch is left, so no upstream id of one can come again.
    std::function<void()> forget_ids;
    // For tests: after each step ("committed", "sent", "erased", "forgot"); true ends the process there.
    std::function<bool(const char* step, const ScriptEffect* effect)> stopped;
};

// Carries out every batch, oldest first, and erases each when all of it is done. False when something is still owed.
bool settle_script_outbox(store::Store& store, const ScriptOutboxHands& hands);

} // namespace nexus::app::engine
