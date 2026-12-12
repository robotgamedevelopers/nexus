// Feed a synthetic profile through the same host and validator a live edit uses.
void windowConsumers(const std::string& packaged) {
    nexus::policy::Host host("client");
    nexus::WindowApplication window;
    std::string why;
    const auto file = bundleWith(packaged,
        R"("ui_style":{"scanner_decay_seconds":0.75,"action_width":63,"dialog_width":420,"cursor_idle_hue":0},)"
        R"("transcript_style":{"switch_email_ink":"#1357ac"},)"
        R"("ui_palette":{"accent":"#123456"},"overlay_hotkey":{"modifiers":"Command+Shift","code":"KeyK"},)"
        R"("overlay_opacity":0.5,"quote_style":{"show_marks":true,"outline_width":2},)"
        R"("centered_account_menu":true,"sign_in_on_select":false,"tab_labels":{"sprint":"Queue"},)"
        R"("notification_quiet_ais":["test"],"hide_when_apps_open":["test.example"],)"
        R"("clock":{"visible":true,"format":"{weekday}/{month}/{ampm}","am":"early","pm":"late",)"
        R"("weekdays":["Su","Mo","Tu","We","Th","Fr","Sa"],)"
        R"("months":["Jan1","Feb2","Mar3","Apr4","May5","Jun6","Jul7","Aug8","Sep9","Oct10","Nov11","Dec12"]},)"
        R"("account_picker_shortcuts":{"Command+Shift+U":"next"},"account_switch_keys":{"Command+Shift+D":1},)"
        R"("model_effort_keys":{"Command+Shift+Y":"effort"},"output_selection_keys":{"Command+Shift+B":"quote"},)"
        R"("find_keys":{"Command+Shift+J":"open"},"find_bar_keys":{"Command+Shift+N":"next"},)"
        R"("copy_message_keys":["Command+Shift+P"])", "window-settings.bundle.json");
    CHECK(host.adopt(file, why) != 0 && why.empty());
    const auto draw = [&](int hour, bool find) {
        const auto ui = std::string(R"({"tabs":[{"kind":"ai","label":"test","group":"","type":""},)"
            R"({"kind":"sprint","label":"default","group":"","type":""}],"ai_selection":true,)"
            R"("accounts":[{"name":"a"},{"name":"b"}],"draft":"","current":"a","signed_in_accounts":["a","b"],"clock":{)"
            R"("year":2026,"month":2,"day":3,"weekday":2,"minute":1,"second":0,"hour":)") +
            std::to_string(hour) + (find ? R"(},"find_open":true})" : "}}");
        window.update(host, "ai", "", true, false, 0, 2, "", {}, false, {}, ui);
        if (!window.refused.empty()) std::fprintf(stderr, "%s\n", window.refused.c_str());
        CHECK(window.refused.empty());
    };
    draw(9, false);
    CHECK(window.surface.ui.scanner_decay_seconds == 0.75f);
    CHECK(window.surface.ui.action_width == 63);
    CHECK(window.transcriptStyle.switchEmailInk == 0x1357ac);
    CHECK(window.surface.clockText == "Tu/Feb2/early");
    CHECK(window.surface.tabTitles.size() == 2 && window.surface.tabTitles[1] == "Queue");
    CHECK(window.centeredAccounts && !window.signInOnSelect && window.overlayOpacity == 0.5f);
    CHECK(window.surface.quietAIs == std::vector<std::string>{"test"});
    CHECK(window.surface.hideWhenAppsOpen == std::vector<std::string>{"test.example"});
    const auto& palette = window.surface.colors.palette;
    CHECK(palette.count("accent") && palette.at("accent") == 0x123456ffu);
    using Command = nexus::WindowCommand;
    const auto bound = [&](const char* chord, Command command, const std::string& value = "") {
        PrAppKey key{};
        PrAppModifierFlags mods{};
        if (!nexus::uiChord(chord, key, mods)) return false;
        for (const auto& s : window.shortcuts)
            if (s.key == key && s.modifiers == mods && s.command == command && s.type == value) return true;
        return false;
    };
    CHECK(bound("Command+Shift+U", Command::AccountAction, "focus:a"));
    CHECK(bound("Command+Shift+D", Command::AccountAction, "switch:b"));
    CHECK(bound("Command+Shift+Y", Command::AccountAction, "picker:effort"));
    CHECK(bound("Command+Shift+B", Command::OutputSelection, "quote"));
    CHECK(bound("Command+Shift+P", Command::CopyMessage));
    CHECK(bound("Command+Shift+J", Command::Find, "open"));
    draw(14, true);
    CHECK(window.surface.clockText == "Tu/Feb2/late");
    CHECK(bound("Command+Shift+N", Command::Find, "next"));
    CHECK(!bound("Command+Shift+D", Command::AccountAction, "switch:b"));
    CHECK(host.decide({}, "app.quote_marks", "{}", why) == "true");
    CHECK(host.decide({}, "app.quote_width", "{}", why) == "2");
    const auto hotkey = nexus::overlayBinding(host, why);
    PrAppKey key{};
    PrAppModifierFlags mods{};
    CHECK(nexus::uiChord("Command+Shift+K", key, mods));
    CHECK(why.empty() && hotkey.code == PrAppKeyCode_KeyK && hotkey.modifiers == mods);

    const auto dark = bundleWith(packaged, R"("clock":{"visible":false},"ui_style":{"scanner_decay_seconds":0})",
        "no-trail.bundle.json");
    CHECK(host.adopt(dark, why) != 0 && why.empty());
    draw(9, false);
    CHECK(window.surface.clockText.empty() && window.surface.ui.scanner_decay_seconds == 0);
    const auto invalid = bundleWith(packaged, R"("ui_style":{"scanner_decay_seconds":4})", "invalid-trail.bundle.json");
    CHECK(host.adopt(invalid, why) != 0 && why.empty());
    update(host, window, 1);
    CHECK(has(window.refused, "ui_style.scanner_decay_seconds") && window.surface.ui.scanner_decay_seconds == 0);
}

