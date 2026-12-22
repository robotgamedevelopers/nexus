#include "app/engine/packaged_scripts.h"

namespace nexus::app::engine::packaged_scripts {

std::vector<starlark::ModuleSource> modules() {
    std::vector<starlark::ModuleSource> out;
    out.reserve(kModuleCount);
    for (std::size_t i = 0; i < kModuleCount; ++i) {
        out.push_back(starlark::ModuleSource{
            kModules[i].name, std::string(reinterpret_cast<const char*>(kModules[i].bytes), kModules[i].size)});
    }
    return out;
}

}  // namespace nexus::app::engine::packaged_scripts
