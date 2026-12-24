#include "gpu_frame.h"

#import <Metal/Metal.h>
#include <IOSurface/IOSurface.h>

#include "pr/draw_select.h"
#include "pr/geom.h"
#include "pr/gpu_metal.h"
#include "pr/gpu_select.h"

#include <atomic>
#include <utility>
#include <vector>

namespace nexus::app::window_prax {

namespace {

// A texture on `device` whose pixels are the surface's: a render target that shaders may also read, as a swap chain's
// drawable is (a backdrop reads what lies beneath it).
id<MTLTexture> texture_over(id<MTLDevice> device, IOSurfaceRef surface, bool half_float) {
    MTLTextureDescriptor* desc = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:half_float ? MTLPixelFormatRGBA16Float : MTLPixelFormatBGRA8Unorm
                                     width:IOSurfaceGetWidth(surface)
                                    height:IOSurfaceGetHeight(surface)
                                 mipmapped:NO];
    desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    desc.storageMode = MTLStorageModeShared;
    return [device newTextureWithDescriptor:desc iosurface:surface plane:0];
}

PrPixelFormat pixel_format(bool half_float) { return PrPixelFormat(half_float ? PrPixelFormat_RgbaF16 : PrPixelFormat_Bgra8); }

constexpr std::uint32_t kWarmSize = 256;

// A picture that needs each pipeline of the window's draws (what each one is for: Prax's draw_fragment_constants.h):
// flat and see-through fills, rounded shapes, borders and shadows, a picture, a group with an opacity of its own, a
// gradient, each also inside a rounded clip, and the same inside two of them.
void record_warm_picture(PrDrawList* list, PrGpuDevice* device, PrGpuTexture image) {
    const PrRect box{8, 8, 96, 96};
    const PrColor ink{0.4f, 0.5f, 0.6f, 1.0f}, glass{0.4f, 0.5f, 0.6f, 0.5f};
    const PrDrawBrush picture = prDrawBrushImage(
        prDrawSourceTexture(PrTexture{.texture = image, .alpha = PrTextureAlpha_Premultiplied},
                            prGpuTextureExtent(device, image), PrRect{0, 0, 8, 8}),
        box, PrDrawSampling_Linear);
    const PrDrawColorStop stops[2] = {{.offset = 0.0f, .color = ink}, {.offset = 1.0f, .color = glass}};
    const PrDrawBrush gradient = prDrawBrushLinear(PrVec2{8, 8}, PrVec2{96, 96}, stops, 2);
    PrDrawGroup group = prDrawGroupDefault();
    group.bounds = box;
    group.opacity = 0.5f;
    const auto pictures = [&] {
        prDrawListRect(list, box, {.color = glass});
        prDrawListCornerRect(list, prCornerRectRound(box, 12), {.color = glass});
        PrDrawBorder border{};
        border.shape = prCornerRectRound(box, 12);
        for (auto& side : border.sides) side = PrDrawBorderSide{.width = 1, .style = PrDrawBorderStyle_Solid, .color = ink};
        prDrawListBorder(list, &border, {});
        PrDrawShadow shadow{};
        shadow.shape = prCornerRectRound(box, 12);
        shadow.sigma = 6;
        prDrawListDropShadow(list, &shadow, {.color = glass});
        prDrawListRect(list, box, {.brush = &picture});
        prDrawListRect(list, box, {.brush = &gradient});
        prDrawListPushGroup(list, &group);
        prDrawListRect(list, box, {.color = glass});
        prDrawListCornerRect(list, prCornerRectRound(PrRect{20, 20, 60, 60}, 6), {.color = ink});
        prDrawListPopGroup(list);
    };
    pictures();
    prDrawListPushClipCornerRect(list, prCornerRectRound(PrRect{12, 12, 90, 90}, 10), PrDrawEdges_Antialiased);
    pictures();
    prDrawListPushClipCornerRect(list, prCornerRectRound(PrRect{16, 16, 80, 80}, 20), PrDrawEdges_Antialiased);
    pictures();
    prDrawListPopClip(list);
    prDrawListPopClip(list);
    // Beside the others, for it would hide them: a fill that covers every pixel it touches. Prax has a pipeline of its own
    // for one of 16,384 pixels or more (draw_fragment_frame.h kFragmentOpaqueMinPixels), which every window's background is.
    prDrawListRect(list, PrRect{0, 128, 256, 256}, {.color = ink});
}

}  // namespace

