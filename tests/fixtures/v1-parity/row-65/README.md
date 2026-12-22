# v1 parity fixture, PORTS row 65: one Linux hotkey owner for setup and the window

PORTS row 65 (v1.0.72, main PR #1859, commit 416a61f2a; read at main 01058c7a, the same at v1.0.80, `6f6b54693`): "Linux: setup and the window agree
on the global hotkey's owner". The done check is "setup taking the hotkey makes the window not register it, and
the reverse". v2 home: `core/window/linux.cpp` and setup.

In v1 one pure decision (`src/linux_hotkey.h`) is shared by both sides:
- setup (`src/server/setup.cpp:1371-1392`) binds Alt-` itself on GNOME (gsettings) and KDE (kglobalaccel), and on
  every other desktop prints one manual "hotkey: " line;
- the window (`src/main.cpp:1118`, `src/hotkey_portal.cpp:287-290` `portalHotkeyWanted`) asks the GlobalShortcuts
  portal for the key everywhere except GNOME and KDE.

All data is synthetic (the toggle path uses an invented home, `/home/ada`).

| file | cases | what it pins | v1 source |
|---|---|---|---|
| `session.tsv` | 8 | the session string setup reads: `XDG_CURRENT_DESKTOP` if non-empty, else `Hyprland` when `HYPRLAND_INSTANCE_SIGNATURE` is non-empty, else `sway` when `SWAYSOCK` is non-empty, else empty | `src/linux_hotkey.h:12-17` `hotkeySession`; `src/server/main.cpp:431-432` |
| `desktops.tsv` | 25 | per session string: the desktop class (first supported colon-separated name, case-insensitive; `gnome-classic` and `gnome-flashback` are GNOME; unknown names skipped; none = `other`; empty = `unset`), whether the window asks the portal, what setup does with and without gsettings answering | `src/linux_hotkey.h:20-36` `hotkeyDesktop`; `src/hotkey_portal.cpp:287-290`; `src/server/setup.cpp:1373-1392` |
| `steps.tsv` | 8 | the exact line setup prints per class when it does not bind (toggle = `/home/ada/.nexus/server/current/bin/nexus --toggle`) | `src/server/setup.cpp:396-417` `hotkeyStep`, the `"hotkey: "` prefix at 1386 and 1392 |

Total: 41 cases.

`desktops.tsv` column `agree` is `yes` where never both setup binds and the window asks the portal. One row is
`v1-overlap`: an empty session (no `XDG_CURRENT_DESKTOP`, no marker, for example setup over ssh) with gsettings
answering: setup binds GNOME's key and a window started with the same empty environment would still ask the portal
(`portalHotkeyWanted(nullptr)` is true). That is v1 as shipped; the fixture records it, it does not fix it.

The unit cases in #1859 (`tests/window/hotkey_portal_test.cpp:52-61`, `tests/server/setup_functional.cpp:1087-1090`)
are all included in these tables.
