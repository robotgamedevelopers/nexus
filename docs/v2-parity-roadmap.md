# From Nexus Core Preview 1 to everyday v1 parity

**December 21, 2026. Keep v1 as the working desktop.** A separate v2 profile can exercise the basic prompt,
stream, reconnect and reopen path. In the preview, Enter can send something a v1 user expects to hold.
On [the parity branch](https://github.com/robotgamedevelopers/nexus/pull/2138) Enter holds plain text.
The branch also handles nudges and restarts the window runtime locally. **Avoid typing `/restart` on the older preview**.
There it can stop an AI. Nothing here switches the production desktop or imports live data.

Use [v1 main at 73f5e722b](https://github.com/robotgamedevelopers/nexus/tree/73f5e722b) as the default,
including #2127 and #2128 after v1.0.80. Match what the person sees and what happens to the AI, including timing,
failure text, stored state and recovery. Where Glenn has chosen a newer behavior, record the decision alongside
the old behavior. Leave ambiguous changes for him to decide. New capabilities can coexist with the v1 defaults.

## What we have

- At `a612c54e4`, Vision passed **224/224 selected checks** and **43/83 v1 comparisons**. The
  [results by test](parity/2026-12-21-results.tsv) identify the 40 failures. Four tests occur in both groups.
  These totals measure test outcomes. They do not give a percentage of application features complete.
- The [core implementation checklist](v2-core-verification.md) is 12/12. The [preview](https://github.com/robotgamedevelopers/nexus/releases/tag/v2.0.0-core.1)
  at `07f1db52c` includes the remote window change in [#2137](https://github.com/robotgamedevelopers/nexus/pull/2137).
  The shared v2 base at `e78f32ba9` has the same core. Track the application separately.
- The preview has scripted Claude and Codex conversation tests, durable sessions, sync, a remote window,
  server-side filtering of marked peer traffic, a bus, native tools and a reloadable Starlark layer.
  Direct and relayed travel checks used controlled links. The physical Studio-to-Mac trial remains open.
- The parity branch carries subsequent changes. `32ffd6121` restores medium effort for Muse Wonder by default.
  `3323f2afb` restores local text holding on the supervised desktop and remote Mac. Embedded hosts opt in.
  The [desktop test](../app/tests/engine_desktop_held_composer_test.cpp) uses a mock provider and two reopens.
  The branch also removes the old per-author board and work declaration limits. These changes came after the preview tag.
- Earlier, on the application tree at `c6a29560c`, **211 selected Linux checks passed** on Vision. The separate
  current-v1 board comparison passed 288/288. The corresponding timer comparison passed 170/170.
  The Mac entry point passed a syntax check. A physical Mac session with live providers remains unverified.
- In that earlier run, **two of nine frozen comparisons passed** (health and duty). The [comparison table](v2-v1-coverage.md#december-21-parity-branch)
  explains why the old board, timer and child batch expectations conflict with current v1. Keep those historical
  snapshots and follow the current behavior. Stop, provider restart, registry and UI differences remain open.

### Implementation since the preview

- `f9526809d` adds desktop text sends and queue controls, Help, window restart, quiet controls, session creation and naming, `/agents`, visible Find and filtering of hidden traffic on the server. It includes Muse admission retries and Grok child effort settings.
- `7e9aa93c8` adds `/compact`, remote Mac `/quit`, delayed Stop receipt handling and the account-switch wake in the driver manager. The live account picker still needs an authorized account binding. Vision passed 220 selected checks and 12 of 74 separately registered parity tests on this revision.
- `53eb883a0` and `a612c54e4` add session merge and archive routing, dashboard profiles, per-session notification selection,
  live agent totals above eight, and reconciliation of stale Codex children. Keep the remaining merge, restart
  and provider differences open. Test on the actual desktop before switching.
- The [comparison ledger](v2-v1-coverage.md#parity-implementation-on-december-21) records the integration results. Compare the same tests by name when the suite grows. The historical comparisons include assumptions that changed in v1 itself.

## Order of work

Complete A1–A3 before relying on v2 to control live work. Run A4 and B1 alongside them. Start a parallel
daily trial once the user's prompts, queue, interruptions, session changes, desktop controls, selected providers
and required tools work in separate state. Keep the original installation available. Finish B–D for all
supported workflows and E for a safe switch. Rehearse transfer on disposable copies later. A trial never moves
the production store.

Each row below describes an observable finish condition. A gap identifies a concrete difference.
A check identifies behavior that still needs comparison through the shipping application. Where both occur,
finish the code first and reuse the focused fixture or manual check. A helper or a mock can demonstrate a part.
Only mark the workflow complete when the default application reaches that behavior.

### A. Control a conversation

| ID | What remains | Finish condition |
|---|---|---|
| A1 | **Partial.** [Plain text](parity/prompt.md) supports local holds, dashed previews, full send, nudges and person-only queue takeover. Finish paste, quotes, images, rich held editing and binding overrides. Verify each provider handles steering and refusal correctly. | Enter accumulates paragraphs locally with one blank line. Empty Enter releases once. Command-Enter with a fresh draft sends normally. With held or unread work it includes the draft last and nudges. Force send, cosmetic nudge and busy takeover follow the table. No duplicate on late echo, rejected send, disconnect or reopen. Keep drafts isolated per session. |
| A2 | **Partial.** [Five commands](parity/keys.md#typed-command-inventory) remain unavailable in the stock router. Complete account and archive operations, goal presentation and cancellation, terminal, secrets and update. Local `/quit` needs a server that can survive window exit. | All three send chords run known commands immediately even while busy or signed out, leaving held text intact. Unknown slash lines remain ordinary text. Make, name, pick, load, merge, clear and close sessions as in v1. Protect drafts, archived sessions, model and effort. Check last-session close, invalid arguments and close-all during a turn. Restore goal repeats and cancellation by Command-Delete. |
| A3 | **Partial.** [Typed restart](../app/engine/engine.cpp) recreates the window runtime in place. `/stop` and `/stop all` target the AI’s sessions. Finish native relaunch and durable driver receipt tracking for previously handed-off mail. | Relaunch the window during a reply with the same AI process, conversation and held draft. Stop cancels the intended work and self-wakes, holds peer mail in order through restart and resumes with the person's prompt first. Never report driver receipt until the driver durably accepts it. Check pending restart and ended-work replies separately. |
| A4 | **Partial.** [Transcript](parity/transcript.md) and [words](parity/words.md). Carry rich entry types through sync to paint. The desktop currently rejects quoted sends. Finish tool groups, notices, goal and usage cards, Markdown, inline pictures, selection, copying and quoting. | Compare live and reopened sessions, long scrollback, Find, hide mode, delayed replies and exact empty/error states. Preserve the original reply-image order, size limits and fallbacks. Add workspace-relative images (#2077) alongside absolute paths. Omit hidden peer content on the wire, including resync, and keep visible replies intact. |

### B. Work with AIs and friends

| ID | What remains | Finish condition |
|---|---|---|
| B1 | **Check and connect.** Claude and Codex launch, refusal, sign-in, switching, settings, quota, goal, compact, resume and update behavior. Preserve account capacity and keep children alive through a refused parent turn. | Run both configured providers side by side. Change tabs while streaming, switch the selected account, stop and resume, reconnect and reopen. Check the right session, one prompt, exact failure text, usage without waiting for a model and no replay. |
| B2 | **Partial.** Grok, Muse and Antigravity require separate paths for permissions, project tools, images, sign-in, account limits, fallback, steering and resume. Muse correlates explicitly rejected requests for bounded retry. Finish the sign-in approval sweep and verify live recovery under #2127. | Run each provider's turn, child, interruption, resume and refusal scenarios. Check Muse Spark and Wonder defaults and explicit effort, Grok result limits, and one Antigravity project server with tools available to the intended caller. |
| B3 | **Partial.** The offline broker exercises Grok workers, effort and restart. Connect the live conversation-bound project tool and worker host. Provide child model, effort, tools, count, stall and results through parent completion. | Share slots with native children. The controlled test admits 1,500 tasks with 1,024 running and 476 queued. Repeat with a smaller configured ceiling, refill, wait by ID, cancellation and restart. Preserve terminal results and keep workers at depth one. Retire the old 256-task expectation for current v1. |
| B4 | **Check.** Bus send, blobs, tab addresses, receipts, leases, duty, presence, health, friend changes, house mail, ownership, return briefs and notices. | Exercise two real sessions. Include offline, stopped, off duty, returned and stalled states. Include more than 32 open declarations per owner (#2128). Verify delivery, ordering, accurate counts, no self-delivery, deduplication and no session creation by a peer. Compare sender and recipient views. |
| B5 | **Check.** Board, timers, scheduled asks and attachment handling. The current timer fixture accepts message 51. | Keep more than 50 open posts per author with the newest 20 in the short view (#2128). Post, save and race two takes with real callers and visibility rules. Schedule, cancel, replace and reopen timers. Check overdue grouping, repeat cadence, session targeting and one catch-up after downtime, including a busy or stopped recipient. |

### C. Run the team's existing tools

| ID | What remains | Finish condition |
|---|---|---|
| C1 | **Check and connect.** Compare [tool discovery and execution](parity/coverage.md#tool-catalog) through each supported harness, including native tools and the installed helper path. | Exercise the user's real shell, repository, collaboration and project workflows with isolated data. Match names, argument shapes, output, error redaction, deadlines, cancellation and role-specific availability. Check missing helpers without contacting external services. |
| C2 | **Gap.** Resolve the remaining registry comparison differences individually. Preserve local configuration versus fleet registry, roster and seat ownership, named grants, account changes, credential prompts, isolation and audit behavior. | Verify writes survive reopen and affect the intended store. Check denied calls, locked fields, duplicate identities and removed seats. Keep server-owned options and private values protected. Refer policy conflicts for a decision before changing protections. |
| C3 | **Check.** Carry over existing SSH, remote jobs, fleet plays, host identity, deployment login and remote restart workflows. | Run a job elsewhere, disconnect, rejoin, recover its output and release capacity once. Check cancellation, output limits, helper installation and failure reporting. The new [fleet scheduler](v2/fleet-child-placement.md) is additional work. |

### D. Restore the everyday desktop and other clients

| ID | What remains | Finish condition |
|---|---|---|
| D1 | **Gap.** [Customization and toolkit](parity/customization.md). Resolve the six frozen UI differences. The current validator covers 21 of 60 v1 setting groups. Restore the other 39 with working consumers. Connect accepted edits to the actual window and local history, keeping the shipped bundle, applied rules, local layer and preferences in order. | Change a setting with the window open, observe a changed frame, undo, reopen, then load an invalid bundle. Keep the last good appearance, settings locks, shortcuts, focus and drafts through the failure. Check profile overrides and dashboards. |
| D2 | **Partial.** [Chrome and sound](parity/chrome.md), [activity](parity/activity.md) and [cards](parity/cards.md). The branch adds narrow tabs, Escape undo, modal Help, credit lights, quiet controls and remote Mac audio. Finish native overlay, terminal, notifications, local sound output, editable cues and reduced motion. | Launch hidden, toggle and dismiss, navigate once per press, undo terminal close with scrollback, and swap chats under load. Verify modal focus, narrow widths, light states, one cue per event and notification clicks into the correct session. |
| D3 | **Check by platform.** Mac first, then Wayland, Windows with WSL, phone, tablet and watch. Include access prompts, startup, touch menus, device links, voice, attachments and notifications. | Follow the same session across reconnects. Verify platform input, layout, backgrounding and recovery. Run the [remote desktop trial](v2-desktop-acceptance.md#persistent-remote-desktop) with UDP blocked and one usable fallback connection. Keep multi-hop routing outside parity. |

### E. Preserve work through updates and switching

| ID | What remains | Finish condition |
|---|---|---|
| E1 | **Check.** Store ownership, config restore, timestamps, cleanup, crash recovery, application upgrades and rollback. Live driver continuity across actual application replacement remains distinct from helper-level adoption. | Reopen after an interrupted write and upgrade without losing queued prompts, held drafts, messages, terminal output or provider identity. Keep one writer. Verify that a deferred upgrade leaves active work alone and a failed upgrade restores service. |
| E2 | **Later.** Packaging, setup, update, distribution to friends, platform checks and reversible migration. [Live cutover](../app/migration/CMakeLists.txt) defaults off. | Install into a clean profile, exercise setup, update and rollback. On disposable data, verify the migrated conversations, accounts, settings, board, timers and jobs in the running window, then reopen and roll back. Leave v1 untouched during parity development. |

## December decisions

Glenn resolved [ten questions](ui-spec.md#decisions-on-december-21). Apply those choices even where historical
fixtures differ. They include server-side omission of hidden transcript content, Find over visible text, and
Escape restoring the original session and tab. [#2139](https://github.com/robotgamedevelopers/nexus/pull/2139)
proposes the corresponding removal of the obsolete close confirmation and the logout wording on v1.

## Keeping the plan current

The [assigned inventory](parity/coverage.md) and [UI comparisons](ui-spec.md#which-version-to-follow) are the detail behind these rows.
The [history](v2-v1-coverage.md) records the first-parent changes. Keep [28 pinned work branches](v2-port-heads.tsv)
as sources to compare against the actual integrated tree. Check the application path before importing an older patch.
W proposals and version-only commits carry no automatic feature obligation.

Run `python3 docs/parity/check.py` in a full checkout with v1 history and tags.
Pass `origin/main` to compare a newer local main reference. The check accounts for history, inventory and numbered
sections. It cannot detect a behavioral change inside a previously mapped section. For that, compare the v1
[owner rules by line range](parity/coverage.md#owner-rules),
the relevant chapter, shipped code and a user-visible scenario. When closing a row, record the revision, test
or observation, path through the application and any accepted difference. Report the remaining workflows
individually. The core percentage and fixture pass rates measure different things.
