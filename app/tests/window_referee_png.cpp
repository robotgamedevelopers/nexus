#include "window_referee_png.h"

#include "pr/compress_select.h"
#include "pr/image.h"
#include "pr/image_select.h"

#include <filesystem>
#include <fstream>

namespace nexus::app::test {

namespace {

PrImageCodecSet* codecs() {
    static PrImageCodecSet* const set = prImageCodecSetCreateDefault(prCompressCodecSetCreateDefault());
    return set;
}

}  // namespace

bool read_png(const std::string& bytes, Picture& out) {
    PrImageDecoder* decoder = prImageDecoderCreate(codecs());
    PrImageSource source{};
    source.memory = PrByteView{reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()};
    bool good = prImageDecoderOpen(decoder, source, nullptr) == PrStatus_Ok;
    if (good) {
        const PrUVec2 extent = prImageDecoderInfo(decoder)->extent;
        out.w = extent.x;
        out.h = extent.y;
        out.rgba.assign(static_cast<std::size_t>(out.w) * out.h * 4u, 0);
        good = prImageDecoderReadRgba8(decoder, 0, PrImageAlpha_Straight, PrImageOrientation_Identity,
                                       PrPixels{out.rgba.data(), static_cast<std::size_t>(out.w) * 4u, extent}) == PrStatus_Ok;
    }
    prImageDecoderDestroy(decoder);
    return good;
}

bool write_png(const Picture& p, const std::string& path) {
    const PrPixelView view{p.rgba.data(), static_cast<std::size_t>(p.w) * 4u, PrUVec2{p.w, p.h}};
    std::size_t size = 0;
    (void)prImageCodecSetEncode(codecs(), {"image/png", 9}, view, nullptr, 0, &size);
    std::vector<std::uint8_t> png(size);
    if (prImageCodecSetEncode(codecs(), {"image/png", 9}, view, png.data(), png.size(), &size) != PrStatus_Ok) return false;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path());
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(size));
    return out.good();
}

}  // namespace nexus::app::test
