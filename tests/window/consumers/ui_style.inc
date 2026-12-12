// Non-default metrics must reach the native window, type faces and rendered geometry.
void uiStyleHeader();
void uiStyleHighlights();
void uiStyleSwatches();
void uiStyleAccountMenu();
void uiStyleTranscript();
void uiStyleConsumers() {
    uiStyleHeader();
    uiStyleHighlights();
    uiStyleSwatches();
    uiStyleAccountMenu();
    uiStyleTranscript();
    Harness h;
    auto& u = h.view.windowApp.surface.ui;
    u.window_width = 920;
    u.window_height = 596;
    const auto extent = initialWindowExtent(u);
    CHECK(extent.x == 920 && extent.y == 596);
    u.overlay_show_seconds = .5f;
    u.overlay_hide_seconds = .25f;
    u.overlay_scale_from = .875f;
    const auto timing = overlayTiming(u);
    CHECK(toggleShowLook(timing, 0).scale == .875);
    CHECK(toggleShowLook(timing, .25).alpha == .875);
    CHECK(toggleHideLook(timing, .125).alpha == .125);

    u.zoom_step = .25f;
    u.zoom_min = .75f;
    u.zoom_max = 1.5f;
    u.default_zoom_desktop = 1.25f;
    u.default_zoom_mobile = .75f;
    CHECK(u.defaultSteps(false) == 1 && u.defaultSteps(true) == -1);
    CHECK(u.scale(-10) == .75f && u.scale(10) == 1.5f);
    u.dashboard_retry_seconds = 23;
    u.terminal_size = 2 * style::kTerminalSize;
    u.body_size = 30;
    u.line_pitch = 42;
    u.title_scale = 1.5f;
    u.heading_scale = 1.25f;
    u.heading_weight = 600;
    u.normal_weight = 500;
    u.letter_spacing = 1.25f;
    u.label_size = 18;
    u.small_line_height = 1.5f;
    u.meta_size = 16;
    u.meta_line_height = 1.25f;
    u.tool_size = 20;
    u.tool_pitch = 26;
    u.display_line_height = 1.75f;
    h.frame(); h.frame();
    CHECK(h.board.retrySeconds == 23);
    CHECK(h.terminals.scale == 2);
    const auto& types = h.kit->theme.types;
    CHECK(types[PrKitTextRole_Body].size == 30 && types[PrKitTextRole_Body].lineHeight == 42);
    CHECK(types[PrKitTextRole_Body].weight == 500 && types[PrKitTextRole_Body].letterSpacing == 1.25f);
    CHECK(types[PrKitTextRole_Title].size == 45 && types[PrKitTextRole_Heading].size == 37.5f);
    CHECK(types[PrKitTextRole_Heading].weight == 600);
    CHECK(types[PrKitTextRole_BodySmall].size == 18 && types[PrKitTextRole_BodySmall].lineHeight == 27);
    CHECK(types[PrKitTextRole_Meta].size == 16 && types[PrKitTextRole_Meta].lineHeight == 20);
    CHECK(types[PrKitTextRole_Mono].size == 20 && types[PrKitTextRole_Mono].lineHeight == 26);
    CHECK(types[PrKitTextRole_Display].lineHeight == types[PrKitTextRole_Display].size * 1.75f);

    h.type("Wide iii");
    h.frame();
    h.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft);
    const auto width = [&] {
        h.frame();
        const auto r = h.bounds(prLayoutNodeNextSibling(h.tree, h.view.prompt));
        return r.right - r.left;
    };
    u.insertion_caret_width = 5;
    CHECK(near(width(), 5));
    u.insertion_caret_min_width = 7;
    CHECK(near(width(), 7));

    // A selected range pulses about the midpoint of the floor and peak.
    h.key(PrAppKey('A'), PrAppKeyCode_KeyA, style::kCommand);
    h.preferences.reducedMotion = true;  // steady crest
    h.display.headroom = h.display.potentialHeadroom = 1;
    u.selection_opacity = .75f;
    u.selection_pulse_amplitude = 0;
    u.caret_floor = .125f;
    const auto selection = [&] {
        h.frame(); h.frame();
        const auto paint = promptPaint(h);
        for (const auto& mark : paint.highlights)
            if (mark.background.a) return prColorFromColor16(mark.background);
        return PrColor{};
    };
    const auto soft = selection();
    CHECK(std::abs(soft.a - .75f) < .002f);
    u.caret_floor = .5f;
    const auto brighter = selection();
    CHECK(brighter.r > soft.r);
    u.selection_pulse_amplitude = 1;
    CHECK(selection().r > brighter.r);
}

