// A lib/ui context for a tree that no window presents: the offscreen frame (offscreen.h), the font prefetch, a terminal's
// launch measure, and the tests' windows. Prax's lib/ui commits each frame's scene to a compositor (pr/ui.h PrUiDesc),
// which the live window's is (Prax's studio window makes it); here each context has one of its own, with no thread and
// no presenting, whose frame a caller that wants the pixels records (prLayoutCompositorPlay).

#pragma once

#include "pr/draw_list.h"
#include "pr/layout_compositor.h"
#include "pr/ui.h"
#include "prax_compat.h"

namespace nexus {

// The context over `tree` and a compositor of its own, on `now` (milliseconds, with `context`), or a clock that stays
// at zero for none. destroyUi frees both.
inline PrUi* createUi(PrLayoutTree* tree, PrLayoutClockFn now = nullptr, void* context = nullptr) {
    PrLayoutCompositorDesc desc{.context = context,
        .now = now != nullptr ? now : +[](void*) { return 0.0; },
        .present = nullptr, .wantFrame = nullptr, .interval = 0, .canvasFilled = false};
    PrUiDesc ui{.tree = tree, .compositor = prLayoutCompositorCreate(&desc)};
    return prUiCreate(&ui);
}

// Makes the compositor's frame of what the last prUiFrame committed and drops it, as the window draws one after each of
// its frames (Prax's studio window, renderFrame): a compositor wants a frame (PrAppOutput::wantsFrame) until it has made
// one of each change. For a host that reads prUiOutput but shows nothing.
inline void presentUi(PrUi* ui) {
    PrDrawList* list = prDrawListCreate();
    praxLayoutCompositorPlay(prUiCompositor(ui), 0, list);
    prDrawListRelease(list);
}

// Frees a context that createUi made, and then its compositor.
inline void destroyUi(PrUi* ui) {
    PrLayoutCompositor* compositor = ui != nullptr ? prUiCompositor(ui) : nullptr;
    prUiDestroy(ui);
    prLayoutCompositorDestroy(compositor);
}

} // namespace nexus
