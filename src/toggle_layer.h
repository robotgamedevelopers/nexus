// The Linux and Windows overlays' hotkey zoom and fade. A Wayland client neither sizes the fullscreen surface nor sets its
// opacity. Studio's overlay root is a transparent panel: composite its whole subtree, including the window fill,
// as one layer. A new round builds the panel afresh, so a fully shown window needs no layer or style change.
#pragma once

#include "toggle_motion.h"

#include "pr/geom.h"
#include "pr/layout_frame.h"

namespace nexus {

// Prax on Windows applies the native opacity to the whole HWND, including the backdrop (main.cpp applyLook).
// Scale the content without resizing the HWND or its swap chain, and never multiply its alpha a second time.
inline ToggleLook windowsToggleLayer(ToggleLook look) {
    return {1, look.scale};
}

inline void applyToggleLayer(PrLayoutTree* tree, PrLayoutNode root, ToggleLook look) {
    if (look == ToggleLook{}) return;
    auto style = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, root));
    auto& group = style.groups[PrLayoutGroup_Effect];
    auto effect = prLayoutEffectStyleRecord(tree, group);
    effect.opacity = static_cast<float>(look.alpha);
    const float scale = static_cast<float>(look.scale);
    // Prax's default transform origin is the centre of the border box.
    effect.transform = prLayoutTransformFromAffine2(prAffine2Scale({scale, scale}));
    group = prLayoutEffectStyleIntern(tree, &effect);
    prLayoutTreeFrameSetStyle(tree, root, prLayoutStyleIntern(tree, &style));
}

} // namespace nexus
