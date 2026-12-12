// A live style change must reach the laid-out nodes, including the font roles
// rebuilt for a new tab strip or a new message card.
void presentationConsumers() {
    Harness h;
    auto& surface = h.view.windowApp.surface;
    auto& prompt = surface.prompt;
    prompt.width = 76;
    prompt.fill = 0x4c2030;
    prompt.radius = 7;
    prompt.border = 0x29cc65;
    prompt.caretHeight = 20;
    prompt.caretAspect = 0.4f;
    prompt.caretRadius = 2;
    h.preferences.reducedMotion = true;
    surface.tabs.selectedFill = 0x00ff00;
    surface.tabs.selectedOpacity = 0.25f;
    surface.tabs.selectedRadius = 5;
    surface.tabs.tabHeight = 38;
    surface.tabs.selectedWeight = 600;
    surface.tabs.weight = 300;
    surface.tabs.ink = 0x336699;
    surface.tabs.selectedInk = 0xfefead;
    auto& card = h.view.windowApp.messageCard;
    card.textSize = 37;
    card.emailWeight = 800;
    card.unselectedWeight = 500;
    h.frame();
    h.frame();
    const auto decoration = [&](PrLayoutNode node) {
        auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, node));
        return prLayoutDecorationStyleRecord(h.tree, record.groups[PrLayoutGroup_Decoration]);
    };
    const float scale = style::textScale(h.look.textSteps);
    const auto box = h.view.promptBox;
    const auto rect = h.bounds(box);
    const auto window = h.bounds(prLayoutNodeParent(h.tree, h.view.transcript));
    CHECK(near(rect.right - rect.left, (window.right - window.left) * 0.76f));
    CHECK(colorMatches(fillOf(h, box), prompt.fill));
    CHECK(colorMatches(borderOf(h, box, PrRectSide_Left), prompt.border));
    CHECK(decoration(box).radii[0].bits == prLayoutLengthPx(7 * scale).bits);
    const auto caret = prLayoutNodeNextSibling(h.tree, h.view.prompt);
    CHECK(caret != kPrLayoutNodeNone);
    if (caret != kPrLayoutNodeNone) {
        const auto r = h.bounds(caret);
        CHECK(near(r.right - r.left, 8 * scale));
        CHECK(near(r.bottom - r.top, 20 * scale));
        CHECK(decoration(caret).radii[0].bits == prLayoutLengthPx(2 * scale).bits);
    }
    const auto& types = h.kit->theme.types;
    CHECK(types[PrKitTextRole_Display].size == 37 * scale);
    CHECK(types[PrKitTextRole_Strong].weight == 800);
    CHECK(types[PrKitTextRole_Caption].weight == 500);
    CHECK(types[PrKitTextRole_MonoStrong].weight == 600);
    CHECK(types[PrKitTextRole_MonoNum].weight == 300);
    const auto tabs = h.tabs();
    CHECK(tabs.size() >= 2);
    if (tabs.size() >= 2) {
        const auto fill = fillOf(h, tabs[0]);
        CHECK(fill.r == 0 && fill.g == 1 && fill.b == 0 && fill.a == 0.25f);
        CHECK(decoration(tabs[0]).radii[0].bits == prLayoutLengthPx(5 * scale).bits);
        const auto r = h.bounds(tabs[0]);
        CHECK(near(r.bottom - r.top, 38 * scale));
        for (std::size_t i = 0; i < 2; ++i) {
            const auto title = prLayoutNodeFirstChild(h.tree, tabs[i]);
            CHECK(title != kPrLayoutNodeNone);
            if (title != kPrLayoutNodeNone)
                CHECK(colorMatches(prColorFromColor16(inkOf(h, title)), i == 0 ? surface.tabs.selectedInk : surface.tabs.ink));
        }
    }

    auto& menu = surface.accountMenu;
    menu.rowHeight = 54;
    menu.gap = 9;
    menu.paddingX = 12;
    menu.maxWidthEm = 14;
    const auto layout = layoutAccountMenu({10, 10, 100, 50}, 2, 400, 16, 800, menu);
    CHECK(layout.menu.top == 59);
    CHECK(layout.menu.bottom == 167);
    CHECK(layout.menu.width() == 224);
    CHECK(layout.textMax == 200);

    // The selection and connecting label use the caret timing settings.
    // The insertion lamp itself follows the scanner instead.
    Harness pulse = withSprint();
    pulse.board.page = false;
    pulse.view.connecting = true;
    pulse.display.headroom = pulse.display.potentialHeadroom = 4;
    auto& timing = pulse.view.windowApp.surface.prompt;
    // A generated curve takes precedence over the native hold and fall settings.
    timing.caretCurve.clear();
    timing.caretSeconds = 4;
    timing.caretHold = 0.5f;
    timing.caretFallRatio = 2;
    timing.caretPeak = 2;
    const auto red = [&](double time) {
        pulse.time = time - 2.0 / 60;
        pulse.frame();
        pulse.frame();
        const auto leaf = pulse.findText(pulse.window(), "Connecting to nexus");
        CHECK(leaf != kPrLayoutNodeNone);
        if (leaf == kPrLayoutNodeNone) return 0.f;
        return prColorFromColor16(inkOf(pulse, prLayoutNodeParent(pulse.tree, leaf))).r;
    };
    const float high = red(1);
    CHECK(high > 1 && high == red(1.4));
    CHECK(red(2.5) < high);
    const float low = red(3.6);
    CHECK(low == red(3.9));
    timing.caretPeak = 1;
    CHECK(red(5) < high);
}
