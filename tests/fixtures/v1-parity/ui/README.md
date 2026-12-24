# v1 parity fixture: nexus_ui

v1's behaviour for `nexus_ui` (show, set, unset, undo and history of the person's customization layer of the window;
the window's validator refusing a bad value; locked rules readable and never set), as data. Recorded from release
v1.0.80 (`6f6b54693`). The behaviour test that drives v2's MCP surface with it is
`tests/behaviour/v1-parity/ui/ui_parity_test.cpp`.

Line numbers cited here are main `01058c7a`'s (v1.0.73), where the cases were first written; the cited code gives the
same answers at release v1.0.80 (`6f6b54693`), against which the fixture was checked again on 2026-12-22.

## Files

- `cases.json`: the fixture. `tools_list` (1 case) and `steps` (58 cases, run in order on one client home), 59 in all. It stays what `gen_fixture.py` writes from main. A v2 difference does not go in this file.
- `overrides.json`: the six deliberate v2 differences (T01, C03, C13, C20, C21, D02). v1_parity_ui applies each patch from the shared loader (`tests/behaviour/v1-parity/common/overrides.h`) and prints `v1_parity_ui: named difference: <case>: <reason>`. The file is `about` plus `overrides` of `case`, `reason`, and a JSON merge patch. A missing file would mean no overrides.
- `gen_fixture.py`: writes `cases.json` (`gen_fixture.py <nexus checkout> 6f6b54693 > cases.json`, v1.0.80). It is a
  line-for-line model of v1's code path, listed below; it reads `policy/rules/config.json` (the shipped config `show`
  reads) and `drivers/rpc/nexus_rpc/tools.json` (the tool's listing) from that commit.

## Shape of a step

```
{"id", "why", "source": [main paths and lines],
 "seed": {"layer", "history"}?        files written (text) or removed (null) in {DIR} before the call
 "arguments": {...}                    the tools/call arguments of nexus_ui
 "expect": {"isError", "match", "text", "json"?, "absent"?}
 "after": {"layer", "history"}}        {DIR}/ui-layer.json and ui-layer-history.jsonl after the call (null: no file)
```

`match` is `exact` (the whole text), `prefix` (the text starts so; used where the rest is a serde_json parse message)
or `json-subset` (the text is `text` then JSON holding every member of `json`, arrays element by element, and none of
the `absent` paths; used for `show` with no key, whose answer carries the whole shipped config).

Placeholders: `{AI}` the AI the server binds (never an argument), `{HOST}` the server machine's gethostname(2)
(`this server's machine` when it fails), `{DIR}` `$HOME/.nexus/client`, `{TIME}` any UTC `YYYY-MM-DDTHH:MM:SSZ`.
Synthetic names only: the AI `quill`, the person `sam`.

## Where each rule comes from (main 01058c7a, the same at v1.0.80)

| Cases | Behaviour | Source |
|---|---|---|
| T01 | Listed as `nexus_ui` with v1's description and input schema (action enum show/set/unset/undo/history; key 256, value 16384, who 256; additionalProperties false) | `drivers/rpc/nexus_rpc/tools.json:1120-1153`; `drivers/claude/src/house.ts:509-523` |
| A01-A07 | Argument shape, refused before anything is sent: `Unknown field "<k>".`, `Unknown action "<a>": use show, set, unset, undo or history.`, `<k> is text.`, `<k> is <n> bytes; at most <limit>.`; checked in that order (fields, action, then key, value, who) | `drivers/claude/src/house.ts:21-24,335-341,391-407`; `drivers/rpc/nexus_rpc/house_tool.py:268-275,331-344` |
| B01-B09 | Verb checks before the layer: history takes no key; set/unset need a key (said before who); undo takes no key; set needs a nonempty value; a change needs `who` | `src/server/ui_call.cpp:54-89` |
| all | An answer is `The window on {HOST} ({DIR}): ` + the layer's JSON (isError false); a refusal by the layer is `nexus_ui refused on {HOST}; the window keeps the last good settings: ` + why (isError true) | `src/server/ui_call.cpp:48,90-101`; `src/server/server.cpp:847-860` (HOME, host) |
| C04, C07, C10-C12 | `value` is JSON when it parses as JSON, else the bare word as a string | `src/server/ui_call.cpp:83-84` |
| C01, C25, C33 | `history`: `{"history":[entries],"ok":true}`, every applied change, refusals never logged | `policy/native/src/lib.rs:886`; `ui_layer.rs:173-182` |
| C04-C12, C23-C32, D01 | set / unset / undo: `{"entry":{...},"ok":true,"text":"<key>: <before> -> <after>."}` or `"Undid change <n>: <key> is <value> again."`; "the shipped default" for none; the entry's n, time, who, ai, verb, key, before?, after?, undoes?; the layer written pretty, one compact history line appended | `policy/native/src/lib.rs:886-904`; `ui_layer.rs:108-114,138-170,220-269` |
| C26-C32 | undo takes back the last set or unset still in effect; an undo is never itself undone; undo of a first set removes the key and the objects it emptied | `ui_layer.rs:185-197,240-249` |
| C24 | unset of a key the layer does not hold is still a logged change | `ui_layer.rs:226-238,254-266` |
| C02 | `there is nothing to undo` | `ui_layer.rs:241` |
| C03, C05, C08, C19, C20, E07 | `show key`: `{"effective"?,"key","locked":null or why,"note"?,"shipped"?,"yours"?}` | `ui_layer.rs:273-293` |
| D02 | `show`: `{"effective":{client keys only},"locked":[{key,why}...15],"yours":{layer}}` | `ui_layer.rs:294-300` |
| C06, C09 | The window's validator refuses: `the window refuses it: <why>. Nothing changed; the last good setting stays`; nothing written | `policy/native/src/lib.rs:888-893`; `src/ui_layer.cpp:23-31`; `src/window_app.cpp:504-507,1288-1294` |
| C13, C21 | A key that is not the window's: `"<first part>" is not a setting of the window. The window's settings are: <the 60 client keys>` | `ui_layer.rs:21-35,65-71` |
| C14 | `"<key>" is not a setting's key: dot-separated names, such as transcript_style.scanner_motion` | `ui_layer.rs:59-64` |
| C15-C19 | Locked rules (15, AGENTS.md "How nexus behaves"): `<key> is locked: <why>. Only the owner changes a locked rule.`; a parent holding one: `<key> holds <locked>, which is locked: <why>. Set <key>'s other fields one at a time, as <key>.<field>.`; readable through show | `ui_layer.rs:40-56,76-90,230-232` |
| C22 | `who` of spaces passes the server's check and the layer refuses: `the request needs "who"` | `ui_layer.rs:207-213` |
| E01-E07 | A hand-edited or damaged layer refuses every verb, show and history too, and is left as it is: dashboards in the layer, version not 1 (missing reads as 0), settings not an object, layer or history not JSON | `ui_layer.rs:93-106,173-182`; `lib.rs:864-875` |

JSON text is serde_json's without `preserve_order` (main `policy/native/Cargo.lock`: serde_json has no indexmap):
object keys sorted, compact; `ui-layer.json` pretty with two spaces and a final newline.

## What the fixture leaves out, and why

- The window's validator is not modelled whole: C06 and C09 carry the two messages `src/window_app.cpp` gives
  (`transcript_style.scanner_motion must be "ease" or "linear"`, `overlay_opacity must be a number from 0 to 1`);
  every other value the scenario sets is one v1's window takes. v1's own test checks C06's text by substring
  (`tests/window/ui_layer_test.cpp:83,167-169`).
- The live-session refusals of the driver (`Use this from a live nexus session...`, `This nexus server does not offer
  nexus_ui (it has no window).`, `src/server/drivers.cpp:2727-2740`, `drivers/claude/src/driver.ts:1040-1050`) and
  the server with no window (`ui_call.cpp:49-53`): they depend on the session and the program, not on the call.
- That a change is live at the window's next frame (`tests/window/ui_layer_test.cpp:74-113`): a window test, not the
  MCP surface.
## This CI job

`v1_parity_ui` is labelled `v1-parity-not-run`. The binary stays out of `v1_parity_tests` because a cold release build of `nexus_app_starlark` does not finish inside the job's 2 minutes (`tests/behaviour/v1-parity/CMakeLists.txt`). It runs in a job that does not build starlark inside those 2 minutes, or in this job once that build is kept warm. Before the binary was left out it ran, 54 of 60. The label is not a silent skip: the gate and the inverse both leave it out, and a configure-time skip anywhere else is a configure error.
