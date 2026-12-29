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

// Wraps an argv in the wall the tool runs behind, with `dir` all it may write; sets the environment and descriptors it
// keeps, which the caller closes.
using ImageToolWall = std::function<core::platform::Status(const std::string& dir, std::vector<std::string>& argv, std::vector<std::string>& env,
                                                           std::vector<int>& preserve_fds)>;

struct ImageFitterConfig {
    std::string tool;      // find_image_tool's; "": only PNGs are made smaller
    std::string work_dir;  // where each run of the tool gets a folder of its own
    ImageToolWall wall;
    std::shared_ptr<WalledProcessBackend> backend;
};

// All of a prompt's pictures take two minutes at most; then those not done are refused.
inline constexpr std::uint64_t kImageFitMs = 120'000;
// And the prompt goes without them a little after, also when a read never comes back (a network folder that is gone).
inline constexpr std::uint64_t kImageJobMs = kImageFitMs + 10'000;

// The machine's tool first, walled: no network, no file but a copy of this one picture, in a folder of this run's own (v1
// hostScaler). A PNG it cannot take, or with no tool, is made smaller in this process.
drivers::ImageScaler host_image_scaler(const ImageFitterConfig& config, std::uint64_t deadline_steady_ms,
                                       const std::atomic<bool>& cancel_requested);
std::uint64_t image_fitter_steady_ms();

// Reads and fits a prompt's pictures on the coordinator's workers (DriverSessionManager::set_image_fitter). `now_ms`: the
// clock the coordinator's deadlines are checked by.
drivers::DriverSessionManager::ImageFitter make_image_fitter(std::weak_ptr<AsyncJobCoordinator> jobs,
                                                             ImageFitterConfig config, std::function<std::uint64_t()> now_ms);

// The engine's own, with the platform's wall and state directory. What a server that died left of its runs is removed.
ImageFitterConfig host_image_fitter_config(const PlatformWallEnforcer& wall, const std::string& state_dir);

} // namespace nexus::app::engine
