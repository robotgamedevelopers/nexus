// The Prax window tracer, v1's side (THROWAWAY; see NOTES.md): v1's window (FrameHost over View and Model, on Prax) made
// with no window and no GPU, as tests/window/test_frames.cpp's Window makes it, fed by a V2LinkPort over v2's sync
// replica, and drawn each frame tick on the CPU (as src/offscreen.cpp renders a screenshot) straight into the IOSurface
// slot core presents. Nobody is at the machine, so a scripted person types the prompt and presses Command-Enter
// (NEXUS_TRACER_PROMPT), and the frames it draws at the key moments are written as PNGs with a log of every frame's
// phases.
//
// Environment (all optional):
//   NEXUS_TRACER_OUT      where the PNGs, tracer.log and DONE go (default: <state dir>/tracer-out)
//   NEXUS_TRACER_PROMPT   the prompt the scripted person types and sends with Command-Enter (unset: nobody types)
//   NEXUS_TRACER_SIZE     WxH@S: draw at this pixel size and scale whatever the tick says (core stretches it into its
//                         window), to measure a screen-sized frame in the launcher's fixed 960x600 window
//   NEXUS_TRACER_RGBA     1: render RGBA8 into a buffer and swizzle into the slot, as v2's window does, instead of
//                         rendering BGRA8 into the slot directly
//
// The second tracer (NOTES-GPU.md) adds the GPU path, in the same module so that one build draws both ways:
//   NEXUS_TRACER_GPU      1: draw on Prax's Metal device, with Prax's GPU renderer, straight into the slot's IOSurface
//                         (a Metal texture made over it), and wait for the GPU before the commit to core
//   NEXUS_TRACER_RENDERER fragment | triangles: which of Prax's GPU renderers (default: Prax's own choice, fragment)
//   NEXUS_TRACER_COMPARE  1 (with GPU): at every PNG, the same draw list is also rendered on the CPU and the two
//                         frames are compared pixel by pixel (in no frame's time)
//   NEXUS_TRACER_COMPARE_PNG  the PNG names whose CPU frame and difference picture are also written (comma list;
//                         default 07-reply-complete)
//   NEXUS_TRACER_HALF     1 (with GPU): half-float RGBA slots, rendered as Prax renders for HDR (v2_side.cpp makes them)
//   NEXUS_TRACER_SLOTS    how many IOSurfaces the bridge keeps (v2_side.cpp; default 3)
//   NEXUS_TRACER_CAP      slot: the bridge makes a slot's capability file once, not once for every frame (v2_side.cpp)
//   NEXUS_TRACER_NO_PNG   1: no PNG is written (a PNG of a 5K frame takes over a second, between two frames), for a
//                         run that measures the frame rate alone

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <CoreText/CoreText.h>
#include <mach/mach.h>

#include "pr/compress_select.h"
#include "pr/draw_glyph.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/font_set.h"
#include "pr/gpu.h"
#include "pr/gpu_metal.h"
#include "pr/gpu_select.h"
#include "pr/image.h"
#include "pr/image_select.h"
#include "pr/kit.h"
#include "pr/kit_panel.h"
#include "pr/layout_scene.h"
#include "pr/layout_tree.h"
#include "pr/svg_glyph.h"
#include "pr/text.h"
#include "pr/texture_cache.h"
#include "pr/time.h"
#include "pr/ui.h"

#include "font_prefetch.h"
#include "frame_host.h"
#include "hitch.h"
#include "model.h"
#include "offscreen.h"
#include "style.h"
#include "ui_compositor.h"
#include "view.h"

#include "gpu_target.h"
#include "input_map.h"
#include "v2_link_port.h"
#include "v2_side.h"

namespace tracer {

namespace {

using namespace nexus;

double nowMs() {
    return prTimeMonotonicMilliseconds();
}

double hitchNow(void*) {
    return prTimeMonotonicMilliseconds();
}

// The process's memory now, MB: its resident size and its footprint (what Activity Monitor shows as Memory).
void memoryMb(double* resident, double* footprint) {
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    *resident = *footprint = 0;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS) {
        *resident = double(info.resident_size) / (1024.0 * 1024.0);
        *footprint = double(info.phys_footprint) / (1024.0 * 1024.0);
    }
}

// One number's spread over the frames of a stretch.
struct Spread {
    std::vector<double> v;
    void add(double x) { v.push_back(x); }
    std::string say() const {
        if (v.empty()) return "n=0";
        std::vector<double> s = v;
        std::sort(s.begin(), s.end());
        double sum = 0;
        for (double x : s) sum += x;
        const auto at = [&](double q) { return s[std::min(s.size() - 1, std::size_t(q * double(s.size())))]; };
        char line[160];
        std::snprintf(line, sizeof line, "n=%zu mean=%.2f p50=%.2f p95=%.2f max=%.2f", s.size(), sum / double(s.size()),
                      at(0.50), at(0.95), s.back());
        return line;
    }
};

// clear, render and swizzle are the CPU path's; prepare, encode, gpuwait and gputime the GPU path's. prepare is Prax's
// prDrawFramePrepare (the draw list lowered to instances and records, the frame's data uploaded, any offscreen passes
// recorded); encode is the barrier, the target's pass, prDrawFrameRender and the submit; gpuwait is the wall time from
// the submit to the command buffer's completion (prGpuDeviceWait); gputime is Metal's own GPUEndTime - GPUStartTime
// for that command buffer, which lies inside gpuwait and is added to no total.
// commit is the whole commit to core; c-export, c-submit and c-beat are its parts (V2Side::commitParts).
const char* const kPhaseNames[] = {"begin", "link", "layout", "play", "acquire", "clear", "render", "swizzle", "prepare",
                                   "encode", "gpuwait", "gputime", "commit", "c-export", "c-submit", "c-beat", "total",
                                   "interval"};
enum PhaseIndex { kBegin, kLink, kLayout, kPlay, kAcquire, kClear, kRender, kSwizzle, kPrepare, kEncode, kGpuWait,
                  kGpuTime, kCommit, kCommitExport, kCommitSubmit, kCommitBeat, kTotal, kInterval, kPhaseCount };

enum class Step { WaitReady, Settle, Typing, Typed, Entered, Bubble, Person, Growing, Complete, Idle, Done };

const char* stepName(Step s) {
    switch (s) {
        case Step::WaitReady: return "wait-ready";
        case Step::Settle: return "settle";
        case Step::Typing: return "typing";
        case Step::Typed: return "typed";
        case Step::Entered: return "entered";
        case Step::Bubble: return "bubble";
        case Step::Person: return "person";
        case Step::Growing: return "growing";
        case Step::Complete: return "complete";
        case Step::Idle: return "idle";
        case Step::Done: return "done";
    }
    return "?";
}

// What the system would set a cluster in, asked of CoreText directly as Prax's CoreText font system asks it
// (lib/font/backends/coretext addFallback): the family, and the font's file, which Prax needs (it reads the file itself).
std::string coreTextFallback(const char* utf8) {
    std::string out = "?";
    CFStringRef string = CFStringCreateWithCString(nullptr, utf8, kCFStringEncodingUTF8);
    if (string == nullptr) return out;
    CTFontRef base = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, 12, nullptr);
    CTFontRef font = base != nullptr ? CTFontCreateForString(base, string, CFRangeMake(0, CFStringGetLength(string))) : nullptr;
    if (font != nullptr) {
        char name[256] = "", path[1024] = "(no file URL)";
        if (CFStringRef family = CTFontCopyFamilyName(font)) {
            CFStringGetCString(family, name, sizeof name, kCFStringEncodingUTF8);
            CFRelease(family);
        }
        CTFontDescriptorRef descriptor = CTFontCopyFontDescriptor(font);
        if (CFURLRef url = static_cast<CFURLRef>(CTFontDescriptorCopyAttribute(descriptor, kCTFontURLAttribute))) {
            CFURLGetFileSystemRepresentation(url, true, reinterpret_cast<UInt8*>(path), sizeof path);
            CFRelease(url);
        }
        CFRelease(descriptor);
        out = std::string("family '") + name + "' file " + path;
        CFRelease(font);
    }
    if (base != nullptr) CFRelease(base);
    CFRelease(string);
    return out;
}

