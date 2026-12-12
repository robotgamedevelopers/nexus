// Custom words must reach the painted labels and the failure the person sees.
void uiTextConsumers() {
    constexpr char profile[] = R"({"version":1,"settings":{"ui_text":{
        "bus_label": "From {sender}",
        "find_count": "{current}/{total}",
        "find_count_loading": "Reading {current}/{total}",
        "find_none": "Absent",
        "find_previous": "<",
        "find_next": ">",
        "account_title": "Accounts here",
        "connect_choose_account": "Connect first",
        "account_switch_pending": "Switch pending",
        "no_linked_accounts": "Nothing linked",
        "no_signed_in_account": "Nothing signed in",
        "sign_in_another": "Add login",
        "secrets_usage": "Bad vault command",
        "secrets_needs_account": "Choose first",
        "stop_needs_ai": "Cannot stop",
        "close_needs_ai": "Cannot close",
        "quit_unsupported": "Cannot quit",
        "restart_unsupported": "Cannot restart",
        "connect_sign_out": "No link",
        "open_ai_account": "Pick an AI"
    }}})";
    {
        Harness h;
        applyOptionLayer(h, profile);
        h.model.append(0, {EntryKind::Bus, "sage\nOrchard"});
        h.frame(); h.frame();
        CHECK(h.hasText(prLayoutTreeRoot(h.tree), "From sage"));
        h.key(PrAppKey('F'), PrAppKeyCode_KeyF, style::kCommand);
        h.frame();
        h.type("Orchard");
        h.frame();
        CHECK(h.hasText(prLayoutTreeRoot(h.tree), "1/1"));
        CHECK(h.hasText(prLayoutTreeRoot(h.tree), "<") && h.hasText(prLayoutTreeRoot(h.tree), ">"));
        h.view.historyLoading = [](std::size_t) { return true; };
        h.frame();
        CHECK(h.hasText(prLayoutTreeRoot(h.tree), "Reading 1/1"));
        h.type("zz");
        h.frame();
        CHECK(h.hasText(prLayoutTreeRoot(h.tree), "Absent"));
    }
    for (const bool select : {false, true}) {
        Harness h;
        applyOptionLayer(h, profile);
        h.frame();
        using Dialog = AccountMenuView::Dialog;
        const auto dialog = select ? Dialog::Select : Dialog::Account;
        h.view.accountMenuRows = {};
        CHECK(!openAccountDialog(h.view, dialog) && h.view.problem == "Connect first");
        h.view.accountMenuRows = [] { return std::nullopt; };
        CHECK(!openAccountDialog(h.view, dialog) && h.view.problem == "Switch pending");
        h.view.accountMenuRows = [] { return std::vector<AccountMenuRow>{}; };
        CHECK(openAccountDialog(h.view, dialog));
        h.frame(); h.frame();
        CHECK(h.hasText(prLayoutTreeRoot(h.tree), "Accounts here"));
        CHECK(h.hasText(prLayoutTreeRoot(h.tree), select ? "Nothing linked" : "Nothing signed in"));
    }
    {
        Harness h;
        applyOptionLayer(h, profile);
        h.frame();
        h.view.accountMenuRows = [] { return std::vector<AccountMenuRow>{{"", "", false, true}}; };
        CHECK(openAccountDialog(h.view, AccountMenuView::Dialog::Account));
        h.frame(); h.frame();
        CHECK(h.hasText(prLayoutTreeRoot(h.tree), "Add login"));
    }
    {
        Harness h;
        applyOptionLayer(h, profile);
        h.view.stop = {};
        h.view.quit = {};
        h.frame();
        const auto problem = [&](const char* command, const char* expected) {
            h.model.set_draft(0, command);
            h.view.prompted = ~std::size_t(0);
            h.frame(); h.enter(); h.frame();
            if (h.view.problem != expected) std::fprintf(stderr, "%s: expected %s, got %s\n", command, expected, h.view.problem.c_str());
            CHECK(h.view.problem == expected);
        };
        problem("/secrets set", "Bad vault command");
        problem("/secrets", "Choose first");
        problem("/stop", "Cannot stop");
        problem("/close confirm", "Cannot close");
        problem("/quit", "Cannot quit");
        problem("/restart", "Cannot restart");
        problem("/logout", "No link");
    }
    {
        Harness h = withSprint();
        applyOptionLayer(h, profile);
        h.frame();
        CHECK(!openAccountDialog(h.view, AccountMenuView::Dialog::Account) && h.view.problem == "Pick an AI");
    }
    {
        struct VaultLink final : test::FakeLink {
            bool available = false, success = false;
            bool startVault(sync::SessionId, const std::string&, const std::string&, const std::string&,
                            const std::string&, sync::SecretValue) override { return available; }
            bool finishVault(sync::SecretValue&, bool& ok) override { ok = success; return true; }
        } link;
        UiText words;
        words.vault_title = "List";
        words.vault_enter_value = "Enter";
        words.vault_save_failed = "Cannot save";
        words.vault_unavailable = "Offline";
        words.vault_failed = "Cannot load";
        words.vault_empty = "Empty";
        LinkSecrets dialog;
        dialog.port = &link;
        dialog.words = &words;
        dialog.activeVault = [] { return LinkSecrets::Binding{1, "alex", "example"}; };
        CHECK(dialog.openVault("names", ""));
        const auto* ask = dialog.showing();
        CHECK(ask && ask->what == "List" && ask->why == "Offline");
        CHECK(dialog.openVault("set", "sample"));
        ask = dialog.showing();
        CHECK(ask && ask->why == "sample: Enter");
        dialog.type("sample");
        dialog.submit();
        ask = dialog.showing();
        CHECK(ask && ask->why == "Cannot save");
        link.available = true;
        CHECK(dialog.openVault("names", ""));
        ask = dialog.showing();
        CHECK(ask && ask->why == "Cannot load");
        link.success = true;
        CHECK(dialog.openVault("names", ""));
        ask = dialog.showing();
        CHECK(ask && ask->why == "Empty");
    }
}
