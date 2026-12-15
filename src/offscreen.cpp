#include "offscreen.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "pr/compress_select.h"
#include "pr/draw_glyph.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/file.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/image.h"
#include "pr/image_select.h"
#include "pr/layout_scene.h"
#include "pr/svg_glyph.h"
#include "pr/text.h"
#if defined(NEXUS_PRAX_UPSTREAM) && NEXUS_PRAX_UPSTREAM
#include "pr/text_select.h"
#endif
#include "pr/texture_cache.h"

#include "ui_compositor.h"

namespace nexus {

namespace {

struct Build {
    View* view;
    PrKit* kit;
};

void buildOffscreen(void* context, PrUi*, const PrUiRound*) {
    Build& b = *static_cast<Build*>(context);
    buildWindow(*b.view, b.kit, kPrLayoutNodeNone);
}

} // namespace

bool writePng(std::vector<uint8_t>& bytes, PrUVec2 size, const char* path) {
    // The render is premultiplied; the encoder takes straight alpha.
    for (size_t i = 0; i < bytes.size(); i += 4) {
        uint8_t alpha = bytes[i + 3];
        if (alpha != 0 && alpha != 255) {
            for (int c = 0; c < 3; ++c)
                bytes[i + c] = uint8_t(std::min(255, bytes[i + c] * 255 / alpha));
        }
    }
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* codec = compress != nullptr ? prImageCodecSetCreateDefault(compress) : nullptr;
    if (codec == nullptr) {
        std::fprintf(stderr, "nexus: no image codec in this build\n");
        prCompressCodecSetDestroy(compress);
        return false;
    }
    PrPixelView view{bytes.data(), size_t(size.x) * 4, size};
    size_t encoded = 0;
    prImageCodecSetEncode(codec, {"image/png", 9}, view, nullptr, 0, &encoded);
    std::vector<uint8_t> png(encoded);
    PrStatus status = prImageCodecSetEncode(codec, {"image/png", 9}, view, png.data(), png.size(), &encoded);
    prImageCodecSetDestroy(codec);
    prCompressCodecSetDestroy(compress);
    if (status != PrStatus_Ok) {
        std::fprintf(stderr, "nexus: encoding the PNG failed (status %d)\n", int(status));
        return false;
    }
    if (!prFileWrite(PrStringView{path, std::strlen(path)}, PrByteView{png.data(), png.size()})) {
        std::fprintf(stderr, "nexus: could not write %s\n", path);
        return false;
    }
    std::printf("nexus: wrote %s (%zu bytes)\n", path, png.size());
    return true;
}

OffscreenFrame::OffscreenFrame(View& view, PrFontSet* fonts, PrVec2 extent, float ratio, bool seeThrough)
    : view_(view), fonts_(fonts), extent_(extent), ratio_(ratio) {
    shaper_ = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc treeDesc{.shaper = shaper_, .targetPixelRatio = ratio};
    tree_ = prLayoutTreeCreate(&treeDesc);
    device_ = prGpuDeviceCreate(PrGpuBackend_Memory, nullptr);
    if (device_ != nullptr) {
        compress_ = prCompressCodecSetCreateDefault();
        images_ = compress_ != nullptr ? prImageCodecSetCreateDefault(compress_) : nullptr;
        const PrTextureCacheDesc cache = prTextureCacheDescDefault(device_);
        textures_ = prTextureCacheCreate(&cache);
        glyphs_ = images_ != nullptr ? prSvgGlyphDecoderCreate(images_, compress_, textures_) : nullptr;
        prLayoutTreeSetTextures(tree_, textures_);
    }
    // The window paints its fill once over the transparent canvas, as in the live overlay; at the text scale the view
    // asks for, as the live window's first frame takes it (view.h beginWindowFrame).
    // The prompt and the column take the share of the width the view asks for, and the replies and the person's
    // messages the column's whole width on phones and tablets, as beginWindowFrame gives them.
    if (view_.look != nullptr) {
        view_.look->textSteps = view_.askedTextSteps;
        view_.look->prompt.width = promptWidthFor(view_, extent_.x);
        if (view_.fullWidthMessages()) view_.look->transcriptStyle.replyWidth = 100;
        if (view_.fullWidthMessages()) view_.look->ui.person_bubble_max_percent = 100;
    }
    // The window's configured theme (its message_card, transcript, tabs, prompt, metrics, colours and fonts), as the live
    // window's kit has it: the window pushes its theme into a kit only when its settings change (beginWindowFrame), and
    // nothing changes between a test's frames and its shot, so a kit made with the defaults would keep them (a card's
    // text in black, not message_card.ink). Without a look, the defaults.
    PrKitTheme theme = view_.look != nullptr ?
        windowTheme(fonts, seeThrough, view_.askedTextSteps, view_.look->overlayOpacity, view_.look->messageCard,
                    view_.look->transcriptStyle, view_.look->tabs, view_.look->prompt, view_.look->ui,
                    view_.look->colors, view_.look->fonts) :
        windowTheme(fonts, seeThrough, view_.askedTextSteps);
    // The compositor's clock is the frames' made-up time (frame, frameAt), so what it animates (a scrollbar's fade)
    // is a function of that time, as the tree is.
    ui_ = createUi(tree_, [](void* self) { return static_cast<OffscreenFrame*>(self)->view_.time * 1000; }, this);
    kit_ = prKitCreate(ui_, &theme);
    display_ = prAppDisplayDefault();
    display_.pixelRatio = ratio;
    view_.extent = extent;
}

OffscreenFrame::~OffscreenFrame() {
    prKitDestroy(kit_);
    destroyUi(ui_);
    prLayoutTreeDestroy(tree_);
    prDrawGlyphDecoderDestroy(glyphs_);
    prTextureCacheDestroy(textures_);
    prImageCodecSetDestroy(images_);
    prCompressCodecSetDestroy(compress_);
    prGpuDeviceDestroy(device_);
    prTextShaperDestroy(shaper_);
}

void OffscreenFrame::frame(const std::function<void(double, const PrAppDisplay&)>& before,
        const std::function<void()>& after) {
    const double time = 1000.0 + frames_++ / 60.0;
    view_.time = time;
    if (before) before(time, display_);
    PrUiFrameDesc desc{.time = time, .delta = 1 / 60.0, .extent = extent_,
        .display = display_, .preferences = {}};
    praxUiSetMaxRounds(ui_, desc, 4);
    // The look the server's policy asks for (message_card, ui_colors, the prompt's and the transcript's styles), taken
    // as the live window takes it each frame (FrameHost::frame): a shot that skipped it drew the defaults, a white
    // card on the dark window (Glenn, 2026-12-03: "Uh, the background should not be white man.").
    if (view_.look != nullptr) beginWindowFrame(view_, kit_, fonts_);
    Build b{&view_, kit_};
    prUiFrame(ui_, &desc, buildOffscreen, &b);
    if (after) after();
}

bool OffscreenFrame::write(const char* path, bool stripes) {
    std::vector<uint8_t> bytes;
    return pixels(bytes, stripes) && writePng(bytes, {uint32_t(extent_.x * ratio_), uint32_t(extent_.y * ratio_)}, path);
}

bool OffscreenFrame::pixels(std::vector<uint8_t>& bytes, bool stripes) {
    return render(bytes, stripes, PrPixelFormat_Rgba8, 4);
}

bool OffscreenFrame::pixelsHdr(std::vector<uint8_t>& bytes, bool stripes) {
    return render(bytes, stripes, PrPixelFormat_RgbaF16, 8);
}

void OffscreenFrame::frameAt(double time, double delta) {
    view_.time = time;
    if (view_.look != nullptr) beginWindowFrame(view_, kit_, fonts_);
    PrUiFrameDesc desc{.time = time, .delta = delta, .extent = extent_,
        .display = display_, .preferences = {}};
    praxUiSetMaxRounds(ui_, desc, 4);
    Build b{&view_, kit_};
    prUiFrame(ui_, &desc, buildOffscreen, &b);
}

bool OffscreenFrame::render(std::vector<uint8_t>& bytes, bool stripes, PrPixelFormat format, size_t pixelBytes) {
    PrDrawList* list = prDrawListCreate();
    prDrawListPushTransformAffine2(list, prAffine2Scale(PrVec2{ratio_, ratio_}));
    if (stripes) {
        // Stripes of four colours, 160 px wide, in place of the screen behind the overlay.
        const PrColor colours[] = {{0.93f, 0.45f, 0.18f, 1}, {0.16f, 0.62f, 0.56f, 1}, {0.86f, 0.86f, 0.82f, 1},
            {0.55f, 0.35f, 0.85f, 1}};
        for (int i = 0; float(i) * 160 < extent_.x; ++i) {
            PrDrawPaint paint{};
            paint.color = prColor16FromColor(colours[i % 4]);
            prDrawListRect(list, PrRect{float(i) * 160, 0, float(i + 1) * 160, extent_.y}, paint);
        }
    }
    prDrawListPopTransform(list);
    // The last frame committed the tree's scene to the compositor, whose frame records it in the target's pixels.
    praxLayoutCompositorPlay(prUiCompositor(ui_), 0, list);

    bool rendered = false;
    PrGpuDevice* device = device_;
    PrDrawRenderer* renderer = nullptr;
    PrDrawRendererOptions rendererOptions = prDrawRendererOptionsDefault();
    rendererOptions.glyphDecoder = glyphs_;
    if (!device || prDrawRendererCreate(PrDrawRendererBackend_Cpu, device, &rendererOptions, &renderer) != PrStatus_Ok) {
        std::fprintf(stderr, "nexus: no GPU device or renderer for the screenshot\n");
    } else {
        PrUVec2 size{uint32_t(extent_.x * ratio_), uint32_t(extent_.y * ratio_)};
        bytes.assign(size_t(size.x) * size.y * pixelBytes, 0);
        PrPixels pixels{bytes.data(), size_t(size.x) * pixelBytes, size};
        PrStatus status = prDrawRendererRenderPixels(renderer, list, pixels, format);
        if (status != PrStatus_Ok)
            std::fprintf(stderr, "nexus: rendering the screenshot failed (status %d)\n", int(status));
        else
            rendered = true;
    }
    prDrawRendererDestroy(renderer);
    prDrawListRelease(list);
    return rendered;
}

} // namespace nexus
