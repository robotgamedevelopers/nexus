#pragma once

#include "app/drivers/image_fit.h"
#include "app/drivers/sessions.h"
#include "app/engine/async_jobs.h"
#include "app/engine/walled_runner.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>

namespace nexus::app::engine {

class PlatformWallEnforcer;

// The connection the picture jobs are submitted on: the engine's own, no client's.
inline constexpr std::uint64_t kImageFitConnection = ~std::uint64_t{0} - 1;

// The machine's own image tool: sips on macOS, else ImageMagick's magick or convert where the system keeps its
// programs (v1 image_fit.py system_scaler, which looked along PATH); "" when it has none.
std::string find_image_tool(const std::function<bool(const std::string&)>& is_program);
// Its arguments to make `in` a file `out` of kind `to`, the longer side `side` (v1's own).
std::vector<std::string> image_tool_argv(const std::string& tool, const std::string& in, const std::string& out,
                                         std::uint32_t side, const std::string& to);

// Wraps an argv in the wall the tool runs behind; sets the environment and descriptors it keeps.
using ImageToolWall = std::function<core::platform::Status(std::vector<std::string>& argv, std::vector<std::string>& env,
                                                           std::vector<int>& preserve_fds)>;

// A PNG is made smaller in this process; what that cannot do (another kind, a JPEG out of it) the machine's tool does,
// walled: no network, no file but the picture's copy in `work_dir`, a folder of nexus's own. Two minutes a run at most.
drivers::ImageScaler host_image_scaler(std::string tool, std::string work_dir, ImageToolWall wall,
                                       std::shared_ptr<WalledProcessBackend> backend,
                                       const std::atomic<bool>& cancel_requested);

struct ImageFitterConfig {
    std::string tool;      // find_image_tool's; "": only PNGs are made smaller
    std::string work_dir;  // the wall's work directory for the tool
    ImageToolWall wall;
    std::shared_ptr<WalledProcessBackend> backend;
};

// Reads and fits a prompt's pictures on the coordinator's workers (DriverSessionManager::set_image_fitter).
drivers::DriverSessionManager::ImageFitter make_image_fitter(std::weak_ptr<AsyncJobCoordinator> jobs,
                                                             ImageFitterConfig config);

// The engine's own, with the platform's wall and state directory.
ImageFitterConfig host_image_fitter_config(const PlatformWallEnforcer& wall, const std::string& state_dir);

} // namespace nexus::app::engine