void uiStyleHeader() {
    Harness h(aisNamed(18), true, true);
    auto& u = h.view.windowApp.surface.ui;
    h.view.calendar = {5, 27, 11, 2026, 10, 45, 0, true};
    h.view.headerNotch = {440, 0, 560, 38};
    h.frame(); h.frame();  // let the calendar context refresh before applying the custom metrics
    u.notch_margin = 20;
    u.clock_size = 19;
    u.clock_margin_right = 15;
    u.clock_margin_left = 7;
    u.clock_offset_y = 3;
    u.strip_border_height = 4;
    u.tab_divider_height = 5;
    h.frame(); h.frame();
    CHECK(near(h.bounds(h.view.headerTabs).right, 420));
    CHECK(near(h.view.headerHeight, std::max(38.f, h.look.tabs.height + 4) + 5));
    const auto clock = h.findText(h.window(), "Fri 27 Nov 10:45 AM");
    CHECK(clock != kPrLayoutNodeNone && h.view.clockFont);
    if (clock && h.view.clockFont) {
        CHECK(prTextFontStyle(h.view.clockFont.get()).size == 19);
        const auto node = prLayoutNodeParent(h.tree, clock);
        const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, node));
        const auto box = prLayoutBoxStyleRecord(h.tree, record.groups[PrLayoutGroup_Box]);
        CHECK(box.margin[PrRectSide_Left].bits == prLayoutLengthPx(7).bits);
        CHECK(box.margin[PrRectSide_Right].bits == prLayoutLengthPx(15).bits);
        CHECK(box.margin[PrRectSide_Top].bits == prLayoutLengthPx(3).bits);
    }
    u.notch_min_lane_width = 500;
    h.frame(); h.frame();
    CHECK(h.bounds(h.view.headerTabs).top >= 38);
}

// Sample a selected tab at a fixed phase and flash age, on SDR and HDR.
void uiStyleHighlights() {
    Harness h = withSprint();
    auto& u = h.view.windowApp.surface.ui;
    u.highlight_hdr_floor = u.highlight_hdr_pulse = u.highlight_hdr_flash = 0;
    u.highlight_sdr_pulse = u.highlight_sdr_flash = 0;
    const auto sample = [&](double now) {
        h.time = now - 1.0 / 60;
        h.view.tabEnergyTime = now;
        h.frame();
        return fillOf(h, h.tabs().front());
    };
    h.display.headroom = h.display.potentialHeadroom = 1;
    const double quarter = h.look.transcriptStyle.highlightSeconds / 4;
    const float steady = sample(quarter).a;
    u.highlight_sdr_pulse = .25f;
    CHECK(sample(quarter).a > steady);
    u.highlight_sdr_pulse = 0;
    u.highlight_sdr_flash = .25f;
    CHECK(sample(quarter).a > steady);
    h.display.headroom = h.display.potentialHeadroom = 4;
    const float blue = sample(quarter * 4).b;
    for (auto* gain : {&u.highlight_hdr_floor, &u.highlight_hdr_pulse, &u.highlight_hdr_flash}) {
        *gain = .25f;
        CHECK(sample(quarter * 4).b > blue);
        *gain = 0;
    }
}

// The red cursor and a highlighted table cell have independent OKLCH settings.
// Compare against a separately converted swatch so switching two channels fails.
void uiStyleSwatches() {
    auto matches = [](PrColor actual, double lightness, double chroma, double hue) {
        const double lch[] = {lightness, chroma, hue};
        double srgb[3]{};
        prColorConvert(PrColorSpace_Oklch, PrColorSpace_Srgb, lch, srgb);
        return std::abs(actual.r - srgb[0]) < .002 && std::abs(actual.g - srgb[1]) < .002 &&
               std::abs(actual.b - srgb[2]) < .002 && actual.a == 1;
    };
    GlowWindow broken(1, 0, [](Harness& h) {
        auto& u = h.view.windowApp.surface.ui;
        u.cursor_down_lightness = .72f;
        u.cursor_down_chroma = .08f;
        u.cursor_down_hue = 120;
    }, CursorState::Down);
    CHECK(matches(fillOf(broken.h, broken.h.entries().back()), .72, .08, 120));

    Harness h;
    auto& u = h.view.windowApp.surface.ui;
    u.cursor_busy_bright_lightness = .55f;
    u.cursor_busy_bright_chroma = .08f;
    u.cursor_busy_bright_hue = 50;
    u.table_corner_radius = 11;
    u.table_highlight_radius = 4;
    u.table_highlight_padding = 9;
    h.model.append(0, Entry{EntryKind::AI, "| Item | Status |\n| --- | --- |\n| ==marked== | ready |"});
    for (int i = 0; i < 3; ++i) h.frame();
    const auto leaf = h.findText(h.window(), "marked");
    CHECK(leaf != kPrLayoutNodeNone);
    if (!leaf) return;
    const auto chip = prLayoutNodeParent(h.tree, leaf);
    CHECK(matches(fillOf(h, chip), .55, .08, 50));
    const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, chip));
    const auto box = prLayoutBoxStyleRecord(h.tree, record.groups[PrLayoutGroup_Box]);
    CHECK(box.padding[PrRectSide_Left].bits == prLayoutLengthPx(9).bits);
    CHECK(box.padding[PrRectSide_Right].bits == prLayoutLengthPx(9).bits);
    const auto paint = prLayoutDecorationStyleRecord(h.tree, record.groups[PrLayoutGroup_Decoration]);
    CHECK(paint.radii[0].bits == prLayoutLengthPx(4).bits);
    const auto cell = prLayoutNodeParent(h.tree, prLayoutNodeParent(h.tree, chip));
    const auto style = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, cell));
    const auto outer = prLayoutDecorationStyleRecord(h.tree, style.groups[PrLayoutGroup_Decoration]);
    CHECK(outer.radii[6].bits == prLayoutLengthPx(11).bits);
}