struct GpuFrame::Impl {
    PrGpuDevice* device = nullptr;
    PrDrawRenderer* renderer = nullptr;
    PrDrawFrame* frame = nullptr;
    std::vector<PrGpuTexture> targets;   // by slot, each over that slot's surface, of `generation`
    std::uint64_t generation = 0;
    PrDrawList* prepared = nullptr;      // the list the frame was last prepared from
    PrDrawStats stats{};
    std::atomic<double> gpu_seconds{0.0};

    ~Impl() {
        stop();
        prGpuDeviceDestroy(device);
    }

    void stop() {
        if (device == nullptr) return;
        prGpuDeviceWaitIdle(device);
        drop_targets();
        prDrawFrameDestroy(std::exchange(frame, nullptr));
        prDrawListRelease(std::exchange(prepared, nullptr));
        prDrawRendererDestroy(std::exchange(renderer, nullptr));
    }

    void drop_targets() {
        for (const PrGpuTexture target : targets) {
            if (target.id != 0) prGpuTextureRelease(device, target);
        }
        targets.clear();
    }

    // The slot's surface as a texture of the device: made once a slot, and again when the bridge makes its slots again.
    bool target_for(const GpuTarget& at, PrGpuTexture& out, std::string& error) {
        if (at.generation != generation) {
            prGpuDeviceWaitIdle(device);
            drop_targets();
            generation = at.generation;
        }
        if (at.slot >= 16) {
            error = "no such surface slot";
            return false;
        }
        if (targets.size() <= at.slot) targets.resize(at.slot + 1);
        PrGpuTexture& kept = targets[at.slot];
        if (kept.id == 0) {
            id<MTLTexture> metal = texture_over((__bridge id<MTLDevice>)prGpuMetalDevice(device),
                                                static_cast<IOSurfaceRef>(at.io_surface), at.half_float);
            if (metal == nil) {
                error = "Metal made no texture over the window's surface";
                return false;
            }
            PrGpuTexture wrapped{};
            const PrStatus status = prGpuMetalTextureWrap(device, (__bridge void*)metal,
                PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Sampled, &wrapped);
            if (status != PrStatus_Ok) {
                error = "Prax did not take the texture over the window's surface (status " +
                        std::to_string(static_cast<int>(status)) + ")";
                return false;
            }
            kept = wrapped;
        }
        out = kept;
        return true;
    }