class PraxWindow final : public WindowApp {
public:
    explicit PraxWindow(V2Side& side);
    ~PraxWindow() override;

    void onInput(const V2Input& input) override { push(input); }
    bool onFrame(const V2Frame& frame, std::string& error) override;
    void onSyncChanged() override {
        link_.changed();
        ++syncChanges_;
        if (syncChangedAt_ < 0) syncChangedAt_ = nowMs();
    }

private:
    void say(const char* format, ...) __attribute__((format(printf, 2, 3)));
    void makeTree(float ratio);
    void destroyTree();
    void push(const V2Input& input);
    void typeNext();
    void stepAfterFrame(const V2Slot& slot, double committedAt);
    void dump(const std::string& name, const V2Slot& slot);
    void compare(const std::string& name, const std::uint8_t* gpu, std::uint32_t stride, std::uint32_t w, std::uint32_t h);
    bool makeGpu();
    PrGpuTexture targetFor(const V2Slot& slot, std::string& error);
    void dropTargets();
    void summary(const char* why);
    void fontProbe();
    void enter(Step next);
    const Tab* aiTab() const;

    static void hitchLine(void* self, const char* line) { static_cast<PraxWindow*>(self)->say("hitch %s", line); }

    V2Side& side_;
    V2LinkPort link_;
    std::string out_;
    std::FILE* log_ = nullptr;
    const double startedAt_ = nowMs();

    // Configuration.
    std::string prompt_;
    std::uint32_t forceW_ = 0, forceH_ = 0;
    float forceScale_ = 0;
    bool rgba_ = false;
    bool gpu_ = false, half_ = false, compare_ = false, noPng_ = false;
    std::string comparePngs_ = "07-reply-complete";

    // v1's window with no window (tests/window/test_frames.cpp Window).
    HitchDetector hitch_{HitchClock{hitchNow, nullptr}, HitchLog{hitchLine, this}};
    Model model_{std::vector<AIInfo>{}};
    PrFontSystem* system_ = nullptr;
    PrFontSet* fonts_ = nullptr;
    PrTextShaper* shaper_ = nullptr;
    PrGpuDevice* device_ = nullptr;
    PrCompressCodecSet* compress_ = nullptr;
    PrImageCodecSet* images_ = nullptr;
    PrTextureCache* textures_ = nullptr;
    PrDrawGlyphDecoder* glyphs_ = nullptr;
    PrDrawRenderer* renderer_ = nullptr;
    PrDrawList* list_ = nullptr;
    PrLayoutTree* tree_ = nullptr;
    PrUi* ui_ = nullptr;
    PrKit* kit_ = nullptr;
    float ratio_ = 0;
    Look look_;
    View view_;
    FrameHost host_;
    std::vector<std::uint8_t> rgbaBuffer_;

    // The GPU path: Prax's GPU renderer on its Metal device, one frame object, and a wrapped texture over each slot's
    // IOSurface. With NEXUS_TRACER_COMPARE, a CPU renderer of its own on a memory device beside it.
    PrDrawFrame* drawFrame_ = nullptr;
    struct SlotTarget {
        void* surface = nullptr;
        PrGpuTexture texture{};
    };
    std::vector<SlotTarget> targets_;
    std::uint64_t targetsGeneration_ = 0;
    std::atomic<double> gpuSeconds_{0};
    PrDrawStats lastStats_{};
    PrGpuDevice* cpuDevice_ = nullptr;
    PrTextureCache* cpuTextures_ = nullptr;
    PrDrawGlyphDecoder* cpuGlyphs_ = nullptr;
    PrDrawRenderer* cpuRenderer_ = nullptr;

    // The frames.
    std::uint64_t frames_ = 0;
    double lastTickAt_ = -1;
    double lastTime_ = 0;
    std::uint64_t notWanted_ = 0;           // frames v1 would not have drawn (windowWantsFrame false before them)
    bool wantedNext_ = true;
    std::uint64_t slowFrames_ = 0;          // frames whose work passed core's 5 s deadline
    std::map<Step, std::vector<Spread>> spreads_;
    std::vector<Spread> all_ = std::vector<Spread>(kPhaseCount);
    InputGaps gaps_;

    // Sync changes waiting to be shown.
    std::uint64_t syncChanges_ = 0;
    double syncChangedAt_ = -1;
    Spread syncToFrame_;

    // The scripted person.
    Step step_ = Step::WaitReady;
    double stepAt_ = nowMs();
    std::uint64_t stepFrames_ = 0;
    std::size_t typed_ = 0;
    double enterAt_ = -1;
    std::uint64_t enterFrame_ = 0;
    std::size_t transcriptAtEnter_ = 0;
    std::size_t grownTo_ = 0;
    int growDumps_ = 0;
    double firstGrowAt_ = -1, completeAt_ = -1;
    std::uint64_t growFrames_ = 0;
    bool firstDumped_ = false;
};

void PraxWindow::say(const char* format, ...) {
    char line[2048];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof line, format, args);
    va_end(args);
    if (log_ != nullptr) {
        std::fprintf(log_, "%10.2f %s\n", nowMs() - startedAt_, line);
        std::fflush(log_);
    }
}