// Send one non-default field at a time through the actual surface reader. In
// particular a shipped fallback must never conceal a missing or crossed read.
void generatedSettingEdits() {
    nexus::AccountSurface target;
    const auto edit = [&](const char* group, const char* key, const std::string& json) {
        return nexus::readSurfaceFrom(std::string("{\"") + group + "\":{\"" + key + "\":" + json + "}}", target);
    };
    // Fields have different bounds. Pick the first valid change around the default.
    const auto changeMetric = [&](const char* key, float nexus::UiMetrics::*field) {
        const float initial = nexus::UiMetrics{}.*field;
        for (const float delta : {0.125f, -0.125f}) {
            const float changed = initial + delta;
            if (edit("ui_style", key, std::to_string(changed)))
                return std::abs(target.ui.*field - changed) < 0.00001f;
        }
        return false;
    };
#define NEXUS_UI_STYLE(key, value) CHECK(changeMetric(#key, &nexus::UiMetrics::key));
#define NEXUS_UI_COLORS(key, value) CHECK(edit("ui_colors", #key, "\"#1357ac\"") && target.colors.key == 0x1357ac);
#define NEXUS_UI_TEXT(key, value) CHECK(edit("ui_text", #key, "\"" #key "\"") && target.words.key == #key);
#define NEXUS_UI_KEYS(key, value) CHECK(edit("ui_keys", #key, "\"Command+Shift+Y\"") && target.keys.key == "Command+Shift+Y");
#define NEXUS_UI_FONTS(key, value) CHECK(edit("ui_fonts", #key, "\"" #key "\"") && target.fonts.key == #key);
#define NEXUS_UI_FLAGS(key, value) CHECK(edit("ui_flags", #key, value ? "false" : "true") && target.flags.key != value);
#define NEXUS_UI_SCROLL(key, value) CHECK(edit("ui_scroll", #key, "0.375") && target.scroll.key == 0.375);
#include "nexus_ui_defaults.inc"
#undef NEXUS_UI_STYLE
#undef NEXUS_UI_COLORS
#undef NEXUS_UI_TEXT
#undef NEXUS_UI_KEYS
#undef NEXUS_UI_FONTS
#undef NEXUS_UI_FLAGS
#undef NEXUS_UI_SCROLL
}
