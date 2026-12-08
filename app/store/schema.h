#pragma once

#include "codec.h"
#include "status.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace nexus::app::store {

// Per-record/kind version metadata enforcing Nexus 2's additive-only compatibility rule
// (docs/design/nexus-2.md, Open Question 3):
//   - `major`: breaking layout generation (>= 1).
//   - `minor`: additive extensions appended within `major`.
//   - `min_reader_major`: oldest reader `major` that can safely read this record (1 <= min_reader_major <= major).
struct SchemaVersion {
    std::uint16_t major = 1;
    std::uint16_t minor = 0;
    std::uint16_t min_reader_major = 1;

    bool operator==(const SchemaVersion& o) const {
        return major == o.major && minor == o.minor && min_reader_major == o.min_reader_major;
    }
    bool operator!=(const SchemaVersion& o) const { return !(*this == o); }
};

// Build schema manifest declared at Store::open and stored in snapshots for upgrade/rollback checks.
struct SchemaManifest {
    std::uint16_t store_major = 1;
    std::uint16_t min_reader_major = 1;
    // Additive-only write floor: while rolling back to `rollback_major` must remain safe, normal writes
    // must keep `min_reader_major <= rollback_major`.
    std::uint16_t rollback_major = 1;
    bool strict_kinds = false;
    bool enforce_additive_writes = true;
    std::map<std::string, SchemaVersion> kinds;

    std::uint16_t max_reader_major_for(const std::string& kind) const;

    // Checks whether this build can open a store declaring `disk_store_min_reader` and `disk_kinds`.
    Status check_readable(std::uint16_t disk_store_min_reader,
                          const std::map<std::string, SchemaVersion>& disk_kinds) const;

    // Checks whether writing `v` to `kind` honours `major >= min_reader_major >= 1` and additive-only rules.
    Status check_writable(const std::string& kind, const SchemaVersion& v,
                          const SchemaVersion* current_on_disk) const;

    // Rollback gate for Core Layer 7: refuses switching to `newer` if `rollback_target` cannot read it.
    static Status rollback_compatible(const SchemaManifest& newer, const SchemaManifest& rollback_target);
};

// Length-framed additive record encoding:
//   [u16 major][u16 minor][u16 min_reader_major][u32 field_count][field_0_bytes, ...]
// Older readers extract known fields `0..k-1`, treat later additive fields as absent/defaults, and
// safely ignore trailing unknown fields.
class AdditiveRecordBuilder {
public:
    explicit AdditiveRecordBuilder(SchemaVersion version = {});

    AdditiveRecordBuilder& add_str(const std::string& v);
    AdditiveRecordBuilder& add_u64(std::uint64_t v);
    AdditiveRecordBuilder& add_bytes(ByteSpan v);

    Bytes finish() const;

private:
    SchemaVersion version_;
    std::vector<Bytes> fields_;
};

class AdditiveRecordView {
public:
    static Status parse(ByteSpan data, SchemaVersion& out_version, AdditiveRecordView& out_view);

    std::size_t field_count() const { return fields_.size(); }
    std::optional<std::string> str(std::size_t index) const;
    std::optional<std::uint64_t> u64(std::size_t index) const;
    std::optional<Bytes> bytes(std::size_t index) const;

private:
    std::vector<Bytes> fields_;
};

} // namespace nexus::app::store
