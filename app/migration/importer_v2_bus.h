// The v2 bus as the import kinds that add to it see it (row 5.3): the store under <to>/store and the bus's registry
// (bus.meta) in it, read, added to, and committed with the kind's records in one transaction. The sessions kind writes
// the registry first; a kind after it adds its records and what the registry counts of them (the next seq, the next
// note id and the epoch).
#pragma once

#include "importer.h"

#include "../bus/types.h"
#include "../store/store.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::migration {

struct V2Bus {
    std::unique_ptr<store::Store> store;
    bus::BusState meta;
    bool had_meta = false;
    std::uint64_t meta_version = 0;
    // v1's server id, as the registry carries it (the predecessor), so that every kind of one import names v1 alike.
    std::string v1_id;
};

// One record a kind puts: its store kind, its key and its bytes, and the schema it is put with.
struct V2Put {
    std::string kind;
    std::string key;
    std::string bytes;
    store::SchemaVersion schema{};
};

// Opens (makes) the v2 store and reads the registry, and names v1: the registry's predecessor when it has one (the
// sessions kind, or a kind before this one, wrote it); else made from v1's notes `epoch`; else, for a v1 with no
// epoch, minted (importer_v1_state.h), and a notice saying so is added to `notices`. No registry yet (a v1 with notes
// and no session store): a new one, with v1's server id as the predecessor below session 1.
[[nodiscard]] Status open_v2_bus(ImportSink& v2, std::string_view kind, std::string_view epoch, V2Bus& out,
                                 std::vector<std::string>& notices);

// Puts every record and the registry as it now is, in one transaction, and adds each to `summed` as
// "<kind>\n<key>\n<length>\n<bytes>" in that order (the registry last, without v2's server id): the kind's checksum is over it.
[[nodiscard]] Status commit_v2_bus(V2Bus& bus, std::string_view kind, const std::vector<V2Put>& puts,
                                   std::string& summed);

// Puts records that are not the bus's into the v2 store in one transaction, and adds each to `summed` as commit_v2_bus
// does. Nothing to put: the store is not opened.
[[nodiscard]] Status put_v2_records(ImportSink& v2, std::string_view kind, const std::vector<V2Put>& puts,
                                    std::string& summed);

}  // namespace nexus::app::migration
