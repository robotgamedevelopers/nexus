#pragma once

#include "status.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace nexus::app::drivers {

// The pictures the person pasted into a prompt, for every harness (v1.0.80 drivers/rpc/nexus_rpc/image_fit.py and
// backends.py pasted_images, drivers/claude/src/images.ts): each `incoming/<24 hex>/<name>` the prompt names, read from
// inside the working directory alone, that is a PNG, JPEG, GIF or WebP by its own bytes. A large one is never refused
// for its size: it is scaled down in memory until every limit takes it, the file left as it is, and the AI is told.
// Reading and scaling take time, so the engine has them done off its loop (DriverSessionManager::set_image_fitter).

inline constexpr std::size_t kImageBytes = (5u * 1024u * 1024u * 3u) / 4u;  // 5 MB of base64
inline constexpr std::uint32_t kImageFitSide = 2000;
inline constexpr std::size_t kImageCount = 20;
inline constexpr std::size_t kPromptImageBytes = 16u * 1024u * 1024u;       // a prompt's pictures together
inline constexpr std::size_t kPasteBytes = 32u * 1024u * 1024u;
inline constexpr std::uint64_t kScalePixels = 16384ull * 16384ull;

using ImageBytes = std::vector<std::uint8_t>;

// Asked now and then by whatever takes time: true, and it gives up. Empty: never.
using StopFn = std::function<bool()>;

struct PromptImage {
    std::string relative;
    std::string kind;  // "image/png", "image/jpeg", "image/gif" or "image/webp"
    ImageBytes bytes;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

struct PromptImages {
    std::vector<PromptImage> images;   // to give, in the prompt's order
    std::vector<std::string> refused;  // why each other pasted picture is not given
    std::vector<std::string> scaled;   // what the AI is told of each given smaller
};

// Whether the prompt names a file in an incoming folder at all; it reads nothing.
bool names_incoming(std::string_view prompt);
// The pictures the prompt names, each with its kind and size and none of its bytes, and those that cannot be read as
// one (at most kPasteBytes each).
PromptImages read_prompt_images(std::string_view prompt, std::string_view cwd, const StopFn& stop = {});
// Reads one picture's bytes, and its kind and size anew; false when it is not one any more.
using ImageLoader = std::function<bool(PromptImage& image)>;
ImageLoader image_loader(std::string cwd);

// Makes a picture smaller: its longer side `side` pixels, encoded as `to` (a JPEG at quality 85). Empty: it cannot.
using ImageScaler =
    std::function<ImageBytes(const ImageBytes& bytes, const std::string& kind, std::uint32_t side, const std::string& to)>;
// PNG to PNG in this process, on any machine (png_scale.h).
ImageScaler png_scaler(StopFn stop = {});

// The picture within kImageFitSide a side and `budget` bytes, or why it cannot be.
std::variant<PromptImage, std::string> fit_image(const PromptImage& image, std::size_t budget, const ImageScaler& scaler,
                                                 const StopFn& stop = {});
// Every picture loaded, fitted to its share of kPromptImageBytes and let go, one after another. With no scaler, one past
// a limit is refused.
PromptImages fit_prompt_images(PromptImages read, const ImageLoader& load, const ImageScaler& scaler, const StopFn& stop = {});

// The prompt as the AI reads it: as typed, then a line for each picture given smaller and each not given. `open_it`: how
// this harness's AI can look at one it was not given.
std::string prompt_with_image_notes(std::string_view prompt, const PromptImages& images, std::string_view open_it);

bool image_kind_and_extent(const ImageBytes& bytes, std::string& kind, std::uint32_t& width, std::uint32_t& height,
                           bool& known_kind);

} // namespace nexus::app::drivers
