// What the window's pickers choose from (PORT.md piece D2, for W6):
//
//   model_catalog      the models a harness offers on an account, their effort levels and defaults (v1.0.80 SessionInfo::
//                      catalog, drivers/claude/src/discovery.ts, drivers/rpc/nexus_rpc/catalog.py). One record for each
//                      harness and account, under model_catalog_key; a session finds its own by its session_info.
//   archived_session   one record for each session of an AI that was archived and can be loaded again, under its id: its
//                      AI and its name (v1 Hub::archivedPage). v1 sent the list in pages when the window asked, since
//                      its state went whole; here a record goes to a window once, so the whole list is always there.
//
// Facts only: what a session with no name is called is the game's word. Written by the server (app/engine/
// picker_facts.h) when they change.
#pragma once

#include "store.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace nexus::app::sync {

class WindowSync;

inline constexpr const char* kKindModelCatalog = "model_catalog";
inline constexpr const char* kKindArchivedSession = "archived_session";

struct CatalogModel {
    std::string id;               // the name the picker offers and a session is set to
    // One model offered with two contexts: its family, and this row's context (empty: the standard one). The script
    // makes the label (scripts/views/model_names.star). No family: the name is enough.
    std::string family;
    std::string context;
    std::string resolved;         // the harness's own id for it, when that is told; empty otherwise
    std::string default_effort;   // the level it runs at with none chosen, when that is told
    std::vector<std::string> efforts;
    bool operator==(const CatalogModel& o) const noexcept {
        return id == o.id && family == o.family && context == o.context && resolved == o.resolved && default_effort == o.default_effort &&
               efforts == o.efforts;
    }
};

struct ModelCatalogRecord {
    std::string harness;
    std::string account;                 // empty: the harness's own login
    std::vector<CatalogModel> models;    // in the harness's order; with none chosen, a Claude or Codex session runs on the first
    bool operator==(const ModelCatalogRecord& o) const noexcept {
        return harness == o.harness && account == o.account && models == o.models;
    }
};

struct ArchivedSessionRecord {
    std::uint64_t session_id = 0;
    std::string ai;
    std::string name;    // its own, else one taken from its first prompt; empty for neither
    bool operator==(const ArchivedSessionRecord& o) const noexcept {
        return session_id == o.session_id && ai == o.ai && name == o.name;
    }
};

[[nodiscard]] std::string model_catalog_key(const std::string& harness, const std::string& account);
[[nodiscard]] store::Bytes encode_model_catalog_record(const ModelCatalogRecord& rec);
[[nodiscard]] bool decode_model_catalog_record(store::ByteSpan data, ModelCatalogRecord& out);
[[nodiscard]] std::optional<ModelCatalogRecord> read_replicated_model_catalog(const WindowSync& win,
                                                                              const std::string& harness,
                                                                              const std::string& account);

[[nodiscard]] store::Bytes encode_archived_session_record(const ArchivedSessionRecord& rec);
[[nodiscard]] bool decode_archived_session_record(store::ByteSpan data, ArchivedSessionRecord& out);
// The AI's archived sessions, newest (highest id) first.
[[nodiscard]] std::vector<ArchivedSessionRecord> read_replicated_archived_sessions(const WindowSync& win,
                                                                                   const std::string& ai);

}  // namespace nexus::app::sync
