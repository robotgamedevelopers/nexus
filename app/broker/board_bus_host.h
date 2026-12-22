// nexus application: the board's BoardHost over v2's own parts. Notes are the A9 bus's (BusEngine board_post /
// board_take, one winner by the bus's CAS); a note's files are A2 store records "bus.board_attachment" keyed
// "<note id>/<name>", the layout app/migration/handover.cpp writes for v1's files, so a migrated note's files and a
// new one's are read the same way.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "app/broker/board_tools.h"
#include "app/bus/bus.h"
#include "app/store/store.h"

namespace nexus::app::broker {

// A bus backend that can add records to the same store transaction as a bus commit (engine::A2StoreBusBackend,
// which keeps the bus in this same A2 store). A board note and its files then commit together or not at all.
class BusStoreTransaction {
public:
    virtual ~BusStoreTransaction() = default;
    [[nodiscard]] virtual const store::Store& bus_store() const = 0;
    [[nodiscard]] virtual bus::Status commit_keyed(std::uint64_t expected_meta_version, const bus::KeyedDelta& delta,
                                                   const std::function<store::Status(store::Transaction&)>& stage) = 0;
};

class BusBoardHost final : public BoardHost {
public:
    using OwnTempFn = std::function<std::string(const CallerContext&)>;

    BusBoardHost(bus::BusEngine& bus, store::Store& store, OwnTempFn own_temp = {})
        : bus_(bus), store_(store), own_temp_(std::move(own_temp)) {}

    bool visible(const std::string& ai, std::vector<BoardNoteInfo>& out, std::string& why) override;
    bool is_ai(const std::string& name, std::string& canonical) override;
    bool post(const std::string& ai, const std::string& to, const std::string& text,
              const std::vector<BoardUpload>& files, std::string& id, std::string& why) override;
    bool file(const std::string& note_id, const std::string& name, std::string& bytes, std::string& why) override;
    bool take(const std::string& ai, const std::string& note_id, std::string& why) override;
    void drop_files(const std::string& note_id) override;
    std::string own_temp(const CallerContext& caller) override { return own_temp_ ? own_temp_(caller) : std::string(); }

    static constexpr const char* kAttachmentKind = "bus.board_attachment";

private:
    bus::BusEngine& bus_;
    store::Store& store_;
    OwnTempFn own_temp_;
};

}  // namespace nexus::app::broker
