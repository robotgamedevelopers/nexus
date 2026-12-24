#include "picker_info.h"

#include "sync.h"

#include <algorithm>
#include <utility>

namespace nexus::app::sync {

std::string model_catalog_key(const std::string& harness, const std::string& account) { return harness + "/" + account; }

store::Bytes encode_model_catalog_record(const ModelCatalogRecord& rec) {
    store::Writer w;
    w.u8(1u);
    w.str(rec.harness);
    w.str(rec.account);
    w.u32(static_cast<std::uint32_t>(rec.models.size()));
    for (const CatalogModel& m : rec.models) {
        w.str(m.id);
        w.str(m.family);
        w.str(m.context);
        w.str(m.resolved);
        w.str(m.default_effort);
        w.u32(static_cast<std::uint32_t>(m.efforts.size()));
        for (const std::string& e : m.efforts) w.str(e);
    }
    return w.take();
}

bool decode_model_catalog_record(store::ByteSpan data, ModelCatalogRecord& out) {
    store::Reader r(data);
    if (r.u8() != 1u) return false;
    ModelCatalogRecord rec;
    rec.harness = r.str();
    rec.account = r.str();
    // No reserve: the counts are the sender's word, and a short record ends each loop at its first missing byte.
    const std::uint32_t models = r.u32();
    for (std::uint32_t i = 0; i < models; ++i) {
        CatalogModel m;
        m.id = r.str();
        m.family = r.str();
        m.context = r.str();
        m.resolved = r.str();
        m.default_effort = r.str();
        const std::uint32_t efforts = r.u32();
        if (!r.ok() || m.id.empty()) return false;
        for (std::uint32_t k = 0; k < efforts; ++k) {
            m.efforts.push_back(r.str());
            if (!r.ok()) return false;
        }
        rec.models.push_back(std::move(m));
    }
    if (!r.ok() || !r.done() || rec.harness.empty()) return false;
    out = std::move(rec);
    return true;
}

std::optional<ModelCatalogRecord> read_replicated_model_catalog(const WindowSync& win, const std::string& harness,
                                                                const std::string& account) {
    const auto rec = win.get(kKindModelCatalog, model_catalog_key(harness, account));
    ModelCatalogRecord out;
    if (!rec || !decode_model_catalog_record(rec->value, out) || out.harness != harness || out.account != account) {
        return std::nullopt;
    }
    return out;
}

store::Bytes encode_archived_session_record(const ArchivedSessionRecord& rec) {
    store::Writer w;
    w.u8(1u);
    w.u64(rec.session_id);
    w.str(rec.ai);
    w.str(rec.name);
    return w.take();
}

bool decode_archived_session_record(store::ByteSpan data, ArchivedSessionRecord& out) {
    store::Reader r(data);
    if (r.u8() != 1u) return false;
    ArchivedSessionRecord rec;
    rec.session_id = r.u64();
    rec.ai = r.str();
    rec.name = r.str();
    if (!r.ok() || !r.done() || rec.session_id == 0 || rec.ai.empty()) return false;
    out = std::move(rec);
    return true;
}

std::vector<ArchivedSessionRecord> read_replicated_archived_sessions(const WindowSync& win, const std::string& ai) {
    std::vector<ArchivedSessionRecord> out;
    for (const store::Record& rec : win.list(kKindArchivedSession)) {
        ArchivedSessionRecord a;
        if (decode_archived_session_record(rec.value, a) && a.ai == ai && rec.key == std::to_string(a.session_id)) {
            out.push_back(std::move(a));
        }
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.session_id > b.session_id; });
    return out;
}

}  // namespace nexus::app::sync
