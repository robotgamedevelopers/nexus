#include "app/engine/window_layer.h"

#include "app/broker/json.h"
#include "app/engine/ui_layer_store.h"
#include "app/engine/window_host.h"

#include <cstdio>

namespace nexus::app::engine {

const std::string& WindowLayer::json(const starlark::StarlarkHost& game, const sync::WindowSync* sync) {
    const std::uint64_t version =
        sync != nullptr ? sync->record_version(ui_layer_store::kLayerKind, ui_layer_store::kLayerKey) : 0;
    const std::pair<std::uint64_t, std::uint64_t> now{game.live_generation(), version};
    if (seen_ == now) return json_;
    seen_ = now;
    std::string settings = window_layer_json(sync);
    std::string why;
    if (settings != "{}") {
        const auto said = game.call("scripts/views/window_settings.star", "check_layer", "[" + settings + "]");
        broker::JsonValue answer;
        bool ok = false;
        if (!said.ok) {
            why = said.error;
        } else if (broker::parse_json(said.result_json, answer, why) && answer.is_object()) {
            answer.get_bool("ok", ok);
            answer.get_string("error", why);
        }
        if (!ok) {
            std::fprintf(stderr, "nexus window: the settings layer is refused, the last good one stands: %s\n", why.c_str());
            return json_;
        }
    }
    json_ = std::move(settings);
    return json_;
}

}  // namespace nexus::app::engine
