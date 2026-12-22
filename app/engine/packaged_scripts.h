// The release's own scripts tree, built into the server (app/engine/cmake/embed_scripts.cmake): the floor the server
// starts on when the tree on disk is refused and no usable last good bundle is kept (roadmap 3.4). The load order is
// disk, then kept, then packaged (app/engine/last_good_bundle.h). CI compiles and self-checks it on every pull request
// (app_engine_packaged_scripts_test), so a release cannot ship a floor that does not start.
#pragma once

#include "app/starlark/starlark.h"

#include <cstddef>
#include <vector>

namespace nexus::app::engine::packaged_scripts {

struct Module {
    const char* name;
    const unsigned char* bytes;
    std::size_t size;
};

extern const Module kModules[];
extern const std::size_t kModuleCount;

// The modules, as StarlarkHost::load_game_tree names them.
[[nodiscard]] std::vector<starlark::ModuleSource> modules();

}  // namespace nexus::app::engine::packaged_scripts
