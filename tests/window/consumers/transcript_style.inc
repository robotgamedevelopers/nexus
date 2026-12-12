// Exercise the view with deliberately distinctive values. The policy is re-read on a context change.
void transcriptStyleConsumers() {
    const auto draw = [](Harness& h, auto change) {
        for (int i = 0; i < 3; ++i) {
            change(h.view.windowApp.transcriptStyle);
            h.frame();
        }
    };
    const auto decoration = [](const Harness& h, PrLayoutNode n) {
        const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, n));
        return prLayoutDecorationStyleRecord(h.tree, record.groups[PrLayoutGroup_Decoration]);
    };
    {
        Harness h;
        h.model.append(0, {EntryKind::Person, "Tagged"});
        h.model.append(0, {EntryKind::AI, "A `chip` here."});
        draw(h, [](TranscriptStyle& s) {
            s.messageInks["Tagged"] = 0xdbcbab;
            s.personBold = true;
            s.radius = 9;
            s.sentOutlineWidth = 3;
            s.codeBackground = true;
            s.codeFill = 0x314159;
            s.codePadding = 4;
            s.codeRadius = 5;
            s.codeSizeOffset = 2;
        });
        const float scale = h.look.ui.scale(h.look.textSteps);
        const auto bubble = checkTextPaint(h, "Tagged", 0xdbcbab, h.look.transcriptStyle.fill);
        if (bubble) {
            const auto d = decoration(h, bubble);
            CHECK(d.outlineWidth.raw == prLayoutUnitFromPx(3 * scale).raw);
            CHECK(prLayoutWordPxValue(d.radii[0].bits) == prLayoutUnitFromPx(9 * scale));
            CHECK(weightOf(h, h.findText(h.window(), "Tagged")) == h.look.ui.bold_weight);
        }
        const auto chip = checkTextPaint(h, "chip", h.look.transcriptStyle.ink, 0x314159);
        if (chip) {
            const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, chip));
            const auto box = prLayoutBoxStyleRecord(h.tree, record.groups[PrLayoutGroup_Box]);
            CHECK(prLayoutWordPxValue(box.padding[PrRectSide_Left].bits) == prLayoutUnitFromPx(4 * scale));
            CHECK(prLayoutWordPxValue(decoration(h, chip).radii[0].bits) == prLayoutUnitFromPx(5 * scale));
            const auto before = leafFace(h, h.findText(h.window(), "chip")).style.size;
            draw(h, [](TranscriptStyle& s) { s.codeSizeOffset = -1; });
            const auto leaf = h.findText(h.window(), "chip");
            CHECK(leaf && near(before - leafFace(h, leaf).style.size, 3 * scale));
        }
    }
    for (const auto& [text, expected] : std::vector<std::pair<std::string, std::string>>{
            {"Context compacted.", "Stored"}, {"Merging a.b.", "Joining"}, {"Closed all: a.b.", "Closed"}}) {
        Harness h;
        Entry e{EntryKind::Notice, text};
        e.compaction = true;
        h.model.append(0, e);
        const auto customize = [](TranscriptStyle& s) {
            s.compaction.merging = "Joining";
            s.compaction.closedAll = "Closed";
            s.compaction.done = "Stored";
            s.compaction.running = "Storing";
            s.compaction.ink = 0xffeedd;
            s.compaction.fill = 0x123456;
            s.compaction.outline = 0xabcdef;
        };
        draw(h, customize);
        const auto node = checkTextPaint(h, expected, 0xffeedd, 0x123456);
        if (node) CHECK(colorMatches(prColorFromColor16(decoration(h, node).outlineColor), 0xabcdef));
        if (expected == "Stored") {
            h.view.compacting = [](std::size_t) { return true; };
            draw(h, customize);
            CHECK(h.hasText(h.window(), "Storing") && !h.hasText(h.window(), "Stored"));
        }
    }
    {
        Harness h;
        h.view.hideMode = false;
        h.model.append(0, {EntryKind::Notice, "keep this"});
        h.model.append(0, {EntryKind::Notice, "drop this"});
        h.model.append(0, {EntryKind::Tool, "Read: /file.txt"});
        const auto tools = [&](bool visible, bool arrow, int size, int gap) {
            draw(h, [&](TranscriptStyle& s) {
                s.showNotices = s.showTools = visible;
                s.hiddenNoticeFragments = {"drop"};
                s.toolPreviews["Read"] = "Opened {filename}";
                s.toolChevron = arrow;
                s.toolChevronSize = size;
                s.toolChevronGap = gap;
                s.toolChevronInk = 0xedcdab;
            });
            CHECK(h.hasText(h.window(), "keep this") == visible);
            CHECK(!h.hasText(h.window(), "drop this"));
            const auto leaf = h.findText(h.window(), "Opened file.txt");
            CHECK((leaf != kPrLayoutNodeNone) == visible);
            if (visible && arrow) {
                CHECK(h.view.workNodes.size() == 1);
                if (!h.view.workNodes.empty()) {
                    const auto icon = prLayoutNodeFirstChild(h.tree, h.view.workNodes.front());
                    const bool replaced = icon && prLayoutNodeKind(h.tree, icon) == PrLayoutNodeKind_Replaced;
                    CHECK(replaced);
                    if (replaced) {
                        const auto content = prLayoutNodeContent(h.tree, icon);
                        CHECK(content.kind == PrLayoutContentKind_Path &&
                              colorMatches(prColorFromColor16(content.path.color), 0xedcdab));
                    }
                }
            }
            if (!leaf || h.view.workNodes.empty()) return 0.f;
            const auto group = h.view.workNodes.front();
            const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, group));
            const auto box = prLayoutBoxStyleRecord(h.tree, record.groups[PrLayoutGroup_Box]);
            return prLayoutUnitToPx(prLayoutWordPxValue(box.padding[PrRectSide_Left].bits));
        };
        const float x = tools(true, false, 12, 4);
        const float scale = h.look.ui.scale(h.look.textSteps);
        CHECK(near(tools(true, true, 12, 4) - x, 16 * scale));
        CHECK(near(tools(true, true, 16, 6) - x, 22 * scale));
        tools(false, true, 16, 6);
    }
    {
        Harness h;
        h.display.headroom = h.display.potentialHeadroom = 3;
        h.view.savingPower = true;
        h.time += 100;
        const auto tabLight = [&](float energy, float idle) {
            draw(h, [&](TranscriptStyle& s) {
                s.idleAnimations = true;
                s.highlightEnergy = energy;
                s.batteryAnimationIdleSeconds = idle;
            });
            CHECK(!h.view.tabNodes.empty() && h.view.tabNodes[0]);
            return h.view.tabNodes.empty() || !h.view.tabNodes[0] ? 0.f : fillOf(h, h.view.tabNodes[0]).r;
        };
        const float lit = tabLight(1, 0);
        const float still = tabLight(0, 0);
        CHECK(lit > still);
        CHECK(std::abs(tabLight(1, 1) - still) < 0.001f);
    }
    {
        Harness h;
        h.display.headroom = h.display.potentialHeadroom = 3;
        h.model.append(0, {EntryKind::Person, "Just sent"});
        h.view.sentFlashes.push_back({h.active().id, 0, h.active().transcriptGeneration, "Just sent", h.time});
        const auto flash = [&](float peak, float seconds) {
            draw(h, [&](TranscriptStyle& s) {
                s.idleAnimations = false;
                s.personFlashPeak = peak;
                s.personFlashSeconds = seconds;
            });
            return h.view.energyAnimating;
        };
        CHECK(flash(2, 1));
        CHECK(!flash(1, 1));
        h.time += 0.5;
        CHECK(!flash(2, 0.25f));
        CHECK(h.view.sentFlashes.empty());
    }
    {
        Harness h;
        h.display.headroom = h.display.potentialHeadroom = 4;
        std::string reply = "old";
        h.view.growing = [&](std::size_t) { return &reply; };
        const auto step = [&] {
            auto& s = h.view.windowApp.transcriptStyle;
            s.glyphPeak = 3;
            s.glyphSeconds = 0.5f;
            s.glyphStagger = 0.002f;
            h.frame();
        };
        step();
        h.time += 1;
        step();
        reply += "xy";
        step();
        const auto& ranges = h.view.replyTrail.ranges;
        CHECK(ranges.size() == 2);
        if (ranges.size() == 2) CHECK(std::abs(ranges.back().birth - ranges.front().birth - 0.002) < 0.00001);
        h.time += 0.3;
        step();
        CHECK(!ranges.empty());
        h.time += 0.3;
        step();
        CHECK(ranges.empty());
    }
    {
        Harness h;
        h.model.append(0, Entry{EntryKind::AI, "Working."});
        h.view.cursor = [](std::size_t) { return CursorState::Working; };
        h.view.activeAgents = [](std::size_t) { return 1u; };
        for (int i = 0; i < 60; ++i) h.frame();
        const auto nudged = [&](float peak) {
            h.view.windowApp.transcriptStyle.scannerNudgePeak = peak;
            h.view.nudgeScanner(h.active().id);
            h.frame();
            const auto lamps = scannerLamps(h);
            CHECK(lamps.size() == 1);
            return lamps.empty() ? 0.0 : lamps.front();
        };
        const double dark = nudged(0);
        CHECK(nudged(1) > dark);
    }
    {
        Harness h;
        h.view.disconnected = true;
        const auto level = [&](bool still) {
            auto& s = h.view.windowApp.transcriptStyle;
            s.disconnectedOutlineStill = still;
            s.idleAnimations = true;
            s.modalOutlineWidth = 3;
            s.modalPulseSlowdown = 2;
            s.scannerSeconds = 1;
            // Half a cycle after a maximum the pulsing outline is at its minimum.
            h.time = 1001 - 1.0 / 60;
            h.frame();
            CHECK(h.view.disconnectedCard && h.view.modalOutlineDrawn.node);
            return h.view.modalOutlineDrawn.level;
        };
        CHECK(level(true) == 255);
        CHECK(level(false) < 255);
    }
    {
        Harness h;
        h.model.append(0, {EntryKind::AI, "- First item\n- Second item"});
        const auto inset = [&](float gap) {
            draw(h, [&](TranscriptStyle& s) { s.listGap = gap; });
            const auto leaf = h.findText(h.window(), "Second item");
            CHECK(leaf);
            if (!leaf) return 0.f;
            // The bullet's fixed column sets the distance to the text.
            const auto text = prLayoutNodeParent(h.tree, prLayoutNodeParent(h.tree, leaf));
            const auto marker = prLayoutNodeFirstChild(h.tree, prLayoutNodeParent(h.tree, text));
            const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, marker));
            const auto box = prLayoutBoxStyleRecord(h.tree, record.groups[PrLayoutGroup_Box]);
            return prLayoutUnitToPx(prLayoutWordPxValue(box.width.bits));
        };
        const auto narrow = inset(0.25f);
        CHECK(inset(1.5f) > narrow);
    }
}
