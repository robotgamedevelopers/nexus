// The v2 bus for the import kinds that add to it (importer_v2_bus.h).
#include "importer_v2_bus.h"

#include "importer_v1_state.h"
#include "v1_parsers.h"

namespace nexus::app::migration {

namespace {

store::Status put_all(store::Transaction& tx, const std::vector<V2Put>& puts) {
    for (const V2Put& p : puts) {
        if (auto s = tx.put(p.kind, p.key, store::Bytes(p.bytes.begin(), p.bytes.end()), p.schema); !s.is_ok()) return s;
    }
    return store::Status::ok();
}

void sum_all(const std::vector<V2Put>& puts, std::string& summed) {
    for (const V2Put& p : puts) {
        summed += p.kind + "\n" + p.key + "\n" + std::to_string(p.bytes.size()) + "\n" + p.bytes;
    }
}

}  // namespace

Status open_v2_bus(ImportSink& v2, std::string_view kind, std::string_view epoch, V2Bus& out,
                   std::vector<std::string>& notices) {
    out = V2Bus{};
    if (const Status os = open_v2_store(v2, kind, out.store); !os.ok()) return os;
    store::Record rec;
    if (out.store->get_into("bus.meta", "state", rec)) {
        out.had_meta = true;
        out.meta_version = rec.version;
        if (const auto ds = bus::decode_meta(std::string(rec.value.begin(), rec.value.end()), out.meta); !ds.ok) {
            return Status::IoError("import: " + std::string(kind) + ": the bus registry does not decode: " +
                                   ds.message);
        }
    }
    if (!out.meta.predecessors.empty()) {
        out.v1_id = out.meta.predecessors.front().guid;
        return Status::Ok();
    }
    if (!epoch.empty()) {
        out.v1_id = v1_server_id(epoch);
    } else {
        out.v1_id = mint_v1_server_id();
        notices.push_back("v1 has no notes epoch (it writes one only with its first note or wake), so its server id "
                          "was minted for this import: " + out.v1_id);
    }
    out.meta.predecessors.push_back(bus::PredecessorServer{out.v1_id, out.meta.next_session_id});
    return Status::Ok();
}

Status commit_v2_bus(V2Bus& b, std::string_view kind, const std::vector<V2Put>& puts, std::string& summed) {
    const std::string meta = bus::encode_meta(b.meta);
    const auto committed = b.store->transact([&](store::Transaction& tx) {
        if (auto s = put_all(tx, puts); !s.is_ok()) return s;
        const store::Bytes m(meta.begin(), meta.end());
        return b.had_meta ? tx.put_if_version("bus.meta", "state", m, b.meta_version) : tx.put("bus.meta", "state", m);
    });
    if (!committed.is_ok()) return Status::IoError("import: " + std::string(kind) + ": " + committed.message());
    sum_all(puts, summed);
    // Without v2's own server id, which each import draws afresh (importer_sessions.cpp).
    bus::BusState of_v1 = b.meta;
    of_v1.server_guid.clear();
    const std::string same = bus::encode_meta(of_v1);
    summed += "bus.meta\nstate\n" + std::to_string(same.size()) + "\n" + same;
    return Status::Ok();
}

Status put_v2_records(ImportSink& v2, std::string_view kind, const std::vector<V2Put>& puts, std::string& summed) {
    if (puts.empty()) return Status::Ok();
    std::unique_ptr<store::Store> st;
    if (const Status os = open_v2_store(v2, kind, st); !os.ok()) return os;
    const auto committed = st->transact([&](store::Transaction& tx) { return put_all(tx, puts); });
    if (!committed.is_ok()) return Status::IoError("import: " + std::string(kind) + ": " + committed.message());
    sum_all(puts, summed);
    return Status::Ok();
}

}  // namespace nexus::app::migration
