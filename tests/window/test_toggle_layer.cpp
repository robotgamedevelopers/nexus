// Linux and Windows composite the overlay's hotkey motion inside a transparent Studio panel. Build consecutive rounds in
// one real layout tree, without fonts, a GPU, a desktop or a clock.
#include "toggle_layer.h"
#include "pr/layout_scene.h"

#include <cstdio>

namespace {

int failures = 0;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); ++failures; } } while (false)

void round(PrLayoutTree* tree, nexus::ToggleLook look, float alpha, float scale) {
    prLayoutTreeBeginFrame(tree);
    auto box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_Flex;
    box.width = box.height = prLayoutLengthPercent(100);
    auto style = prLayoutStyleDefault();
    style.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
    const auto panel = prLayoutStyleIntern(tree, &style);
    const auto root = prLayoutTreeFrameElement(tree, kPrLayoutNodeNone, 1, panel);
    auto fill = prLayoutDecorationStyleDefault();
    fill.background = prColor16FromColor({1, 0, 0, 1});
    style.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(tree, &fill);
    prLayoutTreeFrameElement(tree, root, 2, prLayoutStyleIntern(tree, &style));
    nexus::applyToggleLayer(tree, root, look);
    const auto drawn = prLayoutTreeFrameStyle(tree, root);
    if (alpha == 1 && scale == 1) CHECK(drawn == panel);
    const auto record = prLayoutStyleRecord(tree, drawn);
    CHECK(record.groups[PrLayoutGroup_Box] == style.groups[PrLayoutGroup_Box]);
    const auto fx = prLayoutEffectStyleRecord(tree, record.groups[PrLayoutGroup_Effect]);
    CHECK(fx.opacity == alpha);
    CHECK(prLayoutLengthResolve(tree, fx.originX, prLayoutUnitFromPx(800)) == prLayoutUnitFromPx(400));
    CHECK(prLayoutLengthResolve(tree, fx.originY, prLayoutUnitFromPx(600)) == prLayoutUnitFromPx(300));
    const auto matrix = prLayoutTransformResolve(&fx.transform, {800, 600});
    CHECK(matrix.m[0][0] == scale && matrix.m[1][1] == scale);
    const PrLayoutRoot viewport{root, {prLayoutUnitFromPx(800), prLayoutUnitFromPx(600)}};
    prLayoutTreeLayout(tree, &viewport, 1);
    const auto* scene = prLayoutTreeScene(tree);
    CHECK(prLayoutSceneCanvasColor(scene).a == 0);
    if (alpha > 0 && (alpha < 1 || scale < 1)) CHECK(prLayoutSceneHasLayer(scene, root));
    prLayoutSceneRelease(scene);
}

} // namespace

int main() {
    const PrLayoutTreeDesc desc{};
    auto* tree = prLayoutTreeCreate(&desc);
    nexus::ToggleMotion motion;
    const nexus::ToggleTiming timing{1, 1, 0.8};
    CHECK(motion.show(true, false, 0, timing) == nexus::ToggleShow::Veil);
    round(tree, motion.look(), 0, 0.8f);
    motion.revealed(0);
    round(tree, motion.frame(0.5).look, 0.875f, 0.975f);
    round(tree, motion.frame(1).look, 1, 1);
    CHECK(motion.hide(true, true, 1, timing));
    round(tree, motion.frame(1.5).look, 0.125f, 0.825f);
    CHECK(motion.show(true, true, 1.5, timing) == nexus::ToggleShow::Reverse);
    round(tree, motion.look(), 0.125f, 0.825f);
    round(tree, motion.frame(3).look, 1, 1);
    CHECK(!motion.hide(false, true, 3, timing));
    CHECK(motion.show(false, false, 4, timing) == nexus::ToggleShow::Veil);
    round(tree, motion.revealed(4), 1, 1);
    // Windows applies opacity to the HWND. The Prax layer zooms about the same centre, always at full alpha.
    CHECK(motion.hide(true, true, 5, timing));
    const auto half = motion.frame(5.5).look;
    CHECK(half.alpha == 0.125);
    round(tree, nexus::windowsToggleLayer(half), 1, 0.825f);
    CHECK(motion.show(false, true, 5.5, timing) == nexus::ToggleShow::Reverse);
    round(tree, nexus::windowsToggleLayer(motion.look()), 1, 1);
    CHECK(motion.hide(true, true, 6, timing));
    CHECK(motion.frame(7).orderOut);
    CHECK(motion.show(true, false, 8, timing) == nexus::ToggleShow::Veil);
    round(tree, nexus::windowsToggleLayer(motion.look()), 1, 0.8f);
    motion.revealed(8);
    const auto showing = motion.frame(8.5).look;
    CHECK(showing.alpha == 0.875);
    round(tree, nexus::windowsToggleLayer(showing), 1, 0.975f);
    round(tree, nexus::windowsToggleLayer(motion.frame(9).look), 1, 1);
    prLayoutTreeDestroy(tree);
    return failures != 0;
}
