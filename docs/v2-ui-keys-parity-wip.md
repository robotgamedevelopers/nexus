# v2-ui-keys-parity

Base: origin/v2 e78f32ba9. Client settings table: origin/main policy/native/src/ui_layer.rs CLIENT_KEYS (60), the keys client.star and client/ read, with values from origin/main policy/rules/config.json or the client rule fallback when main leaves the key out of config.json.

## v1 ui keys v2 lacked

These 39 were missing from theme.star ALLOWED_ROOT_KEYS. None is renamed. Each is accepted, with the default below, so an existing ui-layer.json loads without a refused key. v2 also keeps client_lock, rescue_chord, and theme_mode, which main's table does not have. The refusal list is those 63 names, sorted.

From config.json: account_menu, account_picker_shortcuts, account_switch_keys, centered_account_menu (true), clock, close_session, copy_message_keys, find_bar_keys, find_keys, hide_when_apps_open, message_card, notification_quiet_ais, output_selection_keys, prompt_style, quote_style, sign_in_on_select (true), sounds, ui_text.

From the client rule fallback: account_auto_label "auto"; account_picker_keys ArrowUp/ArrowDown/Enter/Escape; account_shortcuts {}; clear_draft_keys Command+Backspace and Command+Delete; command_help {}; help {}; limit_choice_keys account Command+Shift+A and model Command+Shift+O (the help-sheet fallback, the chords the window binds when the map omits them); modals {}; phone {}; prompt_commands the 24 _NEXUS_COMMANDS; prompt_selection_shortcuts Command+Shift+ArrowLeft/Right; reload_dashboard_keys []; repeating_keys []; session_menu_passes new_session, archive_session, select_tab; show_tabs true; tab_navigation Command+ArrowLeft -1 and Command+ArrowRight 1; tab_navigation_wrap true; tab_types []; terminal_undo_close_kept 16; terminal_undo_close_seconds 600; transcript_scroll_keys the page and top/bottom chords.

repeating_keys stays []. v2's window.star, when config omits the key, repeats tab-select chords. That runtime fallback is unchanged. The layer's shipped default is v1's empty list.

## Fixture lines

T01: v2 tells the person to use unset or undo, because the layer is kept in the store and deleting ui-layer.json is not how defaults come back.

C03: a field the shipped theme leaves unset still notes that the rules give its default, and those rules are scripts/views/theme.star.

C20: an unknown field uses that same theme.star note; origin/main still says client/window.star.

D02: show's effective theme includes theme_mode, tab_style, and transcript_style from theme.star, and the locked list adds the eleven v2 rules after the fifteen shared ones.
