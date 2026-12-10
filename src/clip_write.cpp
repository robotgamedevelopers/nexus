#include "clip_write.h"

#include "pr/compress_select.h"
#include "pr/image.h"
#include "pr/image_select.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace nexus {

namespace {

// The writes under way: a newer copy's generation, and whether the window is still there to write to.
std::mutex gLock;
std::uint64_t gGeneration = 0;
bool gStopped = false;

const PrImageCodecSet* clipCodecs() {
    static const PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    static const PrImageCodecSet* images = compress ? prImageCodecSetCreateDefault(compress) : nullptr;
    return images;
}

// The image decoded at its full size, as displayed (its orientation applied), straight-alpha sRGB Rgba8.
bool decodeFull(const std::string& bytes, std::vector<std::uint8_t>& pixels, PrUVec2& extent, std::string& why) {
    const PrImageCodecSet* codecs = clipCodecs();
    if (!codecs) { why = "no image codecs"; return false; }
    PrImageDecoder* decoder = prImageDecoderCreate(codecs);
    if (!decoder) { why = "no decoder"; return false; }
    PrImageSource source{};
    source.memory = PrByteView{reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()};
    PrImageLimits limits = prImageLimitsDefault();
    limits.inputBytes = std::max<std::uint64_t>(limits.inputBytes, kMaxImageBytes);
    limits.pixels = std::max<std::uint64_t>(limits.pixels, kMaxImagePixels);
    limits.outputBytes = std::max<std::uint64_t>(limits.outputBytes, kMaxImagePixels * 4);
    limits.workingBytes = std::max<std::uint64_t>(limits.workingBytes, kMaxImagePixels * 8);
    PrStatus status = prImageDecoderOpen(decoder, source, &limits);
    if (status == PrStatus_Ok) {
        const PrImageInfo* info = prImageDecoderInfo(decoder);
        const PrImageOrientation orientation = info->orientation;
        const bool swap = orientation >= PrImageOrientation_Transpose;
        extent = swap ? PrUVec2{info->extent.y, info->extent.x} : info->extent;
        pixels.assign(std::size_t(extent.x) * extent.y * 4, 0);
        status = prImageDecoderReadRgba8(decoder, 0, PrImageAlpha_Straight, orientation,
                                         PrPixels{pixels.data(), std::size_t(extent.x) * 4, extent});
    }
    prImageDecoderDestroy(decoder);
    if (status != PrStatus_Ok) {
        const auto name = prStatusName(status);
        why.assign(name.data, name.size);
        return false;
    }
    return extent.x != 0 && extent.y != 0;
}

// The content's forms for `clip`, its custom entries kept in `custom` (which must outlive the write).
PrAppDataContent contentOf(const ClipContent& clip, std::vector<std::string>& types, std::vector<PrAppDataCustom>& custom) {
    PrAppDataContent content{};
    content.forms = PrAppDataFormFlag_Text;
    content.text = PrStringView{clip.text.data(), clip.text.size()};
    if (!clip.html.empty()) {
        content.forms |= PrAppDataFormFlag_Html;
        content.html = PrStringView{clip.html.data(), clip.html.size()};
    }
    if (clip.image) {
        types = originalImageTypes(sniffImage(*clip.image), clipPlatform());
        for (const auto& type : types)
            custom.push_back(PrAppDataCustom{PrStringView{type.data(), type.size()},
                PrByteView{reinterpret_cast<const std::uint8_t*>(clip.image->data()), clip.image->size()}});
        if (!custom.empty()) {
            content.forms |= PrAppDataFormFlag_Custom;
            content.custom = custom.data();
            content.customCount = std::uint32_t(custom.size());
        }
    }
    return content;
}

} // namespace

ClipPlatform clipPlatform() {
#if defined(__ANDROID__)
    return ClipPlatform::Android;
#elif defined(_WIN32)
    return ClipPlatform::Windows;
#elif defined(__APPLE__) && TARGET_OS_IPHONE
    return ClipPlatform::Ios;
#elif defined(__APPLE__)
    return ClipPlatform::Mac;
#else
    return ClipPlatform::Linux;
#endif
}

bool writeClip(PrApp* app, const ClipContent& clip) {
    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> hold(gLock);
        if (gStopped) return false;
        generation = ++gGeneration;
        std::vector<std::string> types;
        std::vector<PrAppDataCustom> custom;
        const PrAppDataContent content = contentOf(clip, types, custom);
        if (prAppDataWrite(app, kPrAppDataSourceClipboard, &content) != PrStatus_Ok) return false;
    }
    if (!clip.image) return true;
    // The pixels at full size, decoded off the frame thread, for every target that reads an image as pixels (and the
    // platforms that write no original bytes): added to the same content and written again, unless another copy came.
    std::thread([app, clip, generation] {
        std::vector<std::uint8_t> pixels;
        PrUVec2 extent{};
        std::string why;
        if (!decodeFull(*clip.image, pixels, extent, why)) {
            std::fprintf(stderr, "nexus: Copy Image: the image did not decode (%s), so it is on the clipboard as its "
                "original bytes, HTML and words only\n", why.c_str());
            return;
        }
        std::lock_guard<std::mutex> hold(gLock);
        if (gStopped || generation != gGeneration) return;
        std::vector<std::string> types;
        std::vector<PrAppDataCustom> custom;
        PrAppDataContent content = contentOf(clip, types, custom);
        content.forms |= PrAppDataFormFlag_Image;
        content.image = PrPixelView{pixels.data(), std::size_t(extent.x) * 4, extent};
        if (prAppDataWrite(app, kPrAppDataSourceClipboard, &content) != PrStatus_Ok)
            std::fprintf(stderr, "nexus: Copy Image: the system refused the image's pixels; its original bytes, HTML "
                "and words stay on the clipboard\n");
    }).detach();
    return true;
}

void stopClipWrites() {
    std::lock_guard<std::mutex> hold(gLock);
    gStopped = true;
}

} // namespace nexus