PraxWindow::PraxWindow(V2Side& side) : side_(side), link_(side) {
    const char* out = std::getenv("NEXUS_TRACER_OUT");
    out_ = out != nullptr && *out ? std::string(out) : side_.stateDir() + "/tracer-out";
    std::error_code ignored;
    std::filesystem::create_directories(out_, ignored);
    log_ = std::fopen((out_ + "/tracer.log").c_str(), "w");
    if (const char* p = std::getenv("NEXUS_TRACER_PROMPT")) prompt_ = p;
    if (const char* s = std::getenv("NEXUS_TRACER_SIZE")) {
        unsigned w = 0, h = 0;
        float scale = 0;
        if (std::sscanf(s, "%ux%u@%f", &w, &h, &scale) == 3 && w > 0 && h > 0 && scale > 0) {
            forceW_ = w;
            forceH_ = h;
            forceScale_ = scale;
        }
    }
    if (const char* r = std::getenv("NEXUS_TRACER_RGBA")) rgba_ = std::strcmp(r, "1") == 0;
    if (const char* g = std::getenv("NEXUS_TRACER_GPU")) gpu_ = std::strcmp(g, "1") == 0;
    if (const char* f = std::getenv("NEXUS_TRACER_HALF")) half_ = gpu_ && std::strcmp(f, "1") == 0;
    if (const char* c = std::getenv("NEXUS_TRACER_COMPARE")) compare_ = gpu_ && !half_ && std::strcmp(c, "1") == 0;
    if (const char* c = std::getenv("NEXUS_TRACER_COMPARE_PNG")) comparePngs_ = c;
    if (const char* n = std::getenv("NEXUS_TRACER_NO_PNG")) noPng_ = std::strcmp(n, "1") == 0;
    say("tracer: out=%s prompt=%zu bytes size=%ux%u@%.2f path=%s", out_.c_str(), prompt_.size(), forceW_, forceH_,
        double(forceScale_), gpu_ ? (half_ ? "gpu-metal-into-iosurface-rgba16f" : "gpu-metal-into-iosurface-bgra8")
                                  : rgba_ ? "cpu-rgba+swizzle" : "cpu-bgra-direct");
    // The wall clock at the child's start, for the time from the launch (run.sh notes its own) to the first frame.
    say("tracer: child started at epoch-ms %lld", static_cast<long long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()));

    double mark = nowMs();
    const auto lap = [&](const char* what) {
        const double now = nowMs();
        say("init %-28s %8.2f ms", what, now - mark);
        mark = now;
    };

    hitch_.setRefreshRate(120);
    system_ = prFontSystemCreate(PrFontSystemBackend_Default);
    fonts_ = prFontSetCreate(nullptr);
    prFontSetSetSystem(fonts_, system_);
    prFontSetSetDefaultFamily(fonts_, prFontFamilyGeneric(PrFontGeneric_SystemUi));
    lap("font system and set");
    // As the app does at launch, while nothing shows (main.cpp): the fallback fonts loaded before any frame.
    FontPrefetch(fonts_).wait();
    lap("font prefetch");
    shaper_ = prTextShaperCreate(PrTextShaperBackend_Default);
    view_.windowShaper = shaper_;
    warmShaper(shaper_, fonts_, false);
    lap("shaper warm");

    compress_ = prCompressCodecSetCreateDefault();
    images_ = compress_ != nullptr ? prImageCodecSetCreateDefault(compress_) : nullptr;
    if (gpu_) {
        if (!makeGpu()) renderer_ = nullptr;
        lap("metal device and renderer");
    } else {
        // The memory device the CPU renderer draws on, its texture cache and glyph decoder (src/offscreen.cpp).
        device_ = prGpuDeviceCreate(PrGpuBackend_Memory, nullptr);
        if (device_ != nullptr) {
            const PrTextureCacheDesc cache = prTextureCacheDescDefault(device_);
            textures_ = prTextureCacheCreate(&cache);
            glyphs_ = images_ != nullptr ? prSvgGlyphDecoderCreate(images_, compress_, textures_) : nullptr;
            PrDrawRendererOptions options = prDrawRendererOptionsDefault();
            options.glyphDecoder = glyphs_;
            if (prDrawRendererCreate(PrDrawRendererBackend_Cpu, device_, &options, &renderer_) != PrStatus_Ok)
                renderer_ = nullptr;
        }
        lap("memory device and renderer");
    }
    list_ = prDrawListCreate();
    {
        const PrStringView name = renderer_ != nullptr ? prDrawRendererName(renderer_) : PrStringView{"NONE", 4};
        const PrGpuDeviceInfo info = device_ != nullptr ? prGpuDeviceInfo(device_) : PrGpuDeviceInfo{};
        say("init renderer=%.*s device=%.*s adapter='%.*s' glyphs=%s", int(name.size), name.data, int(info.backend.size),
            info.backend.data != nullptr ? info.backend.data : "", int(info.adapter.size),
            info.adapter.data != nullptr ? info.adapter.data : "", glyphs_ != nullptr ? "yes" : "NONE");
    }

    look_.overlay = false;      // core's window is an ordinary one here (--no-overlay): opaque
    view_.model = &model_;
    view_.look = &look_;
    host_.model = &model_;
    host_.view = &view_;
    host_.hitch = &hitch_;
    host_.keep = false;         // nothing is kept in a home: the tracer has none
    host_.connect(&link_, "local");
    lap("frame host connect");
    // As the app does before its first frame: the client policy compiled and watched. No bundle is at this path, so
    // the packaged rules.
    view_.application->watch(out_ + "/policy.bundle.json");
    view_.windowApp.update(*view_.application, "dashboard", {}, false, false, 0, model_.tab_count(), {});
    model_.set_tab_groups(view_.windowApp.groups);
    lap("client policy");

    // What the app's main sets on the view that the tracer leaves unset (src/main.cpp), for the notes.
    say("unset view callbacks: copy=%d copyClip=%d paste=%d dropFiles=%d dropText=%d openLink=%d unlock=%d quit=%d "
        "hide=%d restartClient=%d playChirp=%d setQuiet=%d selected=%d moved=%d scaled=%d hideModeChanged=%d "
        "restoreTabLayout=%d dismissAI=%d",
        !view_.copy, !view_.copyClip, !view_.paste, !view_.dropFiles, !view_.dropText, !view_.openLink, !view_.unlock,
        !view_.quit, !view_.hide, !view_.restartClient, !view_.playChirp, !view_.setQuiet, !view_.selected,
        !view_.moved, !view_.scaled, !view_.hideModeChanged, !view_.restoreTabLayout, !view_.dismissAI);
    double resident = 0, footprint = 0;
    memoryMb(&resident, &footprint);
    say("init done in %.2f ms; memory resident=%.1f MB footprint=%.1f MB", nowMs() - startedAt_, resident, footprint);
}

PraxWindow::~PraxWindow() {
    summary("the window child is ending");
    view_.pictureLoads.finish();
    destroyTree();
    prDrawListRelease(list_);
    if (gpu_ && device_ != nullptr) prGpuDeviceWaitIdle(device_);
    dropTargets();
    prDrawFrameDestroy(drawFrame_);
    prDrawRendererDestroy(cpuRenderer_);
    prDrawGlyphDecoderDestroy(cpuGlyphs_);
    prTextureCacheDestroy(cpuTextures_);
    prGpuDeviceDestroy(cpuDevice_);
    prDrawRendererDestroy(renderer_);
    prDrawGlyphDecoderDestroy(glyphs_);
    prTextureCacheDestroy(textures_);
    prImageCodecSetDestroy(images_);
    prCompressCodecSetDestroy(compress_);
    prGpuDeviceDestroy(device_);
    prTextShaperDestroy(shaper_);
    prFontSetDestroy(fonts_);
    prFontSystemDestroy(system_);
    if (log_ != nullptr) std::fclose(log_);
}

