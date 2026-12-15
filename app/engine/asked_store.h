#pragma once

#include "app/broker/asked.h"
#include "app/store/store.h"

#include <cstdint>
#include <mutex>

namespace nexus::app::engine {

// nexus_asked's records (app/broker/asked.h) in the A2 store: kind "asked_record", one record per key, the key the
// record's place in the order appended (twenty digits), the value its stream on the first line and v1's record line
// after it. An append is one A2 transaction: all its records or none. Keeps app/broker with no link edge to the store.
class A2AskedStore final : public broker::asked::AskedStore {
public:
    static constexpr const char* kKind = "asked_record";

    explicit A2AskedStore(store::Store& store) noexcept : store_(store) {}
    bool load(std::vector<broker::asked::Record>& out, std::string& why) override;
    bool append(const std::vector<broker::asked::Record>& records, std::string& why) override;

private:
    std::uint64_t next_unlocked();

    std::mutex mu_;
    store::Store& store_;
    std::uint64_t next_ = 0;   // 0: not yet read from the store
};

}  // namespace nexus::app::engine
