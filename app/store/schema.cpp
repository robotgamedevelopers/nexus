#include "schema.h"

namespace nexus::app::store {

namespace {

Status validate_version_shape(const std::string& label, const SchemaVersion& v) {
    if (v.major == 0 || v.min_reader_major == 0) {
        return Status::refused("schema for " + label + " must declare major >= 1 and min_reader_major >= 1");
    }
    if (v.min_reader_major > v.major) {
        return Status::refused("schema for " + label + " declares min_reader_major " +
                               std::to_string(v.min_reader_major) + " > major " + std::to_string(v.major));
    }
    return Status::ok();
}

} // namespace

std::uint16_t SchemaManifest::max_reader_major_for(const std::string& kind) const {
    auto it = kinds.find(kind);
    if (it != kinds.end()) {
        return it->second.major;
    }
    return strict_kinds ? 0 : store_major;
}

Status SchemaManifest::check_readable(std::uint16_t disk_store_min_reader,
                                      const std::map<std::string, SchemaVersion>& disk_kinds) const {
    if (disk_store_min_reader > store_major) {
        return Status::refused("store format requires reader major " + std::to_string(disk_store_min_reader) +
                               ", but this build only supports up to major " + std::to_string(store_major) +
                               "; upgrade nexus before opening this store");
    }
    for (const auto& [kind, v] : disk_kinds) {
        Status shape = validate_version_shape(kind, v);
        if (!shape.is_ok()) {
            return Status::failed("on-disk " + shape.message());
        }
        const std::uint16_t supported = max_reader_major_for(kind);
        if (supported == 0) {
            return Status::refused("record kind '" + kind + "' is not registered in strict manifest");
        }
        if (v.min_reader_major > supported) {
            return Status::refused("record kind '" + kind + "' requires reader major " +
                                   std::to_string(v.min_reader_major) + ", but this build supports major " +
                                   std::to_string(supported) + "; upgrade nexus before opening this store");
        }
    }
    return Status::ok();
}

Status SchemaManifest::check_writable(const std::string& kind, const SchemaVersion& v,
                                      const SchemaVersion* current_on_disk) const {
    Status shape = validate_version_shape(kind, v);
    if (!shape.is_ok()) {
        return shape;
    }
    const std::uint16_t max_major = max_reader_major_for(kind);
    if (max_major == 0) {
        return Status::refused("cannot write unregistered kind '" + kind + "' under strict schema manifest");
    }
    if (v.major > max_major) {
        return Status::refused("write to '" + kind + "' declares major " + std::to_string(v.major) +
                               " beyond build's declared major " + std::to_string(max_major));
    }
    if (enforce_additive_writes && rollback_major > 0 && v.min_reader_major > rollback_major) {
        return Status::refused("additive-only guard refused write to '" + kind + "': min_reader_major " +
                               std::to_string(v.min_reader_major) + " exceeds rollback target major " +
                               std::to_string(rollback_major));
    }
    if (enforce_additive_writes && current_on_disk != nullptr && v.min_reader_major > current_on_disk->major) {
        return Status::refused("additive-only guard refused breaking write to '" + kind + "': min_reader_major " +
                               std::to_string(v.min_reader_major) + " > existing kind major " +
                               std::to_string(current_on_disk->major));
    }
    return Status::ok();
}

Status SchemaManifest::rollback_compatible(const SchemaManifest& newer, const SchemaManifest& rollback_target) {
    if (newer.min_reader_major > rollback_target.store_major) {
        return Status::refused("rollback target store major " + std::to_string(rollback_target.store_major) +
                               " cannot read newer build's min_reader_major " +
                               std::to_string(newer.min_reader_major));
    }
    for (const auto& [kind, v] : newer.kinds) {
        Status shape = validate_version_shape(kind, v);
        if (!shape.is_ok()) {
            return shape;
        }
        const std::uint16_t target_max = rollback_target.max_reader_major_for(kind);
        if (target_max == 0) {
            return Status::refused("rollback target does not recognize strict kind '" + kind + "'");
        }
        if (v.min_reader_major > target_max) {
            return Status::refused("rollback target major " + std::to_string(target_max) + " for kind '" + kind +
                                   "' cannot read newer build's min_reader_major " +
                                   std::to_string(v.min_reader_major));
        }
    }
    return Status::ok();
}

AdditiveRecordBuilder::AdditiveRecordBuilder(SchemaVersion version) : version_(version) {}

AdditiveRecordBuilder& AdditiveRecordBuilder::add_str(const std::string& v) {
    fields_.emplace_back(reinterpret_cast<const std::uint8_t*>(v.data()),
                         reinterpret_cast<const std::uint8_t*>(v.data()) + v.size());
    return *this;
}

AdditiveRecordBuilder& AdditiveRecordBuilder::add_u64(std::uint64_t v) {
    Bytes buf(8);
    put_u64(buf.data(), v);
    fields_.push_back(std::move(buf));
    return *this;
}

AdditiveRecordBuilder& AdditiveRecordBuilder::add_bytes(ByteSpan v) {
    fields_.emplace_back(v.begin(), v.end());
    return *this;
}

Bytes AdditiveRecordBuilder::finish() const {
    Writer w;
    w.u16(version_.major);
    w.u16(version_.minor);
    w.u16(version_.min_reader_major);
    w.u32(static_cast<std::uint32_t>(fields_.size()));
    for (const auto& f : fields_) {
        w.bytes(f);
    }
    return w.take();
}

Status AdditiveRecordView::parse(ByteSpan data, SchemaVersion& out_version,
                                 AdditiveRecordView& out_view) {
    out_view = AdditiveRecordView{};
    Reader r(data);
    out_version.major = r.u16();
    out_version.minor = r.u16();
    out_version.min_reader_major = r.u16();
    const std::uint32_t count = r.u32();
    if (!r.ok()) {
        return Status::failed("additive record frame header is truncated");
    }
    if (count > 65536u) {
        return Status::failed("additive record field count is out of bounds");
    }
    out_view.fields_.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        out_view.fields_.push_back(r.bytes());
        if (!r.ok()) {
            return Status::failed("additive record field " + std::to_string(i) + " is truncated");
        }
    }
    if (!r.done()) {
        return Status::failed("additive record has trailing unframed bytes");
    }
    return Status::ok();
}

std::optional<std::string> AdditiveRecordView::str(std::size_t index) const {
    if (index >= fields_.size()) {
        return std::nullopt;
    }
    const auto& f = fields_[index];
    return std::string(reinterpret_cast<const char*>(f.data()), f.size());
}

std::optional<std::uint64_t> AdditiveRecordView::u64(std::size_t index) const {
    if (index >= fields_.size() || fields_[index].size() != 8) {
        return std::nullopt;
    }
    return get_u64(fields_[index].data());
}

std::optional<Bytes> AdditiveRecordView::bytes(std::size_t index) const {
    if (index >= fields_.size()) {
        return std::nullopt;
    }
    return fields_[index];
}

} // namespace nexus::app::store