// Prax's Metal device with no window and no PrApp, its texture cache and glyph decoder, and Prax's GPU renderer on it,
// as lib/studio's studioAppMakeDevice makes them for a window (there with a swap chain, here with none).
bool PraxWindow::makeGpu() {
    PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();   // no pool: the creation runs during the call
    device_ = prGpuDeviceCreate(PrGpuBackend_Metal, &options);
    if (device_ == nullptr) {
        say("gpu: prGpuDeviceCreate(Metal) returned no device");
        return false;
    }
    if (!prGpuDeviceIsReady(device_) || prGpuDeviceIsLost(device_)) {
        say("gpu: the Metal device is not usable: ready=%d lost=%d status=%d", prGpuDeviceIsReady(device_) ? 1 : 0,
            prGpuDeviceIsLost(device_) ? 1 : 0, int(prGpuDeviceLostStatus(device_)));
        return false;
    }
    say("gpu: Metal device '%s'; hands out Metal objects: %d", metalDeviceSays(prGpuMetalDevice(device_)).c_str(),
        prGpuDeviceHasNative(device_, PrGpuNativeKind_Metal) ? 1 : 0);
    const PrTextureCacheDesc cache = prTextureCacheDescDefault(device_);
    textures_ = prTextureCacheCreate(&cache);
    glyphs_ = images_ != nullptr ? prSvgGlyphDecoderCreate(images_, compress_, textures_) : nullptr;
    PrDrawRendererOptions renderer = prDrawRendererOptionsDefault();
    renderer.glyphDecoder = glyphs_;
    PrDrawRendererBackend backend = PrDrawRendererBackend_Default;
    if (const char* r = std::getenv("NEXUS_TRACER_RENDERER")) {
        if (std::strcmp(r, "fragment") == 0) backend = PrDrawRendererBackend_Fragment;
        if (std::strcmp(r, "triangles") == 0) backend = PrDrawRendererBackend_Triangles;
    }
    const PrStatus status = prDrawRendererCreate(backend, device_, &renderer, &renderer_);
    if (status != PrStatus_Ok) {
        say("gpu: prDrawRendererCreate failed with status %d", int(status));
        return false;
    }
    drawFrame_ = prDrawFrameCreate(renderer_);
    if (compare_) {
        // The first tracer's CPU renderer beside it, with a texture cache and glyph decoder of its own on its own
        // memory device: the draw list's text and paths are drawn from the list itself, so both renderers can play it.
        cpuDevice_ = prGpuDeviceCreate(PrGpuBackend_Memory, nullptr);
        if (cpuDevice_ != nullptr) {
            const PrTextureCacheDesc cpuCache = prTextureCacheDescDefault(cpuDevice_);
            cpuTextures_ = prTextureCacheCreate(&cpuCache);
            cpuGlyphs_ = images_ != nullptr ? prSvgGlyphDecoderCreate(images_, compress_, cpuTextures_) : nullptr;
            PrDrawRendererOptions cpu = prDrawRendererOptionsDefault();
            cpu.glyphDecoder = cpuGlyphs_;
            if (prDrawRendererCreate(PrDrawRendererBackend_Cpu, cpuDevice_, &cpu, &cpuRenderer_) != PrStatus_Ok)
                cpuRenderer_ = nullptr;
        }
        say("gpu: CPU renderer for the comparison: %s", cpuRenderer_ != nullptr ? "made" : "NONE");
    }
    return drawFrame_ != nullptr;
}

void PraxWindow::dropTargets() {
    for (SlotTarget& target : targets_)
        if (target.texture.id != 0) prGpuTextureRelease(device_, target.texture);
    targets_.clear();
}

// The slot's IOSurface as a texture of Prax's device: a Metal texture made over the surface on Prax's own MTLDevice
// (gpu_target.mm) and wrapped (prGpuMetalTextureWrap), once per slot; made again when the bridge makes its slots again.
PrGpuTexture PraxWindow::targetFor(const V2Slot& slot, std::string& error) {
    if (slot.generation != targetsGeneration_) {
        prGpuDeviceWaitIdle(device_);
        dropTargets();
        targetsGeneration_ = slot.generation;
    }
    if (targets_.size() <= slot.index) targets_.resize(slot.index + 1);
    SlotTarget& target = targets_[slot.index];
    if (target.texture.id != 0 && target.surface == slot.surface) return target.texture;
    const double began = nowMs();
    void* metal = metalTextureOverSurface(prGpuMetalDevice(device_), slot.surface, half_, error);
    if (metal == nullptr) return PrGpuTexture{};
    PrGpuTexture wrapped{};
    const PrStatus status = prGpuMetalTextureWrap(device_, metal,
        PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Sampled, &wrapped);
    metalTextureRelease(metal);     // the device retains it while the wrapped texture lives
    if (status != PrStatus_Ok) {
        error = "tracer: prGpuMetalTextureWrap failed (status " + std::to_string(int(status)) + ")";
        return PrGpuTexture{};
    }
    target.surface = slot.surface;
    target.texture = wrapped;
    say("gpu: slot %u: a Metal texture over its IOSurface, wrapped as Prax texture %u, %ux%u, in %.2f ms", slot.index,
        unsigned(wrapped.id), slot.widthPx, slot.heightPx, nowMs() - began);
    return wrapped;
}

// The frame the GPU just drew against the same draw list rendered by the first tracer's CPU renderer: how many pixels
// differ and by how much. Run at a PNG, in no frame's time.
void PraxWindow::compare(const std::string& name, const std::uint8_t* gpu, std::uint32_t stride, std::uint32_t w,
                         std::uint32_t h) {
    if (cpuRenderer_ == nullptr) return;
    const double began = nowMs();
    std::vector<std::uint8_t> cpu(std::size_t(w) * h * 4, 0);
    const PrStatus status = prDrawRendererRenderPixels(cpuRenderer_, list_, PrPixels{cpu.data(), std::size_t(w) * 4, PrUVec2{w, h}},
                                                       PrPixelFormat_Bgra8);
    const double rendered = nowMs();
    if (status != PrStatus_Ok) {
        say("COMPARE %s: the CPU render failed (status %d)", name.c_str(), int(status));
        return;
    }
    // A pixel's difference is its largest channel difference, of 255.
    std::uint64_t over[5] = {};                         // > 0, > 1, > 8, > 32, > 64
    const int limits[5] = {0, 1, 8, 32, 64};
    std::uint64_t sum = 0;
    int worst = 0;
    std::uint32_t worstX = 0, worstY = 0;
    std::uint32_t boxL = w, boxT = h, boxR = 0, boxB = 0;   // of the pixels over 8
    const bool pictures = (("," + comparePngs_ + ",").find("," + name + ",") != std::string::npos);
    std::vector<std::uint8_t> diff;
    if (pictures) diff.assign(std::size_t(w) * h * 4, 255);
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint8_t* a = gpu + std::size_t(y) * stride;
        const std::uint8_t* b = cpu.data() + std::size_t(y) * w * 4;
        for (std::uint32_t x = 0; x < w; ++x, a += 4, b += 4) {
            int d = 0;
            for (int c = 0; c < 4; ++c) d = std::max(d, std::abs(int(a[c]) - int(b[c])));
            sum += std::uint64_t(d);
            for (int i = 0; i < 5; ++i)
                if (d > limits[i]) ++over[i];
            if (d > worst) {
                worst = d;
                worstX = x;
                worstY = y;
            }
            if (d > 8) {
                boxL = std::min(boxL, x);
                boxT = std::min(boxT, y);
                boxR = std::max(boxR, x);
                boxB = std::max(boxB, y);
            }
            if (pictures) {
                // White where the frames agree; darker the more they differ (a difference of 32 or more is black).
                const auto shade = static_cast<std::uint8_t>(255 - std::min(255, d * 8));
                std::uint8_t* out = diff.data() + (std::size_t(y) * w + x) * 4;
                out[0] = out[1] = out[2] = shade;
            }
        }
    }
    const double pixels = double(w) * double(h);
    say("COMPARE %s %ux%u GPU against CPU, same draw list: differing pixels (largest channel difference of 255) >0: %llu "
        "(%.3f%%) >1: %llu (%.3f%%) >8: %llu (%.3f%%) >32: %llu (%.4f%%) >64: %llu (%.4f%%); mean difference %.4f; "
        "worst %d at (%u,%u); box of the >8 pixels: %u,%u to %u,%u; CPU render %.2f ms",
        name.c_str(), w, h, static_cast<unsigned long long>(over[0]), 100.0 * double(over[0]) / pixels,
        static_cast<unsigned long long>(over[1]), 100.0 * double(over[1]) / pixels,
        static_cast<unsigned long long>(over[2]), 100.0 * double(over[2]) / pixels,
        static_cast<unsigned long long>(over[3]), 100.0 * double(over[3]) / pixels,
        static_cast<unsigned long long>(over[4]), 100.0 * double(over[4]) / pixels, double(sum) / pixels, worst, worstX,
        worstY, boxL, boxT, boxR, boxB, rendered - began);
    if (pictures) {
        std::vector<std::uint8_t> rgba(std::size_t(w) * h * 4);
        for (std::size_t i = 0; i < rgba.size(); i += 4) {
            rgba[i] = cpu[i + 2];
            rgba[i + 1] = cpu[i + 1];
            rgba[i + 2] = cpu[i];
            rgba[i + 3] = cpu[i + 3];
        }
        const std::string cpuPath = out_ + "/" + name + ".cpu.png", diffPath = out_ + "/" + name + ".diff.png";
        const bool a = writePng(rgba, PrUVec2{w, h}, cpuPath.c_str());
        const bool b = writePng(diff, PrUVec2{w, h}, diffPath.c_str());
        say("COMPARE %s: wrote the CPU frame %s (%d) and the difference picture %s (%d)", name.c_str(), cpuPath.c_str(),
            a ? 1 : 0, diffPath.c_str(), b ? 1 : 0);
    }
}

