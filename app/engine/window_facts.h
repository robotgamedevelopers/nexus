// The window's `sync_facts` capability (swap row t-sp-window-data, part 3): the facts of the records of one
// kind that this window's own sync replica holds, decoded by app/sync/sync_facts.h, as the JSON list the
// Starlark builtin returns: [{"key": ..., "version": ..., "facts": {...}}, ...] in key order. Read at call
// time, so a script edited while nexus runs sees the facts as they are now. Scope is the replica: what
// the server does not expose to this window is not here to read.
#pragma once

#include "app/common/json_needle.h"
#include "app/sync/sync.h"
#include "app/sync/sync_facts.h"

#include <string>
#include <vector>

namespace nexus::app::engine {

// False, with the reason in `out`, for a kind sync_facts does not decode. A record that does not decode
// is left out of the list.
inline bool sync_facts_json(const sync::WindowSync& win, const std::string& kind, const std::string& key,
                            std::string& out) {
    if (!sync::sync_facts_kind(kind)) {
        out = "sync_facts: no facts for kind '" + kind + "'";
        return false;
    }
    std::vector<store::Record> records;
    if (key.empty()) {
        records = win.list(kind);
    } else if (auto one = win.get(kind, key)) {
        records.push_back(std::move(*one));
    }
    std::string json = "[";
    bool first = true;
    for (const auto& rec : records) {
        const auto facts = sync::record_facts_json(kind, rec);
        if (!facts || !sync::facts_text_ok(rec.key)) continue;  // one bad record never fails the call
        const std::string key_json = common::json_escape_needle(rec.key, false, false, false);
        json += first ? "" : ",";
        first = false;
        json += "{\"key\":\"" + key_json + "\",\"version\":" + std::to_string(rec.version) + ",\"facts\":" + *facts + "}";
    }
    out = json + "]";
    return true;
}

}  // namespace nexus::app::engine
