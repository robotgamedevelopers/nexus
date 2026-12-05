# 02 Words, part B

The second half of the words part; conventions, terms and column meanings are at the top of 02-words-a.md. Line
numbers: v1.0.19 (commit 8ed00239). A "Merged, not yet live:" note follows each item `origin/main` has changed.

## Find bar

Command-F opens a find bar over the transcript (07-cards-menus-bars-b.md); Enter and Shift-Enter step, Escape closes.

| key | value | source | configurable |
|---|---|---|---|
| `ui_text.find_count` | "{current} of {total}" | config.json | yes |
| `ui_text.find_count_loading` | "{current} of {total}, history still loading" | config.json | yes |
| `ui_text.find_none` | "No matches" | config.json | yes |
| `ui_text.find_previous` | "↑" | config.json | yes |
| `ui_text.find_next` | "↓" | config.json | yes |

The count beside the field, its loading form while older history is still coming, and the two buttons' text
(`src/view.cpp:4051-4064`). The arrows are `ui_text` values, owned here.

## Secrets and vault

`/secrets` opens the vault card for the AI's account: a list of stored secret names, a page to read one, a page to set
one. Enter opens the focused name (`src/view.cpp:6974`; keys: 07-cards-menus-bars-a.md). When an AI asks for a secret, or a sign-in needs a code, the ask
card shows one line and a field; Enter submits.

| key | value | source | configurable |
|---|---|---|---|
| `ui_text.secret_reveal` | "Hold to reveal" | config.json | yes |
| `ui_text.secrets_usage` | "Use /secrets, /secrets NAME or /secrets set NAME." | config.json | yes |
| `ui_text.secrets_needs_account` | "Select a connected AI account to open its vault." | config.json | yes |
| `ui_text.vault_title` | "Secrets" | config.json | yes |
| `ui_text.vault_enter_value` | "Enter the value, then press Return to save." | config.json | yes |
| `ui_text.vault_saving` | "Saving…" | config.json | yes |
| `ui_text.vault_opening` | "Opening…" | config.json | yes |
| `ui_text.vault_save_failed` | "Could not save. Press Return to retry." | config.json | yes |
| `ui_text.vault_unavailable` | "The vault is unavailable. Close and try again." | config.json | yes |
| `ui_text.vault_failed` | "The vault request failed." | config.json | yes |
| `ui_text.vault_saved` | "Saved." | config.json | yes |
| `ui_text.vault_empty` | "No stored secrets. Use /secrets set NAME to add one." | config.json | yes |
| `ui_text.secret_requested_by_app` | "asked by nexus" | config.json | yes |
| `ui_text.secret_requested_by` | "asked by {asker}" | config.json | yes |
| `const:src/view.cpp:6946:vault-title` | `<account>` + ": " + `<what>` | src/view.cpp:6946 | no |
| `const:src/view.cpp:6984:hidden-value` | "••••••••" | src/view.cpp:6984 | no |
| `const:src/view.cpp:9563:ask-line` | `<why>`, else `<what>`, else `<account>` + ": " + `<what>`; then `<asker>` + ": " + that line when an AI asks | src/view.cpp:9563 | no |

- Vault title: `vault-title`, `<what>` = `vault_title` on the list page, else the secret's name
  (`src/frame_host.cpp:788`). Its line by state: `vault_enter_value` (`:791`), `vault_saving` or `vault_opening` while
  a request runs (`:800`), `vault_save_failed` or `vault_unavailable` (`:803`, `:817`), `vault_failed` (`:818`),
  `vault_saved` (`:821`), `vault_empty` (`:831`).
- `secret_reveal`: the read page's button; the value shows as `hidden-value` until it is held (`src/view.cpp:6981`).
- The ask card's one line is `ask-line` (`src/view.cpp:7010`). `secret_requested_by*` are read nowhere.
- `secrets_usage`, `secrets_needs_account`: `/secrets` with wrong words, or off an AI with an account
  (`src/view.cpp:5752`, `:5756`).