void PraxWindow::destroyTree() {
    host_.ui = nullptr;
    if (kit_ != nullptr) prKitDestroy(kit_);
    if (ui_ != nullptr) destroyUi(ui_);
    if (tree_ != nullptr) prLayoutTreeDestroy(tree_);
    kit_ = nullptr;
    ui_ = nullptr;
    tree_ = nullptr;
}

// The tree, its context and the kit at the display's pixel ratio: made at the first tick, which is the first to say
// the ratio, and again if a later tick says another (the window moved to another display).
void PraxWindow::makeTree(float ratio) {
    const double began = nowMs();
    destroyTree();
    ratio_ = ratio;
    PrLayoutTreeDesc desc{.shaper = shaper_, .targetPixelRatio = ratio};
    tree_ = prLayoutTreeCreate(&desc);
    prLayoutTreeSetTextures(tree_, textures_);
    // The compositor's clock is the frames' time, so what it animates (a scrollbar's fade) follows it.
    ui_ = createUi(tree_, [](void* self) { return static_cast<PraxWindow*>(self)->view_.time * 1000; }, this);
    PrKitTheme theme = windowTheme(fonts_, false);
    kit_ = prKitCreate(ui_, &theme);
    prKitSetTextures(kit_, textures_);
    host_.ui = ui_;
    say("tree made at ratio %.2f in %.2f ms", double(ratio), nowMs() - began);
}

const Tab* PraxWindow::aiTab() const {
    if (model_.tab_count() == 0) return nullptr;
    const Tab& tab = model_.tab(model_.active());
    return tab.kind == TabKind::AI ? &tab : nullptr;
}

// An input as the window gets it (main.cpp event; test_frames.cpp push): the host first, then the tree.
void PraxWindow::push(const V2Input& input) {
    if (ui_ == nullptr) return;     // before the first frame there is no tree to take it
    PrAppEvent e{};
    std::string text;
    if (!mapInput(input, nowMs() / 1000.0, &e, &text, &gaps_)) return;
    if (e.kind == PrAppEventKind_KeyDown || e.kind == PrAppEventKind_Text || e.kind == PrAppEventKind_PointerDown)
        view_.lastInput = e.time;
    HitchScope scope(&hitch_, Phase::Input);
    if (!host_.event(e)) prUiPushEvent(ui_, kPrUiViewportMain, &e);
}

void PraxWindow::typeNext() {
    if (typed_ >= prompt_.size()) return;
    // One UTF-8 character a frame: an ASCII one as its key going down, its text, and the key coming up, as core sends
    // a keystroke; any other as text alone, as an input method commits it.
    std::size_t n = 1;
    const auto lead = static_cast<unsigned char>(prompt_[typed_]);
    if (lead >= 0xF0) n = 4; else if (lead >= 0xE0) n = 3; else if (lead >= 0xC0) n = 2;
    n = std::min(n, prompt_.size() - typed_);
    const std::string c = prompt_.substr(typed_, n);
    typed_ += n;
    if (n == 1 && lead >= 0x20 && lead < 0x7F) {
        push(keyInput(true, c[0], 0));
        push(textInput(c));
        push(keyInput(false, c[0], 0));
    } else {
        push(textInput(c));
    }
}

void PraxWindow::enter(Step next) {
    say("step %s -> %s after %.2f ms and %llu frames", stepName(step_), stepName(next), nowMs() - stepAt_,
        static_cast<unsigned long long>(stepFrames_));
    step_ = next;
    stepAt_ = nowMs();
    stepFrames_ = 0;
}

// A half float (IEEE 754 binary16) as the 8-bit value of its [0, 1] part, for a PNG of a half-float slot.
std::uint8_t halfTo8(std::uint16_t half) {
    const int exponent = (half >> 10) & 0x1F;
    const int mantissa = half & 0x3FF;
    double value = exponent == 0 ? std::ldexp(double(mantissa), -24)
                 : exponent == 31 ? 1.0 : std::ldexp(double(mantissa + 1024), exponent - 25);
    if ((half & 0x8000) != 0) value = 0;
    return static_cast<std::uint8_t>(std::lround(std::min(1.0, value) * 255.0));
}

// The PNG of a slot's pixels as they are: in the CPU path the mapped slot the render wrote, in the GPU path the
// IOSurface mapped read-only after the GPU finished (the bytes core will show).
void PraxWindow::dump(const std::string& name, const V2Slot& slot) {
    if (noPng_) {
        say("png skipped %s (NEXUS_TRACER_NO_PNG)", name.c_str());
        return;
    }
    const double began = nowMs();
    const std::uint32_t w = slot.widthPx, h = slot.heightPx;
    const std::uint8_t* pixels = slot.bgra;
    std::uint32_t stride = slot.stride;
    const bool mapped = pixels == nullptr;
    std::string error;
    if (mapped && !side_.lockRead(slot, &pixels, &stride, error)) {
        say("png FAILED %s: %s", name.c_str(), error.c_str());
        return;
    }
    std::vector<std::uint8_t> rgba(std::size_t(w) * h * 4);
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint8_t* src = pixels + std::size_t(y) * stride;
        std::uint8_t* dst = rgba.data() + std::size_t(y) * w * 4;
        if (half_) {
            const auto* texel = reinterpret_cast<const std::uint16_t*>(src);
            for (std::uint32_t x = 0; x < w * 4; ++x) dst[x] = halfTo8(texel[x]);
            continue;
        }
        for (std::uint32_t x = 0; x < w; ++x, src += 4, dst += 4) {
            dst[0] = src[2];
            dst[1] = src[1];
            dst[2] = src[0];
            dst[3] = src[3];
        }
    }
    const std::string path = out_ + "/" + name + ".png";
    const bool ok = writePng(rgba, PrUVec2{w, h}, path.c_str());
    say("png %s %s %ux%u in %.2f ms (not in any frame's time)", ok ? "wrote" : "FAILED", path.c_str(), w, h,
        nowMs() - began);
    if (compare_ && mapped) compare(name, pixels, stride, w, h);
    if (mapped) side_.unlockRead(slot);
}

