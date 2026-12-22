// The v2 bus for the import kinds that add to it (importer_v2_bus.h).
#include "importer_v2_bus.h"

#include "v1_parsers.h"

namespace nexus::app::migration {

Status open_v2_bus(ImportSink& v2, std::string_view kind, const std::string& v1_id, V2Bus& out) {
    out = V2Bus{};
    store::OpenOptions opts;
    opts.create_if_missing = true;
    if (const auto os = store::Store::open(v2.fs(), v2.root() + "/store", opts, out.store); !os.is_ok()) {
        return Status::IoError("import: " + std::string(kind) + ": the v2 store did not open: " + os.message());
    }
    store::Record rec;
    if (!out.store->get_into("bus.meta", "state", rec)) {
        out.meta.predecessors.push_back(bus::PredecessorServer{v1_id, out.meta.next_session_id});
        return Status::Ok();
    }
    out.had_meta = true;
    out.meta_version = rec.version;
    if (const auto ds = bus::decode_meta(std::string(rec.value.begin(), rec.value.end()), out.meta); !ds.ok) {
        return Status::IoError("import: " + std::string(kind) + ": the bus registry does not decode: " + ds.message);
    }
    return Status::Ok();
}

Status commit_v2_bus(V2Bus& b, std::string_view kind, const std::vector<V2Put>& puts, std::string& summed) {
    const std::string meta = bus::encode_meta(b.meta);
    const auto committed = b.store->transact([&](store::Transaction& tx) {
        for (const V2Put& p : puts) {
            if (auto s = tx.put(p.kind, p.key, store::Bytes(p.bytes.begin(), p.bytes.end()), p.schema); !s.is_ok()) {
                return s;
            }
        }
        const store::Bytes m(meta.begin(), meta.end());
        return b.had_meta ? tx.put_if_version("bus.meta", "state", m, b.meta_version) : tx.put("bus.meta", "state", m);
    });
    if (!committed.is_ok()) return Status::IoError("import: " + std::string(kind) + ": " + committed.message());
    for (const V2Put& p : puts) {
        summed += p.kind + "\n" + p.key + "\n" + std::to_string(p.bytes.size()) + "\n" + p.bytes;
    }
    summed += "bus.meta\nstate\n" + std::to_string(meta.size()) + "\n" + meta;
    return Status::Ok();
}

}  // namespace nexus::app::migration