- Merged, not yet live (#1005, 7bb1eccb): `vault_saving`, `vault_opening` and `vault_saved` leave config.json; the
  card shows no line while a request runs and closes on a save. #990 (4badcade) removes `secret_requested_by*`.

## Server and connection

While the window connects, each tab shows `connecting_label` as a whole-window line. When the link is lost, after one
second every AI and dashboard tab shows the Disconnected card (07-cards-menus-bars-a.md). A status line names the link's
state under a waiting dashboard and in the status panel.

| key | value | source | configurable |
|---|---|---|---|
| `ui_text.connecting_label` | "Connecting to nexus" | config.json | yes |
| `ui_text.disconnected_label` | "Disconnected" | config.json | yes |
| `const:src/sync/client.cpp:20:connecting-to` | "Connecting to " + `<host>` | src/sync/client.cpp:20 | no |
| `const:src/sync/client.cpp:22:failed` | `<host>` + ": " + `<problem>` | src/sync/client.cpp:22 | no |
| `const:src/sync/client.cpp:26:no-contact` | "No contact with " + `<host>` + " for " + `<n>` + " s" | src/sync/client.cpp:26 | no |
| `const:src/sync/formats.cpp:22:window-too-old` | "This window is too old for nexus-server (it reads state format " + `<n>` + ", and the server sends " + `<m>` + " or later): update nexus." | src/sync/formats.cpp:22 | no |
| `const:src/sync/formats.cpp:30:server-too-old` | "nexus-server is too old for this window (it sends state format " + `<n>` + ", and the window reads " + `<m>` + " or later): update nexus-server, then run `nexus-server stop` so the next window starts the new one." | src/sync/formats.cpp:30 | no |
| `const:src/frame_host.cpp:201:no-ais` | `<host>` + " has no AIs configured: add one to ~/.nexus/server/nexus-config/ais.json there (docs/accounts.md), then run `nexus-server config reload`." | src/frame_host.cpp:201 | no |
| `const:src/frame_host.cpp:204:no-ai-list` | `<host>` + " sends no list of AIs (a nexus-server before it), and holds no session to show an AI by: update nexus-server there." | src/frame_host.cpp:204 | no |

- `connecting_label`: `src/view.cpp:6007`. `disconnected_label`: `src/view.cpp:8179`; a server that refused this
  window shows `window-too-old` or `server-too-old` in its place. Owner (AGENTS.md, 2026-11-29): "Just put up
  "Disconnected" in the center of each tab in a pop up."
- The status line (`src/frame_host.cpp:765`) is `connecting-to`, `failed` or `no-contact`. `no-ais` and `no-ai-list`
  are the whole-window line when the server gives no AI tab.
- Merged, not yet live (#1005, 7bb1eccb): a connected link draws no status line, so `no-contact` is no longer shown.

### Server dialog (iOS and Android)

The phone and tablet apps have no server to start with. The Server dialog asks for one as user@host; the field's
problem line names what is wrong (keys: 07-cards-menus-bars-a.md).

| key | value | source | configurable |
|---|---|---|---|
| `ui_text.server_title` | "Server" | config.json | yes |
| `ui_text.server_description` | "Your login on the machine that runs nexus-server, then @ and its name: on a tailnet, its Tailscale name." | config.json | yes |
| `ui_text.server_placeholder` | "you@your-mac.your-tailnet.ts.net" | config.json | yes |
| `ui_text.change_server` | "Change server" | config.json | yes |
| `const:src/main_ios.cpp:192:kept` | "Kept. nexus connects to " + `<address>` + " the next time it opens." (also `src/main_android.cpp:495`) | src/main_ios.cpp:192 | no |
| `const:src/server_choice.cpp:35:shape` | "type the server as " + ("user@host" or "host or user@host") | src/server_choice.cpp:35 | no |
| `const:src/server_choice.cpp:39:too-long` | "the server is longer than " + `<max>` + " bytes" | src/server_choice.cpp:39 | no |
| `const:src/server_choice.cpp:44:one-word` | "the server is one word, " + `<shape>` + ", with no spaces or control characters" | src/server_choice.cpp:44 | no |
| `const:src/server_choice.cpp:55:no-user` | "there is no user before the @" | src/server_choice.cpp:55 | no |
| `const:src/server_choice.cpp:60:user-chars` | "the user takes letters, digits, ., _ and - only" | src/server_choice.cpp:60 | no |
| `const:src/server_choice.cpp:65:need-user` | "name the user too, as user@host: this device has no ssh config to supply one" | src/server_choice.cpp:65 | no |
| `const:src/server_choice.cpp:69:no-host` | "there is no host after the @" | src/server_choice.cpp:69 | no |
| `const:src/server_choice.cpp:74:ipv6` | "a bracketed host is an IPv6 address, as [::1]" | src/server_choice.cpp:74 | no |
| `const:src/server_choice.cpp:85:host-start` | "the host cannot start with - or ." | src/server_choice.cpp:85 | no |
| `const:src/server_choice.cpp:90:host-chars` | "the host takes letters, digits, ., - and : only" | src/server_choice.cpp:90 | no |

The dialog (`src/view.cpp:7600-7621`); `change_server` is the button under the status line once one is kept
(`src/view.cpp:8799`). Merged, not yet live (#979, d1a875c2): `server_description` becomes "Your login and the
server's name, as user@host." (config part may be live by client hot reload; cannot tell).

## Service tabs

Extension tabs (`tab_types` plugins). The shipped config declares none, so these do not show in vanilla.

| key | value | source | configurable |
|---|---|---|---|
| `ui_text.service_required` | "Connect to a server and configure a service for this tab type." | config.json | yes |
| `ui_text.renderer_unavailable` | "The native renderer for this tab is unavailable. Check its registration." | config.json | yes |
| `window.star:unregistered` | "This tab type is no longer registered." | window.star:859 | no |
| `const:src/frame_host.cpp:1707:service-disconnected` | "The server is disconnected. The buffer is kept." | src/frame_host.cpp:1707 | no |
| `const:src/frame_host.cpp:1709:service-size` | "The service takes nonempty text of up to 32 KiB. The buffer is kept." | src/frame_host.cpp:1709 | no |
| `const:src/frame_host.cpp:1721:service-missing` | "No conversation with " + `<service>` + " is available on the server. The buffer is kept." | src/frame_host.cpp:1721 | no |

`service_required` at `src/view.cpp:8034`, `renderer_unavailable` at `:8762`.

## Dashboard

The dashboard tab shows the server's sprint page. Until it loads, or when it cannot, one whole-window line stands in its
place. The window also renames two of the page's own words.

| key | value | source | configurable |
|---|---|---|---|
| `tab_labels.sprint` | "Dashboard" | config.json | yes |
| `ui_text.dashboard_unavailable` | "this build has no dashboard" | config.json | yes |
| `ui_text.dashboard_failed` | "Dashboard unavailable" | config.json | yes |
| `const:src/board.cpp:537:waiting-lookup` | "waiting for nexus-server to say where this dashboard is" | src/board.cpp:537 | no |
| `const:src/board.cpp:1024:friends-heading` | "Friends" → "AIs" | src/board.cpp:1024 | no |
| `const:src/board.cpp:1027:friend-column` | "friend" → "AI" | src/board.cpp:1027 | no |
| `const:src/board.cpp:1029:wordmark` | "nexus" | src/board.cpp:1029 | no |

- `tab_labels.sprint`: the tab's label (`window.star:741`).
- The line: `dashboard_unavailable` by default, `waiting-lookup` while the server has not said where the page is,
  `dashboard_failed` once a load failed (`src/view.cpp:2402-2409`). Load errors go to the log only (AGENTS.md, Glenn
  2026-11-29: "that's a nasty error message there (long and farty)").
- `wordmark` sets the page's `wordmark` element; `ver` is set to the build version.

## Terminals

A terminal tab runs a shell on the server (or, on Windows, locally in WSL2). Its label is the program's title. A
problem shows centred in place of the terminal (`src/view.cpp:2370-2373`). On iPhone a key row under it holds keys a
phone keyboard lacks.

| key | value | source | configurable |
|---|---|---|---|
| `const:src/remote_terminals.cpp:294:title` | "Terminal" | src/remote_terminals.cpp:294 | no |
| `const:src/remote_terminals.cpp:128:at-limit` | "The server runs as many terminals as it can (" + `<16>` + "). Close this tab and one of the others, then open a terminal again." | src/remote_terminals.cpp:128 | no |
| `const:src/remote_terminals.cpp:129:not-started` | "The server did not start this terminal; its log says why. Close this tab and open another." | src/remote_terminals.cpp:129 | no |
| `const:src/remote_terminals.cpp:285:old-server` | "This server runs no terminals: it is older than they are. Update nexus-server, then open one again." | src/remote_terminals.cpp:285 | no |
| `const:src/sync/terminal_state.h:76:restarted` | "This terminal ended when nexus-server restarted." | src/sync/terminal_state.h:76 | no |
| `const:src/terminals.cpp:240:measure` | "Could not measure the terminal to start its shell. Close the tab and open it again." | src/terminals.cpp:240 | no |
| `const:src/remote_terminals.cpp:227:key-caps` | "esc", "tab", "ctrl" | src/remote_terminals.cpp:227 | no |
| `const:src/remote_terminals.cpp:248:close` | "close" | src/remote_terminals.cpp:248 | no |
| `const:src/terminal_launch.cpp:156:again` | "then open a new terminal tab" | src/terminal_launch.cpp:156 | no |
| `const:src/terminal_launch.cpp:160:wsl-missing` | "WSL2 is not installed: " + ("Windows gave no system directory to find wsl.exe in" or `<program>` + " was not found") + ". Install it with `wsl --install` in PowerShell and restart Windows, " + `<again>` | src/terminal_launch.cpp:160 | no |
| `const:src/terminal_launch.cpp:166:wsl-timeout` | "WSL2 did not answer: `" + `<command>` + "` did not finish within " + `<60>` + " seconds. Run `wsl --status` in PowerShell to see why, " + `<again>` | src/terminal_launch.cpp:166 | no |
| `const:src/terminal_launch.cpp:185:wsl-no-distro` | "WSL2 has no Linux distribution it can start: `" + `<command>` + "` " + ("was ended by signal " or "exited with status ") + `<code>` + (" and printed nothing" or ": " + `<said>`) + ". Install one with `wsl --install -d Ubuntu` in PowerShell (or run `wsl --status` to see what is wrong), " + `<again>` | src/terminal_launch.cpp:185 | no |

The WSL lines are Windows only and end with no full stop.

## Phone and voice (iPhone idiom)

On an iPhone the tab strip is replaced by a list of tabs. Its bottom holds an "Open <AI>" button and a microphone button
for talking to an AI by voice; a voice line above them says what was heard or what went wrong. These are touch
controls; a hardware keyboard on iPhone reaches the window keys (10-keys-behaviour-a.md).

| key | value | source | configurable |
|---|---|---|---|
| `window.star:menu_rows.new_terminal` | "New terminal" | window.star:773 | no |
| `window.star:menu_rows.hide_mode` | "Hide mode" | window.star:774 | no |
| `const:src/view.cpp:1024:no-ais` | "No AIs yet: the server sends them once it is reached." | src/view.cpp:1024 | no |
| `const:src/view.cpp:1104:open-ai` | "Open " + `<AI>` | src/view.cpp:1104 | no |
| `const:src/view.cpp:1111:mic` | "Allow…" (asking), "Done" (listening), "Talk over" (speaking), "Talk" (idle) | src/view.cpp:1111 | no |
| `const:src/voice/voice_turn.cpp:97:not-allowed` | "The microphone or speech recognition is not allowed for nexus. Allow both in Settings > Privacy & Security, then tap the microphone again." | src/voice/voice_turn.cpp:97 | no |
| `const:src/voice/voice_turn.cpp:124:to-ai` | "To " + `<AI>` | src/voice/voice_turn.cpp:124 | no |
| `const:src/voice/voice_turn.cpp:132:ambiguous` | `<A, B or C>` + "? Nothing was sent: say the name again, or edit the draft and send it." | src/voice/voice_turn.cpp:132 | no |
| `const:src/voice/voice_turn.cpp:139:heard-nothing` | "Heard nothing; nothing was sent." | src/voice/voice_turn.cpp:139 | no |
| `const:src/voice/voice_turn.cpp:142:no-ai-yet` | "No AI to send it to yet: the server sends them once it is reached. It is in the draft." | src/voice/voice_turn.cpp:142 | no |
| `const:src/voice/voice_turn.cpp:161:stopped` | "Speech recognition stopped without saying why." | src/voice/voice_turn.cpp:161 | no |
| `const:src/voice/voice_turn.cpp:164:in-draft` | " What was heard is in the draft." | src/voice/voice_turn.cpp:164 | no |
| `const:src/voice/voice_host.cpp:13:no-speech` | "This build of nexus has no speech recognition, so it cannot listen. Type the prompt instead." | src/voice/voice_host.cpp:13 | no |
| `const:src/voice/voice_host.cpp:66:code` | "(code)" | src/voice/voice_host.cpp:66 | no |
| `const:src/voice/speech_apple.mm:58:language` | "Speech recognition does not support the language " + `<lang>` + ". Set the device's language to one it supports (Settings > General > Language & Region)." | src/voice/speech_apple.mm:58 | no |
| `const:src/voice/speech_apple.mm:61:on-device` | "On-device speech recognition is not available for " + `<lang>` + " on this device, and nexus never sends what you say to a server. Turn on Siri once (Settings > Siri) so the device downloads its speech model, or pick a language with on-device support." | src/voice/speech_apple.mm:61 | no |
| `const:src/voice/speech_apple.mm:65:not-now` | "Speech recognition is not available right now. Try again in a moment." | src/voice/speech_apple.mm:65 | no |
| `const:src/voice/speech_apple.mm:76:stopped-error` | "Speech recognition stopped: " + `<description>` + " (" + `<domain>` + " " + `<code>` + "). Tap the microphone to try again." | src/voice/speech_apple.mm:76 | no |
| `const:src/voice/speech_apple.mm:136:restricted` | "Speech recognition is restricted on this device (Screen Time or a profile). Lift the restriction in Settings > Screen Time, then tap the microphone again." | src/voice/speech_apple.mm:136 | no |
| `const:src/voice/speech_apple.mm:138:speech-denied` | "Speech recognition is not allowed for nexus. Allow it in Settings > Privacy & Security > Speech Recognition, then tap the microphone again." | src/voice/speech_apple.mm:138 | no |
| `const:src/voice/speech_apple.mm:144:mic-denied` | "The microphone is not allowed for nexus. Allow it in Settings > Privacy & Security > Microphone, then tap the microphone again." | src/voice/speech_apple.mm:144 | no |
| `const:src/voice/speech_apple.mm:174:mic-start` | "The microphone could not start: " + `<description>` + ". Close any app recording audio, then tap the microphone again." | src/voice/speech_apple.mm:174 | no |
| `const:src/voice/speech_apple.mm:188:no-mic` | "No microphone is available. Connect one (or allow it in Settings), then tap the microphone again." | src/voice/speech_apple.mm:188 | no |
| `const:src/voice/speech_apple.mm:202:mic-start-2` | "The microphone could not start: " + `<description>` + ". Tap the microphone to try again." | src/voice/speech_apple.mm:202 | no |
| `const:src/voice/speech_apple.mm:330:no-file` | "No readable audio file at " + `<path>` + "." | src/voice/speech_apple.mm:330 | no |
| `const:cmake/ios_info.plist.in:92:mic-purpose` | "nexus listens while you hold a conversation by voice, and sends what you say to the AI you name." | cmake/ios_info.plist.in:92 | no |
| `const:cmake/ios_info.plist.in:94:speech-purpose` | "nexus turns what you say into a prompt on this device: your speech never leaves it." | cmake/ios_info.plist.in:94 | no |
| `const:cmake/ios_info.plist.in:96:network-purpose` | "nexus reaches your nexus-server over ssh and mosh when the server is on your local network." | cmake/ios_info.plist.in:96 | no |
| `const:cmake/ios_info.plist.in:98:faceid-purpose` | "nexus shows nothing until you unlock it with Face ID or your passcode." | cmake/ios_info.plist.in:98 | no |

- `menu_rows`: after the tabs; New terminal only while the window can open terminals (`window.star:772`). With no
  tabs, `no-ais`. `<AI>` is the AI's name with its first letter upper-cased.
- `code`: what speech says in place of a fenced code block when a reply is read aloud. `*-purpose`: iOS permission
  prompts (Info.plist). `no-file`: only the `--voice-file` test launch.

## Notifications

When an AI asks a question, finishes a long turn or needs the person, the system shows a notification (when, and its
sound: 10-keys-behaviour-a.md, 09-sound.md). Its action opens the session.

| key | value | source | configurable |
|---|---|---|---|
| `ui_text.notification_question_title` | "{ai} has a question" | config.json | yes |
| `ui_text.notification_finished_title` | "{ai} finished" | config.json | yes |
| `ui_text.notification_failed_title` | "{ai} needs you" | config.json | yes |
| `ui_text.notification_question_body` | "{ai} asked you something." | config.json | yes |
| `ui_text.notification_finished_body` | "{ai} finished a long turn." | config.json | yes |
| `ui_text.notification_failed_body` | "{ai} ran into a problem." | config.json | yes |
| `const:src/desktop_notify.cpp:404:app-name` | "nexus" | src/desktop_notify.cpp:404 | no |
| `const:src/desktop_notify.cpp:410:action` | "Show" | src/desktop_notify.cpp:410 | no |
| `const:src/platform_win.cpp:282:tray-tip` | "nexus: an AI needs you" | src/platform_win.cpp:282 | no |
| `const:src/platform_win.cpp:300:balloon-title` | "nexus" | src/platform_win.cpp:300 | no |
| `const:src/platform_mac.mm:563:title-fallback` | @"nexus" (also `src/platform_ios.mm:144`) | src/platform_mac.mm:563 | no |

- Title and body by reason (`src/frame_host.cpp:2066-2078`). `{ai}` is the AI's name with its first letter
  upper-cased. When the server gave text for the mark, that text replaces the body.
- Linux: app name `app-name`, one action `action`. Windows: a balloon on a tray icon whose tip is `tray-tip`; an
  empty title falls back to `balloon-title`. macOS and iOS: an empty title falls back to `title-fallback`. Android:
  Undetermined.

## Launch errors and window names

| key | value | source | configurable |
|---|---|---|---|
| `const:src/main.cpp:1036:hotkey-failed` | "nexus: the overlay hotkey (key code %u) did not register (status %d: %s), so only launching nexus shows the overlay; another app may hold the key: edit overlay_hotkey in the client profile" | src/main.cpp:1036 | no |
| `const:src/main.cpp:1039:hotkey-why` | "another app or the system holds it" or "no global hotkeys" | src/main.cpp:1039 | no |
| `const:src/platform_win.cpp:129:log-footer` | "\n\nnexus writes its errors to " + `<log path>` + "." | src/platform_win.cpp:129 | no |
| `const:src/platform_win.cpp:131:box-title` | L"nexus" | src/platform_win.cpp:131 | no |
| `const:src/platform_linux.cpp:52:notice-title` | "nexus" | src/platform_linux.cpp:52 | no |
| `const:src/main.cpp:2035:restart-failed` | "Restart failed: " + `<why>` + ". This window keeps running." | src/main.cpp:2035 | no |
| `const:src/main.cpp:2278:window-title` | "nexus" (also `src/main_ios.cpp:850`, `src/main_android.cpp:875`) | src/main.cpp:2278 | no |
| `const:src/hotkey_portal.cpp:25:portal-description` | "Show or hide nexus" | src/hotkey_portal.cpp:25 | no |

- `hotkey-failed` is the one launch failure told to the person: Windows, a message box titled `box-title` with
  `log-footer`; Linux, a desktop notification titled `notice-title`; macOS and iOS, stderr only (`showLaunchError` is
  empty: `src/platform_mac.mm:256`, `src/platform_ios.mm:22`).
- `restart-failed`: the problem line when `/restart` fails. `portal-description`: the Linux shortcut dialog's name for
  the overlay hotkey (desktop portal).

## Window commands and other problem lines

Slash commands the window answers itself never go to the AI. When one is typed wrong, or cannot run here, one short line
says what is wrong; the draft stays. Owner (Glenn, 2026-12-01, quoted at `window.star:131`): "Please do not show me
noise like this".

| key | value | source | configurable |
|---|---|---|---|
| `ui_text.restart_unsupported` | "/restart is not supported here yet: quit nexus and start it again. The server and the AIs keep running either way." | config.json | yes |
| `ui_text.quit_unsupported` | "This window cannot quit itself." | config.json | yes |
| `ui_text.help_failed` | "/help: {reason}" | config.json | yes |
| `ui_text.help_missing` | "the client policy gives no help sheet" | config.json | yes |
| `const:src/ui_sounds.cpp:31:quiet-needs-ai` | "Select a connected AI conversation to change its sound." | src/ui_sounds.cpp:31 | no |
| `window.star:_REMOVED_COMMANDS` | "/switch" and "/login": "Use /select <email>." | window.star:99 | no |
| `window.star:_COMMAND_PROBLEMS[/quiet]` | "/quiet takes nothing after it: /quiet mutes sounds and /loud turns them back on." | window.star:134 | no |
| `window.star:_COMMAND_PROBLEMS[/loud]` | "/loud takes nothing after it: it turns sounds back on." | window.star:135 | no |
| `window.star:_COMMAND_PROBLEMS[/quit]` | "/quit takes nothing after it: type /quit alone to quit this window." | window.star:136 | no |
| `window.star:_COMMAND_PROBLEMS[/logout]` | "/logout takes nothing after it: it signs out of this conversation's account." | window.star:137 | no |
| `window.star:_COMMAND_PROBLEMS[/secrets]` | "Use /secrets, /secrets NAME or /secrets set NAME." | window.star:138 | no |
| `window.star:_command_problem[picker]` | "Close the open picker first, then press Enter on " + `<name>` + "." | window.star:147 | no |
| `window.star:_command_problem[other]` | `<name>` + " takes nothing after it." + (" " + `<usage>`) | window.star:149 | no |
| `window.star:restart_words` | "/restart takes nothing after it. It restarts this window only, never the server or any AI's session." | window.star:1097 | no |
| `window.star:logout_hint` | "Press Enter to sign out of the selected account." | window.star:1116 | no |

- `restart_unsupported`, `quit_unsupported`: a platform with no restart or quit (`src/view.cpp:5830`, `:5867`).
  `help_failed`: `{reason}` is the policy's, else `help_missing` (`src/view.cpp:9546`). `quiet-needs-ai`: `/quiet`
  or `/loud` off a connected AI tab.
- `_command_problem[picker]`: `/account` or `/select` with words while a picker is open. `<usage>` is the command's
  first help row as "<form>: <text>" (`window.star:127`). `/help <x>` opens help and `/stop <x>` stops: no line.
  `logout_hint`: Command-Enter on a draft of exactly "/logout".
- Merged, not yet live: #973 makes `_REMOVED_COMMANDS` "/select", "/switch", "/login": "Use /account <email>." and
  `_command_problem[picker]` `/account` only. #990 (4badcade): `logout_hint` reads "Press Enter to log out of the
  selected account." (Starlark; may be live by client hot reload, cannot tell).

## Help sheet

Command-? (Command-Shift-/) opens the help sheet: a full-window card listing the slash commands and keys in groups
(layout, colours, key names and keys: 07-cards-menus-bars-a.md). Escape closes it. Its words are below. The shipped config
has no `help` key: every `help.*` value is the Starlark default, configurable as `help.<key>`.

| key | value | source | configurable |
|---|---|---|---|
| `help.title` | "nexus help" | window.star:371 | yes |
| `help.intro` | "" | window.star:372 | yes |
| `help.close_text` | "Close" | window.star:373 | yes |
| `help.version_format` | "nexus v{version}" | window.star:376 | yes |
| `help.more_title` | "More" | window.star:377 | yes |
| `window.star:intro` | "Type to talk to this tab's AI: " + `<keys>` | window.star:617 | no |
| `window.star:intro_hold` | `<submit>` + " queues, " + `<send>` + " sends." | window.star:614 | no |
| `window.star:intro_send` | `<send>` + " sends." | window.star:616 | no |
| `help.sections[all].title` | "" | window.star:303 | yes |
| `help.groups` titles | "Essentials", "AI", "Sound", "Prompt", "Tabs", "Conversation", "Model and account" | window.star:311-326 | yes |

- Title: `version_format` with the running version ("nexus v1.0.19"); `help.title` when the version is unknown or the
  format is "" (`window.star:630`). Close: the close key's name and `close_text` (`:635`).
- Intro: `help.intro` when set, else `intro`. With `hold_on_enter` true (shipped) the keys part is `intro_hold`: macOS
  "return queues, ⌘ return sends."; Linux and Windows "Enter queues, Alt+Enter sends.".
- `more_title`: a last group for rows no group takes (empty in vanilla).

### Command rows (`_COMMAND_HELP`, `window.star:65-86`)

Each row: the form as typed (drawn as a key) and its text. A fork rewords or adds rows with `command_help`
(`{"<form>": "<text>"}`), so each text is configurable as `command_help["<form>"]`.

| key | value | source | configurable |
|---|---|---|---|
| `command_help["/clear"]` | "Clear conversation" | window.star:66 | yes |
| `command_help["/compact"]` | "Compact conversation" | window.star:67 | yes |
| `command_help["/goal <text>"]` | "Set goal" | window.star:68 | yes |
| `command_help["/goal"]` | "Show goal" | window.star:69 | yes |
| `command_help["/goal clear"]` | "Clear goal" | window.star:70 | yes |
| `command_help["/stop"]` | "Stop AI" | window.star:71 | yes |
| `command_help["/model <model> <effort>"]` | "Switch model" | window.star:74 | yes |
| `command_help["/effort <level>"]` | "Set effort" | window.star:75 | yes |
| `command_help["/select <email>"]` | "Select account" | window.star:76 | yes |
| `command_help["/logout"]` | "Log out" | window.star:77 | yes |
| `command_help["/usage"]` | "Show usage" | window.star:78 | yes |
| `command_help["/info"]` | "Show info" | window.star:79 | yes |
| `command_help["/help"]` | "Show help" | window.star:80 | yes |
| `command_help["/quiet"]` | "Mute sounds" | window.star:81 | yes |
| `command_help["/loud"]` | "Unmute sounds" | window.star:82 | yes |
| `command_help["/restart"]` | "Restart window" | window.star:83 | yes |
| `command_help["/close"]` | "Close session" | window.star:84 | yes |
| `command_help["/quit"]` | "Quit window" | window.star:85 | yes |

"/goal" (show) is never listed (`_UNLISTED_FORMS`, `:103`); /help, /restart, /close and /quit are left off
(`_HELP_UNLISTED`, `:562`); /account and /secrets have no row (`_UNLISTED_COMMANDS`, `:94`). Each text is also the
usage part of `_command_problem`. Merged, not yet live: #973 replaces the /select row with `"/account <email>"`
"Switch account"; #942 adds `"/name <words>"` "Name session".

### Key rows (`_help_key_rows`, `window.star:438-552`)

One row per idea, its keys taken from the live bindings (which keys, and which rows the sheet leaves off: 07 and 10).
The texts are Starlark literals with no config key.

| key | value | source | configurable |
|---|---|---|---|
| `window.star:keyrow.send_now/force_send/hold` | hold_on_enter true: "Send queue", "Force full send", "Add prompt to queue"; false: "Send prompt", "Add prompt to queue" | window.star:458-463 | no |
| `window.star:keyrow.essentials` | stop "Stop AI"; escape "Close menu or hide nexus"; overlay "Show or hide nexus"; help "Show help" | window.star:465-469 | no |
| `window.star:keyrow.ai` | model/effort "Choose " + `<kind>`; account_switch "Switch account (empty prompt)"; picker "Move, pick or close menu"; complete "Complete model or effort"; limit_account "At limit: other account"; limit_model "At limit: other model"; account_shortcut "Account: " + `<command>`; account_picker_shortcut "Account menu: " + `<command>` | window.star:473-485 | no |
| `window.star:keyrow.tabs` | tab_select "Go to tab 1 to " + `<n>` (else "Go to tab by number"); tab_step "Previous or next tab"; session_new "New session with this AI"; terminal_open "Open terminal"; tab_close "Close terminal"; tab_move "Move tab left or right"; dashboard_reload "Reload dashboard"; tab_type ("Open", "Close" or "Run") + " " + `<title>` | window.star:490-507 | no |
| `window.star:keyrow.reading` | scroll_page "Scroll page"; scroll_top "Go to oldest"; scroll_bottom "Go to newest"; hide_mode "Hide or show AI chatter"; quote_click "Quote in prompt" (key text "double-click"); select_message "Select message"; quote_selected "Quote or drop selection"; copy_message "Copy message" | window.star:512-520 | no |
| `window.star:keyrow.find` | find_open "Find in conversation"; find_next "Next match"; find_previous "Previous match"; find_bar_step "In find: next or previous"; find_bar_close "Close find" | window.star:523-528 | no |
| `window.star:keyrow.editing` | newline "New line"; clear_draft "Clear prompt, queue and attachments"; select_edge "Select to start or end"; word_move "Move by word"; word_delete "Delete word"; line_move "Move up or down"; clipboard "Copy, cut or paste"; remove_attachment "Remove attachment" | window.star:530-544 | no |
| `window.star:keyrow.window` | zoom_in "Larger text"; zoom_out "Smaller text"; hide_app "Hide nexus (keeps running)" (macOS and iPad only) | window.star:547-551 | no |

Merged, not yet live (#996): rows session_step "Session menu: previous or next", session_archive "Archive session" and
prompt_history "Prompt history (empty prompt)"; Go to oldest and newest move to Command-Option-Up/Down and are listed.

## Clock and tab names

| key | value | source | configurable |
|---|---|---|---|
| `clock.weekdays` | ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"] | config.json | yes |
| `clock.months` | ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"] | config.json | yes |
| `clock.am` | "AM" | config.json | yes |
| `clock.pm` | "PM" | config.json | yes |

- These fill the tab strip's clock (format and placement: 03-chrome-roles-glyphs-a.md) and the credits reset line. The
  fallbacks at `window.star:10-11`, `:19` and `src/ui_settings.h:62` (`UiClockNames`) are the same.
- Tab labels (`window.star:741`): an AI's name with its first letter upper-cased; the dashboard's `tab_labels.sprint`;
  a terminal's program title, else `const:src/remote_terminals.cpp:294:title`.

## Disagreements

1. `ui_text.secret_requested_by`, `secret_requested_by_app` (config.json) are read nowhere; C++ prefixes `<asker>` +
   ": " (`src/view.cpp:9564`) and nothing for nexus.
2. `window.star:_COMMAND_PROBLEMS[/secrets]` (`window.star:138`) copies `ui_text.secrets_usage`.
3. Same words twice: `window.star:774` "Hide mode" = `ui_text.hide_mode_item`; `window.star:974` "Model"/"Effort" =
   `ui_text.model_item_unknown`/`effort_item_unknown`; `src/hotkey_portal.cpp:25` = `window.star:467` "Show or hide
   nexus"; `window.star:77` "Log out" = `ui_text.sign_out_title`.
4. Keyboard first (Glenn, 2026-12-05: "Everything being keyboard navigable FIRST"): `ui_text.secret_reveal` reveals
   only while a pointer holds the button (`prUiIsPressed(ui, reveal, 0)`, `src/view.cpp:6983`); no key reveals.

## Merged, not yet live

Notes stand inline under each item. Pointers: Secrets (#1005, #990); Server and connection (#1005, #979); Window
commands (#973, #990); Help sheet (#973, #942, #996).

## Not yet configurable

Every row marked `no` above. Grouped:

- Vault and ask: `src/view.cpp:6946`, `:6984`, `:9563`.
- Connection: `src/sync/client.cpp:20-26`, `src/sync/formats.cpp:22-32`, `src/frame_host.cpp:201-205`.
- Server dialog: `src/main_ios.cpp:192`, `src/main_android.cpp:495`, `src/server_choice.cpp:35-90`.
- Service tabs: `window.star:859`, `src/frame_host.cpp:1707-1721`.
- Dashboard: `src/board.cpp:537`, `:1024-1029`.
- Terminals: `src/remote_terminals.cpp:128-294`, `src/sync/terminal_state.h:76`, `src/terminals.cpp:240`,
  `src/terminal_launch.cpp:156-189`.
- Phone and voice: `window.star:773-774`, `src/view.cpp:1024-1111`, `src/voice/*`, `cmake/ios_info.plist.in:92-98`.
- Notifications: `src/desktop_notify.cpp:404-410`, `src/platform_win.cpp:282-300`, `src/platform_mac.mm:563`,
  `src/platform_ios.mm:144`.
- Launch and window names: `src/main.cpp:1036-1039`, `:2035`, `:2278`, `src/platform_win.cpp:129-131`,
  `src/platform_linux.cpp:52`, `src/main_ios.cpp:850`, `src/main_android.cpp:875`, `src/hotkey_portal.cpp:25`.
- Command problems: `src/ui_sounds.cpp:31`, `window.star:99`, `:134-149`, `:1097`, `:1116`.
- Help intro and key rows: `window.star:458-551`, `:614-617`.

## Undetermined

- Android notifications: no notification path found in `src/main_android.cpp`.
- Link-layer problem text (ssh and mosh failures, host-key changes) that fills `<problem>` in
  `const:src/sync/client.cpp:22:failed` comes from `src/link/*`; not catalogued.