bool PraxWindow::onFrame(const V2Frame& frame, std::string& error) {
    const double tickAt = nowMs();
    std::uint32_t w = frame.widthPx, h = frame.heightPx;
    float scale = frame.scale;
    if (frames_ == 0)
        say("first tick: frame %llu, %ux%u px, logical %.1fx%.1f, scale %.2f, %.2f ms after the child started",
            static_cast<unsigned long long>(frame.number), w, h, double(frame.widthLogical),
            double(frame.heightLogical), double(scale), tickAt - startedAt_);
    if (forceW_ != 0) {
        w = forceW_;
        h = forceH_;
        scale = forceScale_;
    }
    if (renderer_ == nullptr) {
        error = gpu_ ? "tracer: no GPU renderer on Prax's Metal device (see tracer.log)"
                     : "tracer: no CPU renderer on the memory device";
        return false;
    }
    if (tree_ == nullptr || scale != ratio_) makeTree(scale);
    const PrVec2 extent{float(w) / scale, float(h) / scale};

    // The scripted person's input, between frames, as core's arrives.
    if (step_ == Step::Typing) {
        typeNext();
    } else if (step_ == Step::Typed) {
        const Tab* tab = aiTab();
        transcriptAtEnter_ = tab != nullptr ? tab->transcript.size() : 0;
        enterAt_ = nowMs();
        enterFrame_ = frames_ + 1;
        push(returnInput(true, 1u << 3));       // Command-Enter (super), as core/window/apple.mm fills it
        push(returnInput(false, 1u << 3));
        say("input: Command-Enter pushed before frame %llu", static_cast<unsigned long long>(enterFrame_));
        enter(Step::Entered);
    }

    double t[kPhaseCount] = {};
    const double time = tickAt / 1000.0;
    const std::uint64_t buildsBefore = link_.stats().builds;
    hitch_.begin();
    view_.extent = extent;
    PrAppDisplay display = prAppDisplayDefault();
    display.pixelRatio = scale;
    double mark = nowMs();
    const auto lap = [&](PhaseIndex phase) {
        const double now = nowMs();
        t[phase] = now - mark;
        mark = now;
    };
    host_.beginFrame(kit_, fonts_, time, display);
    lap(kBegin);
    if (link_.stats().builds != buildsBefore) t[kLink] = link_.stats().lastBuildMs;    // inside begin, not added to it
    {
        HitchScope scope(&hitch_, Phase::Layout);
        PrUiFrameDesc desc{.time = time, .delta = lastTime_ > 0 ? time - lastTime_ : 1.0 / 60, .extent = extent,
            .display = display, .preferences = {}};
        praxUiSetMaxRounds(ui_, desc, 4);
        prUiFrame(ui_, &desc, [](void* context, PrUi*, const PrUiRound*) {
            PraxWindow& self = *static_cast<PraxWindow*>(context);
            PrKitPanelStyle style{
                .box = {.overflow = PrKitOverflow_Clip,
                    .place = {.width = prKitPercent(100), .height = prKitPercent(100)}},
                .background = PrKitBackground(self.look_.overlay ? PrKitBackground_None : PrKitBackground_App),
            };
            self.host_.build(self.kit_, prKitPanel(self.kit_, kPrLayoutNodeNone, {}, style));
        }, this);
    }
    lastTime_ = time;
    lap(kLayout);
    {
        HitchScope scope(&hitch_, Phase::Draw);
        prDrawListClear(list_);
        praxLayoutCompositorPlay(prUiCompositor(ui_), 0, list_);
        prTextureCacheTrim(textures_);
    }
    lap(kPlay);

    V2Slot slot;
    PrStatus status = PrStatus_Ok;
    if (gpu_) {
        // Prax's GPU renderer straight into the slot's IOSurface, as lib/studio's render() draws into a swap chain's
        // drawable: prepare, one pass over the target, render, submit. Then the wait: core must be told of the frame
        // only once its pixels are in the surface, so the commit waits for the command buffer's completion.
        HitchScope scope(&hitch_, Phase::Present);
        if (!side_.acquireGpu(w, h, slot, error)) return false;
        const PrGpuTexture target = targetFor(slot, error);
        if (target.id == 0) return false;
        lap(kAcquire);
        PrGpuCommands* commands = nullptr;
        if (!prGpuCommandsBegin(device_, nullptr, &commands)) {
            error = "tracer: prGpuCommandsBegin failed (the Metal device is lost)";
            return false;
        }
        PrDrawTarget drawn{.extent = PrUVec2{w, h},
            .format = PrPixelFormat(half_ ? PrPixelFormat_RgbaF16 : PrPixelFormat_Bgra8), .commands = commands,
            .beneath = nullptr};
        status = prDrawFramePrepare(drawFrame_, list_, &drawn);
        if (status != PrStatus_Ok) {
            prGpuCommandsCancel(commands);
            error = "tracer: prDrawFramePrepare failed (status " + std::to_string(int(status)) + ")";
            return false;
        }
        lap(kPrepare);
        const PrGpuSubresources all{};
        prGpuCommandsTextureBarrier(commands, target, all, PrGpuAccessFlag_Discard, PrGpuAccessFlag_ColorAttachment);
        PrGpuPassDesc pass = prGpuPassDescColor(target, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
        PrGpuPass* encoder = prGpuPassBegin(commands, &pass);
        prDrawFrameRender(drawFrame_, encoder, PrIVec2{0, 0});
        prGpuPassEnd(encoder);
        prGpuCommandsTextureBarrier(commands, target, all, PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_FragmentRead);
        gpuSeconds_.store(0);
        prGpuCommandsOnDone(commands, [](void* self, PrGpuOutcome, double seconds) {
            static_cast<PraxWindow*>(self)->gpuSeconds_.store(seconds);
        }, this);
        const PrGpuFence fence = prGpuCommandsSubmit(commands);
        lap(kEncode);
        prGpuDeviceWait(device_, fence);
        lap(kGpuWait);
        t[kGpuTime] = gpuSeconds_.load() * 1000.0;
        lastStats_ = prDrawFrameStats(drawFrame_);
        mark = nowMs();
    } else {
        if (!side_.acquire(w, h, slot, error)) return false;
        lap(kAcquire);
        HitchScope scope(&hitch_, Phase::Present);
        if (!rgba_) {
            for (std::uint32_t y = 0; y < h; ++y) std::memset(slot.bgra + std::size_t(y) * slot.stride, 0, std::size_t(w) * 4);
            lap(kClear);
            status = prDrawRendererRenderPixels(renderer_, list_, PrPixels{slot.bgra, slot.stride, PrUVec2{w, h}},
                                                PrPixelFormat_Bgra8);
            lap(kRender);
        } else {
            rgbaBuffer_.assign(std::size_t(w) * h * 4, 0);
            lap(kClear);
            status = prDrawRendererRenderPixels(renderer_, list_, PrPixels{rgbaBuffer_.data(), std::size_t(w) * 4, PrUVec2{w, h}},
                                                PrPixelFormat_Rgba8);
            lap(kRender);
            for (std::uint32_t y = 0; y < h; ++y) {
                const std::uint8_t* src = rgbaBuffer_.data() + std::size_t(y) * w * 4;
                std::uint8_t* dst = slot.bgra + std::size_t(y) * slot.stride;
                for (std::uint32_t x = 0; x < w; ++x, src += 4, dst += 4) {
                    dst[0] = src[2];
                    dst[1] = src[1];
                    dst[2] = src[0];
                    dst[3] = src[3];
                }
            }
            lap(kSwizzle);
        }
    }
    if (status != PrStatus_Ok) {
        error = "tracer: the render failed (status " + std::to_string(int(status)) + ")";
        return false;
    }
    // The frame's work so far, before any PNG: a PNG is the tracer's own, and in no frame's time.
    const double workBeforeCommit = nowMs() - tickAt;
    ++frames_;
    ++stepFrames_;
    const bool first = !firstDumped_;
    if (first) {
        firstDumped_ = true;
        dump("01-first-frame", slot);
    }
    const double beforeStep = nowMs();
    stepAfterFrame(slot, tickAt + workBeforeCommit);
    mark = nowMs();
    const double tracerOwn = mark - (tickAt + workBeforeCommit);
    (void)beforeStep;
    if (!side_.commit(slot, frame.number, scale, error)) return false;
    lap(kCommit);
    side_.commitParts(&t[kCommitExport], &t[kCommitSubmit], &t[kCommitBeat]);
    hitch_.end();
    const double committedAt = nowMs();
    t[kTotal] = (committedAt - tickAt) - tracerOwn;
    t[kInterval] = lastTickAt_ >= 0 ? tickAt - lastTickAt_ : 0;
    lastTickAt_ = tickAt;
    if (t[kTotal] > 5000) ++slowFrames_;
    if (!wantedNext_) ++notWanted_;
    wantedNext_ = windowWantsFrame(view_);
    if (syncChangedAt_ >= 0 && link_.stats().builds != buildsBefore) {
        syncToFrame_.add(committedAt - syncChangedAt_ - tracerOwn);
        syncChangedAt_ = -1;
    }
    auto& bucket = spreads_[step_];
    if (bucket.empty()) bucket.resize(kPhaseCount);
    for (int i = 0; i < kPhaseCount; ++i) {
        // The first frame is reported alone (time to first frame), not in the spreads.
        if (frames_ > 1) {
            bucket[std::size_t(i)].add(t[i]);
            all_[std::size_t(i)].add(t[i]);
        }
    }
    const Tab* tab = aiTab();
    say("frame %llu tick=%llu %ux%u@%.2f step=%s interval=%.2f begin=%.2f link=%.2f layout=%.2f play=%.2f acquire=%.2f "
        "clear=%.2f render=%.2f swizzle=%.2f prepare=%.2f encode=%.2f gpuwait=%.2f gputime=%.2f commit=%.2f "
        "(export=%.2f submit=%.2f beat=%.2f) total=%.2f wants=%d tabs=%zu entries=%zu outgoing=%zu open=%zu",
        static_cast<unsigned long long>(frames_), static_cast<unsigned long long>(frame.number), w, h, double(scale),
        stepName(step_), t[kInterval], t[kBegin], t[kLink], t[kLayout], t[kPlay], t[kAcquire], t[kClear], t[kRender],
        t[kSwizzle], t[kPrepare], t[kEncode], t[kGpuWait], t[kGpuTime], t[kCommit], t[kCommitExport], t[kCommitSubmit],
        t[kCommitBeat], t[kTotal], wantedNext_ ? 1 : 0,
        model_.tab_count(), tab != nullptr ? tab->transcript.size() : std::size_t(0), view_.outgoing.size(),
        tab != nullptr && host_.mirror.open(tab->id) != nullptr ? host_.mirror.open(tab->id)->text.size() : std::size_t(0));
    if (frames_ % 120 == 0) {
        double resident = 0, footprint = 0;
        memoryMb(&resident, &footprint);
        say("memory at frame %llu: resident=%.1f MB footprint=%.1f MB", static_cast<unsigned long long>(frames_),
            resident, footprint);
    }
    // What Prax's renderer did for the frame, now and then (it changes little from frame to frame).
    if (gpu_ && (frames_ <= 3 || frames_ % 120 == 0))
        say("gpu-stats frame %llu: passes=%u layer-passes=%u layers=%u layer-pixels=%llu kept-layers=%u draws=%u "
            "primitives=%u records=%u path-fills=%u upload-bytes=%llu layer-bytes=%llu",
            static_cast<unsigned long long>(frames_), lastStats_.passes, lastStats_.layerPasses, lastStats_.layers,
            static_cast<unsigned long long>(lastStats_.layerPixels), lastStats_.keptLayers, lastStats_.draws,
            lastStats_.primitives, lastStats_.records, lastStats_.pathFills,
            static_cast<unsigned long long>(lastStats_.uploadBytes), static_cast<unsigned long long>(lastStats_.layerBytes));
    if (first) {
        double resident = 0, footprint = 0;
        memoryMb(&resident, &footprint);
        say("first frame: committed %.2f ms after the child started (epoch-ms %lld); its work %.2f ms; memory "
            "resident=%.1f MB footprint=%.1f MB", committedAt - startedAt_, static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()),
            t[kTotal], resident, footprint);
    }
    for (const std::string& note : link_.takeNotes()) say("link: %s", note.c_str());
    return true;
}

