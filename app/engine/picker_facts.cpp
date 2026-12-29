#include "app/engine/picker_facts.h"

#include "app/bus/types.h"
#include "app/sync/picker_info.h"
#include "app/sync/prompt_outbox.h"

#include <map>
#include <utility>

namespace nexus::app::engine {

namespace {

// Makes the stored records of `kind` the ones in `want`, in one commit; nothing is written when they are already.
store::Status make_records(store::Store& store, const char* kind, std::map<std::string, store::Bytes> want) {
    std::vector<std::string> gone;
    for (const store::Record& held : store.list(kind)) {
        const auto it = want.find(held.key);
        if (it == want.end()) gone.push_back(held.key);
        else if (it->second == held.value) want.erase(it);
    }
    if (gone.empty() && want.empty()) return store::Status::ok();
    return store.transact([&](store::Transaction& tx) {
        for (const auto& key : gone) {
            if (const auto st = tx.erase(kind, key); !st.is_ok()) return st;
        }
        for (const auto& [key, value] : want) {
            if (const auto st = tx.put(kind, key, value); !st.is_ok()) return st;
        }
        return store::Status::ok();
    });
}

}  // namespace


std::string picker_session_name(const store::Store& store, const drivers::SessionSnapshot& snap,
                                const std::string& session_id) {
    if (const auto shown = sync::read_session_name(store, session_id); !shown.empty()) return shown;
    sync::CalledNames names;
    if (!sync::load_called_names(store, session_id, names)) names = {};
    if (names.prompt_decided) return {};
    bool first = true;
    for (const auto& entry : snap.transcript) {
        if (entry.kind != drivers::SessionSnapshot::TranscriptItem::Kind::UserPrompt || entry.peer) continue;
        const auto text = sync::trim_session_name(entry.text);
        if (!snap.goal.empty() && text == snap.goal) continue;
        auto name = sync::session_name_of_prompt(entry.text);
        if (name.empty()) continue;
        if (first) {
            first = false;
            if (sync::text_is_opening(entry.text, sync::opening_of(names))) continue;
        }
        return name;
    }
    return {};
}

PickerFacts::PickerFacts(store::Store& store, const drivers::DriverSessionManager& drivers, Shown shown)
    : store_(store), drivers_(drivers), shown_(std::move(shown)) {}

store::Status PickerFacts::tick() {
    if (catalogs_seen_ != drivers_.catalogs_version()) {
        if (const auto st = publish_catalogs(); !st.is_ok()) return st;
        catalogs_seen_ = drivers_.catalogs_version();
    }
    std::uint64_t version = 0;
    if (!store_.try_get_bytes("bus.meta", "state", register_bytes_, &version)) version = 0;
    if (register_seen_ != version) {
        if (const auto st = publish_archived(version != 0); !st.is_ok()) return st;
        register_seen_ = version;
    }
    return store::Status::ok();
}

store::Status PickerFacts::publish_catalogs() {
    std::map<std::string, store::Bytes> want;
    for (const auto& [of, catalog] : drivers_.catalogs()) {
        sync::ModelCatalogRecord rec;
        rec.harness = std::string(drivers::harness_name(of.first));
        rec.account = of.second;
        for (const auto& m : catalog.models) {
            rec.models.push_back(sync::CatalogModel{m.id, m.family, m.context, m.resolved, m.default_effort, m.efforts});
        }
        if (rec.models.empty()) continue;
        want[sync::model_catalog_key(rec.harness, rec.account)] = sync::encode_model_catalog_record(rec);
    }
    return make_records(store_, sync::kKindModelCatalog, std::move(want));
}

store::Status PickerFacts::publish_archived(bool has_register) {
    bus::BusState known;
    if (has_register) {
        const std::string text(register_bytes_.begin(), register_bytes_.end());
        // One that does not read is the bus's to report; the list stays as it was.
        if (!bus::decode_meta(text, known).ok) return store::Status::ok();
    }
    std::map<std::string, store::Bytes> want;
    for (const auto& s : known.sessions) {
        if (!s.archived || s.instance != "local") continue;
        const std::string sid = std::to_string(s.id);
        const drivers::SessionSnapshot* snap = drivers_.session(sid);
        // With no driver record there is no conversation to load (one that never came to be, say).
        if (snap == nullptr || snap->config.ai_name != s.ai_name || !shown_(sid, s.ai_name)) continue;
        want[sid] = sync::encode_archived_session_record({s.id, s.ai_name, picker_session_name(store_, *snap, sid)});
    }
    return make_records(store_, sync::kKindArchivedSession, std::move(want));
}

}  // namespace nexus::app::engine
