#include "app/engine/window_layer.h"

#include "app/broker/json.h"
#include "app/broker/ui_tool.h"
#include "app/engine/ui_layer_store.h"

#include <cstdio>

namespace nexus::app::engine {

const std::string& WindowLayer::json(const starlark::StarlarkHost& game, const sync::WindowSync* sync) {
    const std::uint64_t version =
        sync != nullptr ? sync->record_version(ui_layer_store::kLayerKind, ui_layer_store::kLayerKey) : 0;
    const std::pair<std::uint64_t, std::uint64_t> now{game.live_generation(), version};
    if (seen_ == now) return json_;
    seen_ = now;
    const auto record = sync != nullptr ? sync->get(ui_layer_store::kLayerKind, ui_layer_store::kLayerKey) : std::nullopt;
    if (!record) {
        json_ = "{}";
        return json_;
    }
    // Read as nexus_ui reads it (broker::decode_ui_layer): a record that is damaged, of another version, or that brings a
    // dashboard's script, is no layer.
    broker::JsonValue settings;
    std::string why = "the saved customization record is malformed";
    const auto document = ui_layer_store::record_text(*record);
    bool ok = document && broker::decode_ui_layer(*document, true, settings, why);
    if (ok) {
        const auto said =
            game.call("scripts/views/window_settings.star", "check_layer", "[" + broker::ui_json(settings) + "]");
        broker::JsonValue answer;
        ok = false;
        const broker::JsonValue* taken = nullptr;
        if (!said.ok) {
            why = said.error;
        } else if (broker::parse_json(said.result_json, answer, why) && answer.is_object()) {
            answer.get_bool("ok", ok);
            answer.get_string("error", why);
            taken = answer.find("layer");
        }
        ok = ok && taken != nullptr && taken->is_object();
        if (ok) {
            json_ = broker::ui_json(*taken);
            // What v1.0.80 took and went on without: the rest of the person's settings stand.
            if (const auto* aside = answer.find("aside")) {
                for (const auto& each : aside->array_val) {
                    std::fprintf(stderr, "nexus window: put aside from the settings layer: %s\n", each.string_val.c_str());
                }
            }
        }
    }
    if (!ok) std::fprintf(stderr, "nexus window: the settings layer is refused, the last good one stands: %s\n", why.c_str());
    return json_;
}

}  // namespace nexus::app::engine