// The scripted person watches the frame just drawn (still in its slot, not yet committed) and decides the next step.
void PraxWindow::stepAfterFrame(const V2Slot& slot, double drawnAt) {
    const Tab* tab = aiTab();
    const double waited = nowMs() - stepAt_;
    if (step_ != Step::Done && step_ != Step::Idle && step_ != Step::WaitReady && waited > 45000) {
        say("TIMEOUT in step %s after %.0f ms", stepName(step_), waited);
        dump(std::string("99-timeout-") + stepName(step_), slot);
        summary("timeout");
        enter(Step::Done);
        return;
    }
    switch (step_) {
        case Step::WaitReady:
            if (tab != nullptr && view_.promptOpen && host_.mirror.session(tab->id) != 0) {
                say("ready: AI tab '%s' shows session %llu, prompt open, %.2f ms after the child started",
                    tab->name.c_str(), static_cast<unsigned long long>(host_.mirror.session(tab->id)),
                    drawnAt - startedAt_);
                enter(Step::Settle);
            } else if (waited > 45000 && stepFrames_ % 600 == 0) {
                say("still waiting for an AI tab: tabs=%zu promptOpen=%d ready=%d", model_.tab_count(),
                    view_.promptOpen ? 1 : 0, side_.ready() ? 1 : 0);
            }
            break;
        case Step::Settle:
            // A second of frames with nothing changing: what an idle frame costs.
            if (stepFrames_ == 2) dump("02-ready", slot);
            if (stepFrames_ >= 60) enter(prompt_.empty() ? Step::Idle : Step::Typing);
            break;
        case Step::Typing:
            if (typed_ >= prompt_.size() && tab != nullptr && tab->draft == prompt_) {
                dump("03-typed", slot);
                enter(Step::Typed);
            } else if (typed_ >= prompt_.size() && stepFrames_ > prompt_.size() + 30) {
                say("the draft is not the prompt: draft='%s'", tab != nullptr ? tab->draft.c_str() : "(no tab)");
                dump("03-typed-mismatch", slot);
                enter(Step::Typed);
            }
            break;
        case Step::Typed:
            break;      // the next frame's start presses Command-Enter
        case Step::Entered:
            if (!view_.outgoing.empty()) {
                say("MEASURE enter-to-bubble: drawn %.2f ms after the key, in frame %llu (%llu frame(s) after the press)",
                    drawnAt - enterAt_, static_cast<unsigned long long>(frames_),
                    static_cast<unsigned long long>(frames_ - enterFrame_ + 1));
                dump("04-bubble", slot);
                enter(Step::Bubble);
            } else if (tab != nullptr && tab->transcript.size() > transcriptAtEnter_) {
                say("the person's entry showed with no sending bubble seen first");
                enter(Step::Bubble);
            }
            [[fallthrough]];
        case Step::Bubble:
            if (step_ == Step::Bubble && tab != nullptr) {
                for (std::size_t i = transcriptAtEnter_; i < tab->transcript.size(); ++i) {
                    if (tab->transcript[i].kind != EntryKind::Person) continue;
                    say("MEASURE enter-to-person-entry: drawn %.2f ms after the key (frame %llu); outgoing now %zu; "
                        "ack to shown %.2f ms",
                        drawnAt - enterAt_, static_cast<unsigned long long>(frames_), view_.outgoing.size(),
                        link_.stats().lastAckToShownMs);
                    dump("05-person-entry", slot);
                    enter(Step::Person);
                    break;
                }
            }
            break;
        case Step::Person:
        case Step::Growing: {
            if (tab == nullptr) break;
            const sync::SessionEntry* open = host_.mirror.open(tab->id);
            const bool closedReply = tab->transcript.size() > transcriptAtEnter_ + 1 &&
                tab->transcript.back().kind == EntryKind::AI && open == nullptr;
            if (open != nullptr && open->text.size() > grownTo_) {
                if (firstGrowAt_ < 0) {
                    firstGrowAt_ = drawnAt;
                    say("MEASURE enter-to-first-reply-text: drawn %.2f ms after the key (frame %llu), %zu bytes",
                        drawnAt - enterAt_, static_cast<unsigned long long>(frames_), open->text.size());
                    enter(Step::Growing);
                }
                // Three pictures of the reply as it grows: the first text, and two later.
                if (growDumps_ < 3 && (growDumps_ == 0 || open->text.size() >= grownTo_ + 120)) {
                    dump("06-reply-growing-" + std::to_string(++growDumps_), slot);
                    grownTo_ = open->text.size();
                }
            }
            if (step_ == Step::Growing) ++growFrames_;
            const sync::Activity* activity = host_.mirror.activity(tab->id);
            if (closedReply && (activity == nullptr || *activity == sync::Activity::Idle)) {
                completeAt_ = drawnAt;
                say("MEASURE enter-to-reply-complete: drawn %.2f ms after the key (frame %llu); reply %zu bytes",
                    drawnAt - enterAt_, static_cast<unsigned long long>(frames_), tab->transcript.back().text.size());
                if (firstGrowAt_ >= 0 && completeAt_ > firstGrowAt_)
                    say("MEASURE frames while the reply grew: %llu frames in %.2f ms = %.1f frames per second",
                        static_cast<unsigned long long>(growFrames_), completeAt_ - firstGrowAt_,
                        double(growFrames_) * 1000.0 / (completeAt_ - firstGrowAt_));
                enter(Step::Complete);
            }
            break;
        }
        case Step::Complete:
            // A few frames on, so that anything that settles after the turn (the cursor, the scroll) has.
            if (stepFrames_ >= 20) {
                dump("07-reply-complete", slot);
                enter(Step::Idle);
            }
            break;
        case Step::Idle:
            if (stepFrames_ == 119) dump("08-idle-end", slot);
            if (stepFrames_ >= 120) {
                summary(prompt_.empty() ? "no prompt was given: the window idled" : "the stated end was reached");
                enter(Step::Done);
            }
            break;
        case Step::Done:
            break;
    }
}

