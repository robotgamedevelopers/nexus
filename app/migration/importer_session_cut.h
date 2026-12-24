// How much of a very long session the import leaves behind (importer_sessions.cpp): v2 keeps a session in one record.
#pragma once

#include "../drivers/json.h"
#include "../drivers/sessions.h"

#include <cstddef>
#include <vector>

namespace nexus::app::migration {

// What an entry takes in its session's record, as the driver writes one (app/drivers/sessions.cpp serialize_session), its
// escapes and fields with it, without the comma.
inline std::size_t v2_record_bytes(const drivers::SessionSnapshot::TranscriptItem& item) {
    using Kind = drivers::SessionSnapshot::TranscriptItem::Kind;
    drivers::JsonValue::Object o;
    o["kind"] = item.kind == Kind::UserPrompt ? "user" : item.kind == Kind::AiText ? "ai" : "notice";
    o["turn"] = drivers::JsonValue(item.turn);
    o["text"] = item.text;
    if (item.peer) o["peer"] = true;
    if (item.at_ms != 0) o["at_ms"] = drivers::JsonValue(item.at_ms);
    return drivers::JsonValue(std::move(o)).dump().size();
}

// The fewest of the oldest entries whose going frees `excess` bytes of the record; all of them when that is not enough.
inline std::size_t v2_entries_to_cut(const std::vector<drivers::SessionSnapshot::TranscriptItem>& items, std::size_t excess) {
    std::size_t cut = 0, freed = 0;
    while (cut < items.size() && freed < excess) freed += v2_record_bytes(items[cut++]);
    return cut;
}

}  // namespace nexus::app::migration
