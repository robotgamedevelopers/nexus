// The window's offscreen frame: the same tree the window builds (view.h buildWindow), laid out and painted without a
// window or a GPU, and written to a PNG. `nexus --screenshot` on the desktop (main.cpp) and its iOS counterpart
// (tests/ios/state_shot.cpp) both draw through it, so a frame of a state file is drawn one way everywhere.
//
// The frame is the compositor's (ui_compositor.h), recorded as Prax's compositor records one for a screenshot
// (prLayoutCompositorPlay), and rendered on the CPU.

#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "pr/app_display.h"
#include "pr/font_set.h"
#include "pr/kit.h"
#include "pr/ui.h"

#include "view.h"

namespace nexus {

// Writes `bytes`, premultiplied RGBA8 of `size` px row by row (OffscreenFrame::pixels), to `path` as a PNG; `bytes` is
// made straight alpha in place. False, having printed why on stderr, if it could not.
bool writePng(std::vector<uint8_t>& bytes, PrUVec2 size, const char* path);

class OffscreenFrame {
public:
    // The window at `extent` px for a display of `ratio`. `seeThrough` draws it as the overlay is drawn (style.h);
    // otherwise opaque, since an offscreen frame has nothing behind it to show through.
    OffscreenFrame(View& view, PrFontSet* fonts, PrVec2 extent, float ratio, bool seeThrough);
    ~OffscreenFrame();
    OffscreenFrame(const OffscreenFrame&) = delete;
    OffscreenFrame& operator=(const OffscreenFrame&) = delete;

    PrKit* kit() const { return kit_; }
    PrUi* ui() const { return ui_; }

    // One frame at the next 60 Hz time from 1000 s, made-up time: `before` runs ahead of the tree's rounds (the sprint
    // board's page frame), `after` once they end.
    void frame(const std::function<void(double, const PrAppDisplay&)>& before = {},
        const std::function<void()>& after = {});

    // Renders the last frame on the CPU and writes it to `path` as a PNG, over coloured stripes with `stripes` (in
    // place of the screen behind a see-through overlay). False, having printed why on stderr, if it could not.
    bool write(const char* path, bool stripes);

    // Renders the last frame on the CPU into `rgba`: premultiplied RGBA8, the extent times the ratio, row by row. False,
    // having printed why on stderr, if it could not.
    bool pixels(std::vector<uint8_t>& rgba, bool stripes);

    // As pixels, in extended-range half floats (RGBA, premultiplied, encoded extended sRGB: values above 1 are brighter
    // than SDR white), 8 bytes a pixel. Only a frame drawn with headroom (setHeadroom) has any.
    bool pixelsHdr(std::vector<uint8_t>& rgbaF16, bool stripes);

    // One frame at `time`, made-up time of the caller's choosing, `delta` after the last (the scanner is a function of
    // time, so a frame is the same however it is reached). For frame-by-frame renders at any rate.
    void frameAt(double time, double delta);

    // The display's headroom (app_display.h), as an XDR display gives it: the window draws its scanner brighter with it.
    void setHeadroom(float headroom) { display_.headroom = display_.potentialHeadroom = headroom; }

    // Builds the window under a panel that fills the viewport and paints nothing, as the live overlay's studio window
    // does over its transparent backdrop (Prax studio_window.cpp build), rather than as the tree's root: so that what
    // is drawn on the window part (the toggle's zoom and fade, View::toggleLook) is drawn as the live window draws it.
    void setUnderPanel(bool under) { underPanel_ = under; }

private:
    bool render(std::vector<uint8_t>& bytes, bool stripes, PrPixelFormat format, size_t pixelBytes);
    View& view_;
    PrFontSet* fonts_;
    PrVec2 extent_;
    float ratio_;
    PrTextShaper* shaper_ = nullptr;
    // The memory device the CPU renderer draws on, and the texture cache on it that the tree's images (the help sheet's
    // banner, a reply's picture) draw from. It has no task pool, so a texture is made inside the paint that first asks
    // for it, and the frame shows the image: a tree with no cache draws no image at all.
    PrGpuDevice* device_ = nullptr;
    PrTextureCache* textures_ = nullptr;
    PrLayoutTree* tree_ = nullptr;
    PrUi* ui_ = nullptr;
    PrKit* kit_ = nullptr;
    PrAppDisplay display_{};
    int frames_ = 0;
    bool underPanel_ = false;
};

} // namespace nexus