// Which fallback families the window's font set ended with, and what the system says of a few clusters: for the
// question of whether emoji and CJK drew.
void PraxWindow::fontProbe() {
    const std::uint32_t count = prFontSetFallbackCount(fonts_);
    for (std::uint32_t i = 0; i < count; ++i) {
        const PrFontFallbackFamily f = prFontSetFallbackFamily(fonts_, i);
        say("SUMMARY fonts: fallback family %u '%.*s' system=%d", i, int(f.family.size), f.family.data, f.system ? 1 : 0);
    }
    const struct { const char* what; const char* text; } samples[] = {
        {"Han U+65E5", "\xE6\x97\xA5"}, {"Han U+4E2D", "\xE4\xB8\xAD"}, {"CJK comma U+3001", "\xE3\x80\x81"},
        {"kana U+306E", "\xE3\x81\xAE"}, {"hangul U+D55C", "\xED\x95\x9C"}, {"emoji U+1F680", "\xF0\x9F\x9A\x80"},
    };
    for (const auto& sample : samples) {
        const bool added = prFontSetRequestFallback(fonts_, PrStringView{sample.text, std::strlen(sample.text)}, 0,
                                                    PrFontGeneric_SystemUi);
        say("SUMMARY fonts: %-18s CoreText: %s; Prax's font set took a new family for it now: %d", sample.what,
            coreTextFallback(sample.text).c_str(), added ? 1 : 0);
    }
}

void PraxWindow::summary(const char* why) {
    static bool written = false;
    if (written) return;
    written = true;
    say("SUMMARY (%s)", why);
    say("SUMMARY frames=%llu not-wanted-by-v1=%llu over-5s=%llu hitch-detector: frames=%llu over-8.3ms=%llu worst=%.2f ms",
        static_cast<unsigned long long>(frames_), static_cast<unsigned long long>(notWanted_),
        static_cast<unsigned long long>(slowFrames_), static_cast<unsigned long long>(hitch_.frames()),
        static_cast<unsigned long long>(hitch_.hitches()), hitch_.worst());
    for (int i = 0; i < kPhaseCount; ++i)
        say("SUMMARY all-frames-after-first %-9s %s", kPhaseNames[i], all_[std::size_t(i)].say().c_str());
    for (const auto& [step, spreads] : spreads_)
        for (int i = 0; i < kPhaseCount; ++i)
            if (i == kLayout || i == kRender || i == kTotal || i == kInterval || i == kBegin || i == kCommit ||
                i == kPrepare || i == kEncode || i == kGpuWait || i == kGpuTime || i == kCommitExport ||
                i == kCommitSubmit || i == kCommitBeat)
                say("SUMMARY step=%-10s %-9s %s", stepName(step), kPhaseNames[i], spreads[std::size_t(i)].say().c_str());
    say("SUMMARY sync-change-to-frame-committed ms: %s (changes=%llu)", syncToFrame_.say().c_str(),
        static_cast<unsigned long long>(syncChanges_));
    const auto& s = link_.stats();
    say("SUMMARY link: polls=%llu builds=%llu build-ms mean=%.3f worst=%.3f sends=%llu local=%llu refused=%zu",
        static_cast<unsigned long long>(s.polls), static_cast<unsigned long long>(s.builds),
        s.builds != 0 ? s.totalBuildMs / double(s.builds) : 0.0, s.worstBuildMs,
        static_cast<unsigned long long>(s.sends), static_cast<unsigned long long>(s.local), s.refused.size());
    for (const auto& [kind, count] : s.unmapped)
        say("SUMMARY link: v1 action with no v2 command: %s x%llu", kind.c_str(), static_cast<unsigned long long>(count));
    for (const auto& reason : s.refused) say("SUMMARY link: refused: %s", reason.c_str());
    say("SUMMARY input: events=%llu unknown-key-code=%llu key-sym-surrogate=%llu composition-updates=%llu "
        "composition-ends=%llu pointer=%llu scroll=%llu dropped(resize,focus)=%llu",
        static_cast<unsigned long long>(gaps_.events), static_cast<unsigned long long>(gaps_.unknownKeyCode),
        static_cast<unsigned long long>(gaps_.keySymOutsideBmp), static_cast<unsigned long long>(gaps_.compositionUpdates),
        static_cast<unsigned long long>(gaps_.compositionEnds), static_cast<unsigned long long>(gaps_.pointerEvents),
        static_cast<unsigned long long>(gaps_.scrollEvents), static_cast<unsigned long long>(gaps_.dropped));
    fontProbe();
    double resident = 0, footprint = 0;
    memoryMb(&resident, &footprint);
    say("SUMMARY memory resident=%.1f MB footprint=%.1f MB", resident, footprint);
    say("SUMMARY view: problem='%s' status='%s' connecting=%d promptOpen=%d", view_.problem.c_str(),
        view_.status.c_str(), view_.connecting ? 1 : 0, view_.promptOpen ? 1 : 0);
    if (std::FILE* done = std::fopen((out_ + "/DONE").c_str(), "w")) {
        std::fprintf(done, "%s\n", why);
        std::fclose(done);
    }
}

} // namespace

WindowApp* makePraxWindow(V2Side& side) {
    return new PraxWindow(side);
}

} // namespace tracer
