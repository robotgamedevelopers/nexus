// A synced record as facts: the JSON a window's Starlark reads (swap row t-sp-window-data, part 3).
//
// The engine carries facts and the game decides what to show and how to word it. So a record of a kind
// listed here decodes into a JSON object of its fields: numbers, flags, names, labels and lists, never a
// sentence made in C++. A view that wants a fact asks for its kind with the `sync_facts` builtin and
// reads the fields, with no C++ change and no restart.
//
// Scope: the caller passes records from its own WindowSync replica, so a window's Starlark sees only what
// that window's sync already holds. A kind not listed here (a raw driver, bus or outbox record, or a kind
// still to be listed) is not decoded at all.
#pragma once

#include "store.h"

#include <optional>
#include <string>
#include <string_view>

namespace nexus::app::sync {

// Whether `text` is well-formed UTF-8 with no zero byte, as a JSON reader takes it.
[[nodiscard]] bool facts_text_ok(std::string_view text) noexcept;

// Whether `kind` is one sync_facts decodes.
[[nodiscard]] bool sync_facts_kind(std::string_view kind) noexcept;

// The facts of one record of `kind` as a JSON object, or nullopt when the kind is not one sync_facts
// decodes, the record does not decode, or its text is not well-formed UTF-8.
[[nodiscard]] std::optional<std::string> record_facts_json(std::string_view kind, const store::Record& record);

}  // namespace nexus::app::sync
