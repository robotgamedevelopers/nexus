#pragma once

#include <memory>

#include "pr/task.h"

namespace nexus {

// Studio owns the cache. Only the frame asks it for pictures, and its pool runs their realizations.
// prTextureCacheSetDevice can then cancel queued work and drain running jobs before moving the cache.
// Studio also uses this pool for device creation. Keep it alive until the entire run has shut down.
using PicturePool = std::unique_ptr<PrTaskPool, decltype(&prTaskPoolDestroy)>;
inline PicturePool makePicturePool() {
    return PicturePool(prTaskPoolCreate(PrTaskPoolBackend_Default, 2), prTaskPoolDestroy);
}

} // namespace nexus
