#include "clip_pixels.h"

#include "pr/compress_select.h"
#include "pr/image.h"
#include "pr/image_select.h"

#include <cstddef>
#include <cstdint>

namespace nexus::app::window_prax {

namespace {

constexpr std::uint64_t kMaxBytes = 10u * 1024u * 1024u;
constexpr std::uint32_t kMaxSide = 8192;
constexpr std::uint64_t kMaxPixels = 32ull * 1024 * 1024;

// Kept for as long as the process runs: a copy's decode may outlive the window.
const PrImageCodecSet* codecs() {
    static const PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    static const PrImageCodecSet* images = compress != nullptr ? prImageCodecSetCreateDefault(compress) : nullptr;
    return images;
}

}  // namespace

bool decode_for_clip(const std::string& bytes, engine::ClipPixels& out) {
    if (bytes.size() > kMaxBytes || codecs() == nullptr) return false;
    PrImageDecoder* decoder = prImageDecoderCreate(codecs());
    if (decoder == nullptr) return false;
    PrImageSource source{};
    source.memory = PrByteView{reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()};
    PrImageLimits limits = prImageLimitsDefault();
    limits.inputBytes = kMaxBytes;
    limits.pixels = kMaxPixels;
    limits.outputBytes = kMaxPixels * 4;
    limits.workingBytes = kMaxPixels * 8;
    PrStatus status = prImageDecoderOpen(decoder, source, &limits);
    if (status == PrStatus_Ok) {
        const PrImageInfo* info = prImageDecoderInfo(decoder);
        const PrImageOrientation orientation = info->orientation;
        const bool turned = orientation >= PrImageOrientation_Transpose;
        const PrUVec2 extent = turned ? PrUVec2{info->extent.y, info->extent.x} : info->extent;
        if (extent.x == 0 || extent.y == 0 || extent.x > kMaxSide || extent.y > kMaxSide ||
            std::uint64_t{extent.x} * extent.y > kMaxPixels) {
            prImageDecoderDestroy(decoder);
            return false;
        }
        out.width = extent.x;
        out.height = extent.y;
        out.rgba.assign(static_cast<std::size_t>(extent.x) * extent.y * 4u, 0);
        status = prImageDecoderReadRgba8(decoder, 0, PrImageAlpha_Straight, orientation,
                                         PrPixels{out.rgba.data(), static_cast<std::size_t>(extent.x) * 4u, extent});
    }
    prImageDecoderDestroy(decoder);
    return status == PrStatus_Ok;
}

}  // namespace nexus::app::window_prax