// The fork can put the account picker under the active tab instead of in a modal.
void uiStyleAccountMenu() {
    Harness h;
    h.view.accountCaption = [] { return "Test"; };
    h.view.accountPicker = AccountPicker{h.active().id, 1, {{"a", "One"}, {"b", "Two"}}, 0, "a", "a"};
    h.frame(); h.frame();
    auto& app = h.view.windowApp;
    app.centeredAccounts = false;
    app.surface.items.reset();
    app.panels = {Panel::Transcript, Panel::Account, Panel::Prompt};
    auto& u = app.surface.ui;
    u.account_row_extra_height = 17;
    u.account_anchor_extra_height = 9;
    u.account_chevron_scale = .5f;
    u.meta_size = 20;
    h.frame(); h.frame();
    const auto anchor = h.view.accountAnchor;
    CHECK(anchor && h.view.accountRows.size() == 2);
    if (!anchor || h.view.accountRows.size() != 2) return;
    const auto box = [&](PrLayoutNode n) {
        const auto s = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, n));
        return prLayoutBoxStyleRecord(h.tree, s.groups[PrLayoutGroup_Box]);
    };
    CHECK(box(anchor).height.bits == prLayoutLengthPx(h.kit->theme.types[PrKitTextRole_Meta].lineHeight + 9).bits);
    CHECK(box(h.view.accountRows.front()).height.bits == prLayoutLengthPx(u.line_pitch + 17).bits);
    CHECK(box(prLayoutNodeLastChild(h.tree, anchor)).width.bits == prLayoutLengthPx(10).bits);
}

void uiStyleTranscript() {
    Harness h;
    auto& u = h.view.windowApp.surface.ui;
    u.transcript_selection_opacity = .375f;
    h.model.append(0, {EntryKind::AI, "first paragraph\n\nsecond paragraph"});
    h.frame(); h.frame();
    FrameHost host;
    host.ui = h.ui; host.view = &h.view; host.model = &h.model;
    const auto first = h.findText(h.window(), "first paragraph");
    const auto second = h.findText(h.window(), "second paragraph");
    CHECK(first && second);
    if (!first || !second) return;
    const auto a = h.bounds(first), b = h.bounds(second);
    CHECK(host.event(pointerEvent(PrAppEventKind_PointerDown, {a.left + .1f, (a.top + a.bottom) / 2})));
    CHECK(host.event(pointerEvent(PrAppEventKind_PointerMove, {b.right - .1f, (b.top + b.bottom) / 2})));
    CHECK(host.event(pointerEvent(PrAppEventKind_PointerUp, {b.right - .1f, (b.top + b.bottom) / 2})));
    h.frame();
    PrLayoutHighlight mark{};
    CHECK(prLayoutNodeHighlights(h.tree, h.findText(h.window(), "first paragraph"), &mark, 1) == 1);
    CHECK(prColorFromColor16(mark.background).a == .375f);

    Harness page;
    for (int i = 0; i < 40; ++i)
        page.model.append(0, Entry{EntryKind::AI, "line " + std::to_string(i)});
    page.frame(); page.frame();
    page.view.windowApp.surface.ui.scroll_page_fraction = .5f;
    page.key(PrAppKey_Up, PrAppKeyCode_ArrowUp, PrAppModifierFlag_Control);
    page.key(PrAppKey_PageDown, PrAppKeyCode_PageDown);
    PrLayoutScrollInfo info{};
    CHECK(prLayoutNodeScrollInfo(page.tree, page.view.transcript, &info));
    CHECK(info.portExtent.y.raw > 0 && info.offset.y.raw - info.range.top.raw == info.portExtent.y.raw / 2);
}