    // As lib/studio draws its window (studio_window.cpp render), with this texture for the swap chain's drawable and a
    // wait for its present.
    bool draw_into(PrDrawList* list, PrGpuTexture into, PrUVec2 extent, bool half_float, std::string& error) {
        PrGpuCommands* commands = nullptr;
        if (!prGpuCommandsBegin(device, nullptr, &commands)) {
            error = "the Metal device is lost";
            return false;
        }
        const PrDrawTarget target{.extent = extent, .format = pixel_format(half_float), .commands = commands};
        const PrStatus status = prDrawFramePrepare(frame, list, &target);
        prDrawListRetain(list);
        prDrawListRelease(std::exchange(prepared, list));
        if (status != PrStatus_Ok) {
            prGpuCommandsCancel(commands);
            error = "Prax could not prepare the frame (status " + std::to_string(static_cast<int>(status)) + ")";
            return false;
        }
        const PrGpuSubresources all{};
        prGpuCommandsTextureBarrier(commands, into, all, PrGpuAccessFlag_Discard, PrGpuAccessFlag_ColorAttachment);
        const PrGpuPassDesc pass = prGpuPassDescColor(into, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
        PrGpuPass* encoder = prGpuPassBegin(commands, &pass);
        prDrawFrameRender(frame, encoder, PrIVec2{0, 0});
        prGpuPassEnd(encoder);
        prGpuCommandsTextureBarrier(commands, into, all, PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_FragmentRead);
        prGpuCommandsOnDone(commands, [](void* self, PrGpuOutcome, double seconds) {
            static_cast<Impl*>(self)->gpu_seconds.store(seconds);
        }, this);
        prGpuDeviceWait(device, prGpuCommandsSubmit(commands));
        stats = prDrawFrameStats(frame);
        if (prGpuDeviceIsLost(device)) {
            error = "the Metal device was lost during the frame";
            return false;
        }
        return true;
    }
};

GpuFrame::GpuFrame() : impl_(std::make_unique<Impl>()) {}
GpuFrame::~GpuFrame() = default;

std::unique_ptr<GpuFrame> GpuFrame::create(std::string& error) {
    @autoreleasepool {
        std::unique_ptr<GpuFrame> made(new GpuFrame());
        const PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();  // no task pool: ready when it returns
        PrGpuDevice* device = prGpuDeviceCreate(PrGpuBackend_Metal, &options);
        made->impl_->device = device;
        if (device == nullptr || !prGpuDeviceIsReady(device) || prGpuDeviceIsLost(device)) {
            error = "no usable Metal device";
            return nullptr;
        }
        return made;
    }
}

void GpuFrame::stop() { impl_->stop(); }

PrGpuDevice* GpuFrame::device() const noexcept { return impl_->device; }

bool GpuFrame::start(PrDrawGlyphDecoder* glyphs, std::string& error) {
    if (impl_->frame != nullptr) return true;
    PrDrawRendererOptions options = prDrawRendererOptionsDefault();
    options.glyphDecoder = glyphs;
    const PrStatus status = prDrawRendererCreate(PrDrawRendererBackend_Default, impl_->device, &options, &impl_->renderer);
    if (status != PrStatus_Ok) {
        impl_->renderer = nullptr;
        error = "Prax made no renderer on the Metal device (status " + std::to_string(static_cast<int>(status)) + ")";
        return false;
    }
    impl_->frame = prDrawFrameCreate(impl_->renderer);
    return impl_->frame != nullptr;
}

bool GpuFrame::started() const noexcept { return impl_->frame != nullptr; }

bool GpuFrame::warm(bool half_float, std::string& error) {
    if (impl_->frame == nullptr) {
        error = "not started";
        return false;
    }
    @autoreleasepool {
        PrGpuDevice* device = impl_->device;
        const PrUVec2 extent{kWarmSize, kWarmSize};
        PrGpuTextureDesc into_desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(pixel_format(half_float)), extent,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTextureDesc image_desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_Rgba8), PrUVec2{8, 8},
            PrGpuTextureUsageFlag_Sampled);
        PrGpuTexture into{}, image{};
        if (prGpuTextureCreate(device, &into_desc, &into) != PrStatus_Ok ||
            prGpuTextureCreate(device, &image_desc, &image) != PrStatus_Ok) {
            if (into.id != 0) prGpuTextureRelease(device, into);
            error = "no texture to make the pipelines with";
            return false;
        }
        std::vector<std::uint8_t> texels(8 * 8 * 4, 0x80);
        const PrPixels upload{texels.data(), 32, PrUVec2{8, 8}};
        prGpuTextureWrite(device, image, PrIVec2{0, 0}, prPixelsView(upload));
        PrDrawList* list = prDrawListCreate();
        record_warm_picture(list, device, image);
        const bool ok = impl_->draw_into(list, into, extent, half_float, error);
        prDrawListRelease(list);
        prGpuTextureRelease(device, image);
        prGpuTextureRelease(device, into);
        return ok;
    }
}

bool GpuFrame::draw(PrDrawList* list, const GpuTarget& target, std::string& error) {
    if (impl_->frame == nullptr || list == nullptr || target.io_surface == nullptr) {
        error = "nothing to draw with, or into";
        return false;
    }
    @autoreleasepool {
        PrGpuTexture into{};
        if (!impl_->target_for(target, into, error)) return false;
        const auto surface = static_cast<IOSurfaceRef>(target.io_surface);
        const PrUVec2 extent{static_cast<std::uint32_t>(IOSurfaceGetWidth(surface)),
                             static_cast<std::uint32_t>(IOSurfaceGetHeight(surface))};
        return impl_->draw_into(list, into, extent, target.half_float, error);
    }
}

const PrDrawStats& GpuFrame::stats() const noexcept { return impl_->stats; }
double GpuFrame::gpu_seconds() const noexcept { return impl_->gpu_seconds.load(); }

}  // namespace nexus::app::window_prax
