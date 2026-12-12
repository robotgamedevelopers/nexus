// These settings reach both native hosts and the frame renderer. Exercise the
// choices made before native calls without opening a window or reading a clock.
void platformOptionConsumers() {
    Harness h;
    auto& f = h.view.windowApp.surface.flags;
    for (int mask = 0; mask < 16; ++mask) {
        f.overlay_blur = mask & 1;
        f.overlay_accessory = mask & 2;
        f.foreground_priority = mask & 4;
        f.protect_overlay_focus = mask & 8;
        const auto overlay = desktopSettings(f, true);
        CHECK(overlay.backdrop == (f.overlay_blur ? PrAppWindowBackdrop_Blur : PrAppWindowBackdrop_Transparent));
        CHECK(overlay.accessory == f.overlay_accessory);
        CHECK(overlay.foregroundPriority == f.foreground_priority);
        CHECK(overlay.protectFocus == f.protect_overlay_focus);
        const auto window = desktopSettings(f, false);
        CHECK(window.backdrop == PrAppWindowBackdrop_Opaque && !window.accessory && !window.protectFocus);
        CHECK(window.foregroundPriority == f.foreground_priority);
    }
    int samples = 0;
    for (bool on : {false, true}) {
        f.performance_recording = on;
        recordIfEnabled(f, [&] { ++samples; });
        CHECK(samples == int(on));
        f.dashboard_background_updates = on;
        h.frame();
        CHECK(h.board.backgroundUpdates == on);
    }
    for (int mask = 0; mask < 8; ++mask) {
        f.mobile_top_dialogs = mask & 1;
        f.mobile_full_width_replies = mask & 2;
        f.mobile_tap_ends_editing = mask & 4;
        applyMobileSettings(h.view);
        CHECK(h.view.dialogsAtTop == bool(mask & 1));
        h.view.idiom = "desktop";
        CHECK(!h.view.fullWidthMessages());
        for (const auto* idiom : {"phone", "pad"}) {
            h.view.idiom = idiom;
            CHECK(h.view.fullWidthMessages() == bool(mask & 2));
        }
        CHECK(h.view.tapEndsEditing == bool(mask & 4));
    }
}

void themeOptionConsumers() {
    Harness h;
    UiColors c;
    c.background = 0x172839;
    c.palette["accent"] = 0x1337ffffu;
    c.control_hover = 0x550011;
    c.control_divider = 0x003311;
    c.control_ink = 0xaabbcc;
    c.control_muted_ink = 0xddeeff;
    c.control_faint_ink = 0x123456;
    UiFonts families;
    families.ui = "Sample UI";
    families.mono = "Sample Code";
    const auto theme = windowTheme(h.fonts, false, 0, 1, {}, {}, {}, {}, {}, c, families);
    CHECK(std::string_view(theme.ui.name.data, theme.ui.name.size) == families.ui);
    CHECK(std::string_view(theme.mono.name.data, theme.mono.name.size) == families.mono);
    CHECK(colorMatches(theme.palette.accent, 0x1337ff));
    CHECK(colorMatches(theme.palette.bg0, c.background));
    CHECK(colorMatches(theme.palette.bg2, c.control_hover));
    CHECK(colorMatches(theme.palette.line2, c.control_divider));
    CHECK(colorMatches(theme.palette.text1, c.control_ink));
    CHECK(colorMatches(theme.palette.text3, c.control_muted_ink));
    CHECK(colorMatches(theme.palette.text4, c.control_faint_ink));
}

void noticeOptionConsumers() {
    Harness h;
    auto& surface = h.view.windowApp.surface;
    auto& c = surface.colors;
    c.background = 0x303090;
    c.output_border = 0x108040;
    c.credits_ink = 0x92ab12;
    c.credits_fill = 0x123456;
    c.credits_outline = 0x456789;
    c.switch_ink = 0xff00ff;
    c.switch_fill = 0x203080;
    c.switch_outline = 0x5020a0;
    c.table_highlight_ink = 0x00ffff;
    surface.flags.opaque_history_backdrop = true;
    h.model.append(0, {EntryKind::AI, "| A | B |\n| --- | --- |\n| ==highlight== | test |"});
    const std::string prefix(kAccountSwitchPrefix);
    h.model.append(0, Entry{EntryKind::Notice, prefix + "spare", static_cast<std::uint32_t>(prefix.size())});
    h.model.append(0, Entry{EntryKind::Notice, "Usage limit reached."});
    std::optional<CreditsShown> credits = CreditsShown{1796090400, "ada@example.com"};
    h.view.outOfCredits = [&](std::size_t id) { return id == h.model.tab(0).id ? credits : std::nullopt; };
    h.view.cursor = [](std::size_t) { return CursorState::None; };
    for (int i = 0; i < 3; ++i) h.frame();
    const auto checkOutline = [&](PrLayoutNode node, unsigned color) {
        CHECK(node != kPrLayoutNodeNone);
        if (node == kPrLayoutNodeNone) return;
        const auto style = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, node));
        const auto frame = prLayoutDecorationStyleRecord(h.tree, style.groups[PrLayoutGroup_Decoration]);
        CHECK(colorMatches(prColorFromColor16(frame.outlineColor), color));
    };
    checkOutline(checkTextPaint(h, prefix + "spare", c.switch_ink, c.switch_fill), c.switch_outline);
    checkOutline(checkTextPaint(h, surface.words.credits_out, c.credits_ink, c.credits_fill), c.credits_outline);
    checkOutline(h.view.transcript, c.output_border);
    const auto chip = h.findText(h.window(), "highlight");
    CHECK(chip && colorMatches(prColorFromColor16(inkOf(h, prLayoutNodeParent(h.tree, chip))), c.table_highlight_ink));
    // A conversation panel supplies its own fill instead of this backdrop.
    h.view.windowApp.transcriptStyle.conversationPanel = false;
    h.frame(); h.frame();
    CHECK(colorMatches(fillOf(h, h.view.transcript), c.background));
    surface.flags.opaque_history_backdrop = false;
    h.frame(); h.frame();
    CHECK(!colorMatches(fillOf(h, h.view.transcript), c.background));
}

