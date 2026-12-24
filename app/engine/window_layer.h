// The settings layer the window is drawn, keyed and heard with: the person's (`nexus_ui`), once the game says the window
// can take it (scripts/views/window_settings.star check_layer), else the last it could take, and the shipped settings before
// there was one. A layer is taken whole or not at all, as v1.0.80 took one (src/window_app.cpp WindowApplication::update),
// so the picture, the keys and the sounds never stand on different ones.
//
// The game is asked once for each version of the layer and of the scripts.
#pragma once

#include "app/starlark/starlark.h"
#include "app/sync/sync.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace nexus::app::engine {

class WindowLayer {
public:
    // The layer's settings, as JSON. The text stays until the next call.
    const std::string& json(const starlark::StarlarkHost& game, const sync::WindowSync* sync);

private:
    std::optional<std::pair<std::uint64_t, std::uint64_t>> seen_;   // the scripts' version, then the layer's
    std::string json_ = "{}";
};

}  // namespace nexus::app::engine
