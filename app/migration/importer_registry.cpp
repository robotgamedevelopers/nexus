// The registry kind: where the fleet's registry is (importer.h make_registry_kind).
//
// v1.0.80 keeps it in <server>/nova-registry.json, {"dsn": ..., "passwordSecret": NAME}, at most 64 KiB, and uses the
// control node on its own machine when there is none (tools/capabilities/registry.go ReadRegistry). v2 reads the same
// form from <to>/nexus-config/nova-registry.json with the same default (app/broker/ssh_fleet.h
// read_fleet_registry_address), so the bytes are carried as they are: content v1 refuses at every use is refused by
// v2 in v1's words, and a file that is missing stays missing. One that v1 refuses for its owner or its mode (ReadOwned)
// refuses the import: the copy would be this login's own 0600 file, and pass. It names the password's secret and does not hold it.
#include "importer.h"

#include "v1_parsers.h"

#include <string>

namespace nexus::app::migration {

namespace {

constexpr std::string_view kKind = "registry";
constexpr const char* kV1Rel = "nova-registry.json";
constexpr const char* kV2Rel = "nexus-config/nova-registry.json";
constexpr std::size_t kMost = 64u * 1024u;  // v1 ReadRegistry's bound

class RegistryKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        text_.clear();  // a run may read v1 again (a v1 still running): each read starts over
        present_ = false;
        V1ReadBounds bounds;
        bounds.max_bytes = kMost;
        bounds.own_only = true;
        return v1.read_file(kV1Rel, text_, present_, V1Growth::Replaced, bounds);
    }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: SHA-256 over "<path in v2>\n<length>\n<bytes>" of the file as written (nothing written: of "").
        std::string summed;
        if (present_) {
            if (const Status st = v2.make_dirs("nexus-config"); !st.ok()) return st;
            if (const Status st = v2.write_file(kV2Rel, text_); !st.ok()) return st;
            summed = std::string(kV2Rel) + "\n" + std::to_string(text_.size()) + "\n" + text_;
        }
        tally_.count = present_ ? 1 : 0;
        tally_.sha256 = sha256_hex_str(summed);
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }

private:
    std::string text_;
    bool present_ = false;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_registry_kind() { return std::make_unique<RegistryKind>(); }

}  // namespace nexus::app::migration
