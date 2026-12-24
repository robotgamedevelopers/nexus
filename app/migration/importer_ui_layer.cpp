// The settings layer kind (row 5.3): how the person changed his window by talking with an AI (nexus_ui), from v1's window
// directory (V1Source::client()): ui-layer.json and ui-layer-history.jsonl (v1.0.80 policy/native/src/ui_layer.rs).
//
// What maps to what (app/engine/ui_layer_store.h, whose load() reads it): the document as it is, one record; each line of
// the log as it is, one record each, numbered from 0, so that an undo in v2 takes back the last change made in v1. What v1
// itself would refuse to read is not carried and is a notice: the window then has the shipped look, as in v1. Which of its
// settings v2's window takes is decided by v2's own rules (scripts/views/theme.star) when it reads the layer.
#include "importer.h"
#include "importer_v1_state.h"
#include "importer_v2_bus.h"
#include "v1_json.h"

#include "../store/schema.h"

#include "v1_parsers.h"

namespace nexus::app::migration {

namespace {

constexpr std::string_view kKind = "ui_layer";

class UiLayerKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        puts_.clear();
        notices_.clear();
        count_ = 0;
        V1Source* client = v1.client();
        if (client == nullptr) {
            notices_.push_back("v1's window directory was not given (--client), so the person's changes to his window are not "
                               "carried");
            return Status::Ok();
        }
        std::string layer, log;
        bool has_layer = false, has_log = false;
        if (const Status st = client->read_file("ui-layer.json", layer, has_layer); !st.ok()) return st;
        if (const Status st = client->read_file("ui-layer-history.jsonl", log, has_log); !st.ok()) return st;
        if (const std::string why = unreadable(layer, has_layer); !why.empty()) {
            notices_.push_back("v1's ui-layer.json is not carried, as v1 does not read it either: " + why);
            return Status::Ok();
        }
        std::vector<std::string> lines;
        V1ClientHomeState parsed;
        if (const Status st = parse_v1_ui_layer({}, log, parsed); !st.ok()) {
            notices_.push_back("v1's log of changes to the window is not carried, as it does not read: " + st.message);
        } else {
            for (std::size_t at = 0; at < log.size();) {
                const std::size_t nl = log.find('\n', at);
                if (nl == std::string::npos) break;  // a line v1 has not finished
                if (nl != at) lines.push_back(log.substr(at, nl - at));
                at = nl + 1;
            }
        }
        for (std::size_t i = 0; i < lines.size(); ++i) {
            store::AdditiveRecordBuilder rec;
            rec.add_str(lines[i]);
            put("client.ui_history", std::to_string(i), rec);
        }
        if (has_layer) {
            store::AdditiveRecordBuilder rec;
            rec.add_str(layer).add_u64(members_);
            put("client.ui_layer", "overrides", rec);
        }
        count_ = puts_.size();
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: as put_v2_records. Count: the changes in the log, and the layer.
        std::string summed;
        if (const Status st = put_v2_records(v2, kKind, puts_, summed); !st.ok()) return st;
        tally_ = KindTally{count_, sha256_hex_str(summed)};
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }

private:
    // v1's read_layer: version 1, settings an object, no dashboards in it. Why not, or empty.
    std::string unreadable(const std::string& text, bool exists) {
        members_ = 0;
        if (!exists) return {};
        JsonValue doc;
        if (const Status st = parse_json(text, doc); !st.ok()) return st.message;
        const JsonValue* version = doc.find("version");
        if (!doc.is_object() || version == nullptr || !version->is_int() || version->i != 1) return "it is not version 1";
        const JsonValue* settings = doc.find("settings");
        if (settings != nullptr && !settings->is_object()) return "its settings are not an object";
        if (settings != nullptr && settings->find("dashboards") != nullptr) return "it holds dashboards";
        members_ = doc.obj.size();
        return {};
    }

    void put(const char* kind, std::string key, store::AdditiveRecordBuilder& rec) {
        const store::Bytes b = rec.finish();
        puts_.push_back(V2Put{kind, std::move(key), std::string(b.begin(), b.end()), {}});
    }

    std::vector<V2Put> puts_;
    std::vector<std::string> notices_;
    std::size_t members_ = 0;
    std::size_t count_ = 0;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_ui_layer_kind() { return std::make_unique<UiLayerKind>(); }

}  // namespace nexus::app::migration