// Context changes (typing, selecting and changing tabs) re-evaluate the policy.
// Use a real profile layer so those updates keep the test's custom values.
void applyOptionLayer(Harness& h, const char* layer) {
    auto host = std::make_shared<policy::Host>("client");
    std::string why;
    CHECK(host->adoptLayer("./input-test.bundle.json", layer, why) != 0 && why.empty());
    h.view.application = host;
    h.frame(); h.frame();
}

void headerOptionConsumers() {
    Harness h(aisNamed(3), true, true);
    h.view.calendar = {5, 27, 11, 2026, 10, 45, 0, true};
    applyOptionLayer(h, R"({"version":1,"settings":{"ui_colors":{"clock_ink":"#00ff00","connecting_ink":"#0000ff"}}})");
    const auto clock = h.findText(h.window(), "Fri 27 Nov 10:45 AM");
    CHECK(clock && colorMatches(prColorFromColor16(inkOf(h, prLayoutNodeParent(h.tree, clock))), 0x00ff00));
    h.board.page = false;
    h.view.connecting = true;
    h.frame(); h.frame();
    const auto leaf = h.findText(h.window(), "Connecting to nexus");
    CHECK(leaf);
    if (leaf) {
        const auto color = prColorFromColor16(inkOf(h, prLayoutNodeParent(h.tree, leaf)));
        CHECK(color.r == 0 && color.g == 0 && color.b > 0);
    }
}

void findOptionConsumers() {
    Harness h;
    FrameHost host;
    host.ui = h.ui; host.view = &h.view; host.model = &h.model;
    auto& c = h.view.windowApp.surface.colors;
    c.find_match = 0x008800;
    c.find_current = 0x880000;
    h.model.append(0, {EntryKind::AI, "first apple"});
    h.model.append(0, {EntryKind::AI, "second apple"});
    h.frame(); h.frame();
    h.key(PrAppKey('F'), PrAppKeyCode_KeyF, style::kCommand);
    h.frame();
    h.type("apple");
    h.frame();
    const auto checkMatch = [&](const char* text, unsigned ink) {
        const auto leaf = h.findText(h.view.transcript, text);
        PrLayoutHighlight mark{};
        CHECK(leaf && prLayoutNodeHighlights(h.tree, leaf, &mark, 1) == 1);
        CHECK(colorMatches(prColorFromColor16(mark.background), ink));
    };
    checkMatch("first apple", c.find_match);
    checkMatch("second apple", c.find_current);
}

void remappedPromptOptions() {
    Harness h;
    applyOptionLayer(h, R"({"version":1,"settings":{"ui_keys":{"submit":"Command+Enter","queue":"Enter","paste":"Command+Y"}}})");
    int pasted = 0;
    h.view.paste = [&] { ++pasted; };
    h.frame(); h.frame();
    h.key(PrAppKey('V'), PrAppKeyCode_KeyV, style::kCommand);
    CHECK(pasted == 0);
    h.key(PrAppKey('Y'), PrAppKeyCode_KeyY, style::kCommand);
    CHECK(pasted == 1);
    h.type("first");
    h.enter(style::kCommand);
    CHECK(h.active().held == "first" && h.active().transcript.empty());
    h.type("second");
    h.enter();
    CHECK(h.active().transcript.size() == 1 && h.active().transcript.front().text == "first\n\nsecond");
}

void disabledImageOptions() {
    ImageFixture f;
    applyOptionLayer(f.h, R"({"version":1,"settings":{"ui_flags":{"image_copy":false,"image_quote":false,"image_copy_rich":false}}})");
    const auto image = f.image();
    CHECK(image);
    if (!image) return;
    const auto at = f.centre(image);
    f.press(at, 1); f.lift(at, 1);
    f.h.frame();
    CHECK(!f.h.hasText(f.h.window(), "Copy Image") && f.clips.empty());
    f.press(at, 0, 2); f.lift(at);
    f.h.frame();
    CHECK(f.host.attachments().of(f.h.active().id).empty());
    const auto above = f.h.findText(f.h.window(), "Above the picture.");
    const auto below = f.h.findText(f.h.window(), "Below the picture.");
    CHECK(above && below);
    if (!above || !below) return;
    const auto a = f.h.bounds(above), b = f.h.bounds(below);
    const PrVec2 end{b.right - 1, (b.top + b.bottom) / 2};
    f.press({a.left + 1, (a.top + a.bottom) / 2});
    f.event(pointerEvent(PrAppEventKind_PointerMove, end));
    f.lift(end);
    f.h.frame();
    f.key(PrAppKey('C'), PrAppKeyCode_KeyC, style::kCommand);
    CHECK(f.clips.empty() && f.texts.size() == 1 && f.texts.front().find("[Image: chart") != std::string::npos);
}

void uiOptionConsumers() {
    remappedPromptOptions();
    disabledImageOptions();
    platformOptionConsumers();
    themeOptionConsumers();
    noticeOptionConsumers();
    headerOptionConsumers();
    findOptionConsumers();
}
