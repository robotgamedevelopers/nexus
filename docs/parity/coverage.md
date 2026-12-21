# Inventory by parity task

Each source item has one primary task in the [roadmap](../v2-parity-roadmap.md). Some need several tasks.
For example, B3 owns child execution, B4 owns its display in presence and D2 owns the lights.
The tables track scope only. A passing fixture, implemented helper or previous branch does not close a task.

## Feature table

Use the IDs in [PORTS](../../PORTS.md#feature-table) verbatim. The 89 W rows below also cover build and operational work.
Use the [proposed cards](../../PORTS.md#proposed-new-cards-rows-no-running-card-covers) for historical implementation notes.

| Task | Features |
|---|---|
| A1 | P36 t-v2-held-blank-line t-v2-turn-boundary-order t-v2-large-pasted-images |
| A2 | P33 P34 P35 P43 P48 t-v2-retire-session-open t-v2-merge-keeps-archived t-v2-fresh-drops-declarations t-v2-new-terminal-close t-v2-slash-any-send-key t-v2-reload-after-closed-load A1870 |
| A3 | P13 P23 P26 P49 P50 t-v2-stop-blank-slate t-v2-stop-all-last-tab t-v2-stay-stopped t-v2-merge-close-all-stop t-v2-ended-work |
| A4 | P46 P47 P51 |
| B1 | P3 P6 P9 P15 P37 S8 t-v2-session-model-effort t-v2-provider-notices t-v2-usage-card-locked t-v2-usage-never-waits t-v2-fable-catalog t-v2-claude-oauth-check t-v2-claude-resume-notfound t-v2-codex-account-budget t-v2-device-flow-at-once |
| B2 | P2 P4 P7 P8 P11 P12 P16 P18 t-v2-antigravity-edges t-v2-antigravity-verify t-v2-agy-g1-credits t-v2-muse-fixes |
| B3 | P1 P17 t-v2-kept-host-tool-calls t-v2-child-counts t-v2-sentence-cut |
| B4 | P10 P21 P22 P25 P27 P29 S1 S7 F1 t-v2-no-self-delivery t-v2-who-children t-v2-friend-notes-collapse t-v2-bus-status-both t-v2-return-brief t-v2-own-release-ended-work t-v2-house-receipt t-v2-offduty-goal-order t-v2-availability-and-health A1888 |
| B5 | P19 P20 P24 P28 A1780 t-v2-overdue-timers-one-turn t-v2-board-attachments-confined |
| C1 | P5 P60 P61 P62 S2 S5 F5 t-v2-project-tools t-fa-hook-kept A1783 |
| C2 | P14 P52 P53 P56 P68 P69 P71 S3 F3 t-v2-api-key-trim t-v2-walled-refusal-way-out t-v2-wall-broker-hardening t-v2-git-grant-close A1713 |
| C3 | P57 P58 P59 S4 S6 F4 t-v2-fleet-vault-job t-v2-fd-budget |
| D1 | P30 P31 P32 P39 P42 |
| D2 | P38 P40 P41 P45 t-v2-grey-pip t-v2-tab-wrap t-v2-one-selection-dialog t-v2-terminal-undo-close t-v2-window-audit-fixes |
| D3 | P44 P63 P64 P65 P66 P67 P70 t-v2-macos-tcc-reset t-v2-tcc-preflight t-v2-client-hardening t-linux-needs-sandbox-first t-linux-setup-undo-lines t-android-links-browser |
| E1 | P54 P55 F2 A1731 A1710 t-v2-server-audit-fixes t-v2-swap-after-archive t-v2-one-client-home |
| E2 | G1 G2 t-v2-install-audit-fixes t-v2-deploy-window-first t-v2-version-and-hello |

## W rows

These are unmerged proposals. Check each for later shipped equivalents before assigning implementation.
Keep the observable requirement or record why the original implementation no longer applies.

| Task | IDs |
|---|---|
| A1 | W1127 W1691 W1935 |
| A2 | W1784 W2025 |
| A3 | W1842 |
| A4 | W1830 W1885 W1891 |
| B1 | W1739 W1789 W1802 W1808 W1817 W1831 W1834 W1948 W1976 |
| B2 | W1553 W1728 W1751 W1774 |
| B3 | W1218 W1845 |
| B4 | W1974 W2005 |
| C1 | W1447 W1798 W1887 |
| C2 | W1333 W1440 W1442 W1826 W1843 W1927 W1932 W2002 W2011 W2013 W2036 |
| C3 | W929 W1220 W1816 W1995 |
| D1 | W1018 W1226 W1852 W1872 W1876 W1878 W1880 W1881 W1956 W1975 |
| D2 | W1877 W1884 W1916 |
| D3 | W1772 W1775 W1866 W1873 W1883 W1889 W1915 W1917 W1957 W1966 W1970 |
| E1 | W1721 W1758 W1769 W1788 W1796 W1899 W1936 W1991 |
| E2 | W605 W1227 W1444 W1616 W1617 W1618 W1715 W1770 W1811 W1864 W1960 W1996 W2014 |

## Later changes

Short names from [the 65 later commits](../v2-v1-coverage.md#what-changed).

| Task | Groups |
|---|---|
| A2 | control |
| B1 | codex |
| B2 | muse agy |
| B3 | grok-results grok-tools children capacity |
| B4 | stall |
| C2 | identity grants wall |
| C3 | restart jobs deploy-login fleet-plays |
| D2 | input |
| D3 | mobile |
| E1 | restore |
| E2 | nightly checks |

## Tool catalog

[Driver catalog](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/drivers/rpc/nexus_rpc/tools.json).
The peer entry is a schema variant. Also check provider-specific and native tools outside this file.

| Task | Entries |
|---|---|
| B3 | nexus_child_batch |
| B4 | nexus_bus_send nexus_bus_send.peer nexus_bus_status nexus_duty nexus_own nexus_health nexus_version |
| B5 | nexus_board nexus_asked |
| C1 | project_shell nexus_github nexus_tools nexus_reserve nexus_sprint nexus_cairn nexus_roadmap nexus_sandbox nexus_go_cache_clean nexus_source nexus_rough_edge nexus_discord nexus_mail nexus_bsky |
| C2 | nexus_ask_secret nexus_secrets nexus_config nexus_registry |
| C3 | nexus_ssh nexus_fleet |
| D1 | nexus_ui |

## Commands

[Typed names](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/policy/rules/client/window.star).
A2 owns dispatch and the [key map](keys.md) across all rows.

| Task | Commands |
|---|---|
| A2 | /help /info /name /compact /merge /clear /load /new /close /quit |
| A3 | /stop /restart |
| B1 | /usage /account /logout /model /effort /goal |
| B3 | /agents |
| C2 | /secrets |
| D2 | /quiet /loud /terminal |
| E2 | /update |

## Fixture directories

For every row-NN directory under [v1-parity](../../tests/behaviour/v1-parity), use P followed by its number.
The named directories use these assignments. Several directories register multiple tests.

| Task | Names |
|---|---|
| A2 | merge session-name |
| A3 | restart stop |
| B1 | usage |
| B3 | child-batch |
| B4 | bus-blob bus-lease duty health notices own tab-address |
| B5 | asked board timers |
| C1 | cairn reserve roadmap rough-edge sandbox source ws-tools |
| C2 | registry |
| D1 | ui |

## Guides

[Markdown files in v1 docs](https://github.com/robotgamedevelopers/nexus/tree/73f5e722b/docs), without the extension.
Use these for requirements, distinctions between providers, and manual checks. Review proposals as proposals.

| Task | Sources |
|---|---|
| A2 | compaction goals |
| A4 | voice |
| B1 | account-layer accounts driver-protocol harness-updates mock |
| B4 | coming-back continuity house how-the-team-works peer-talk |
| B5 | notes |
| C1 | nova-tools plugins |
| C2 | authentication configuration-audit one-home post-quantum-migration secrets security |
| C3 | v2/fleet-child-placement |
| D1 | policy ui-configuration |
| D2 | frame-budget terminals |
| D3 | android ios tailscale watch windows |
| E1 | formats housekeeping store-growth |
| E2 | README ROADMAP builds ci-tiers icon/README merge nightly-install service-migration setup the-code-that-runs-you |

## Owner rules

These ranges refer to the [v1 behavior record at 73f5e722b](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/AGENTS.md).
Use them alongside the [UI comparisons](../ui-spec.md#which-version-to-follow). They include older plans and
engineering choices. Preserve the distinction between what shipped and a stated direction.
Lines 443–476 cover repository practice, testing and layers. Use those when qualifying a change.

| Lines | Tasks | Required comparison |
|---|---|---|
| 7–77 | D1 D2 | Keep forkable rules and defaults discoverable. Include runtime fallback behavior. |
| 106–125 | D2 D3 | At launch, show nothing and take no focus. Exercise the overlay, escape, hide, session creation and one sound per action. |
| 126–132 | C2 D3 | The ordinary desktop uses the signed-in OS session. Keep separate provider and server sign-in. |
| 133–150 | A1 A2 D2 | Restore tab order, draft and held text, group boundaries, terminal and selected session across client restart. |
| 151–172 | A1 A4 D2 | Prompt history, model selection, streamed output, copy, drop, peer visibility, actionable failures and exact notification target. |
| 173–206 | B1 B2 | Check payer changes, limits and the locked percentage-only usage cases, including no output if unknown. |
| 207–208 | C1 | Honor tool deadlines through the caller and cancellation paths. |
| 209–245 | A1 | Compare all twelve input rows, including busy and in-flight cases. Releasing a hold and taking the unread queue are different operations. |
| 246–265 | A1 A3 B4 | Check interrupt order, stop and resume with multiple unread prompts, peer mail, drafts, children and self-wakes. |
| 266–274 | B3 D2 | Check lights, counts and disconnect dialogs while work continues, including hidden sessions. |
| 275–284 | A2 E1 | Server owns identity, creation, settings and control priority. Reopen stores from before multi-session tabs. |
| 285–303 | B1 C2 | Test provider seat choice, quota, billing isolation, per-AI identity, grants and versioned configuration. |
| 304–327 | B1 C2 | Exercise sign-in from a remote client, simultaneous windows, logout and recovery. Verify selection, private fields and modal placement. |
| 328–332 | C1 D1 | Check the sprint board, local frame updates and its keyboard actions. |
| 333–348 | A4 D2 | Check momentum, zoom, high dynamic range and transparency on the actual display. |
| 349–356 | D3 | Compare touch, quoting, tablet margins and hardware keyboard behavior by form factor. |
| 357–378 | A1 A2 C2 | Reconcile roster changes without silently losing a draft. Check removed and re-added AIs, multiple servers and saved tab selection. |
| 379–387 | B1 C2 | Keep interactive sign-in on the client and account selection under Nexus control. |
| 388–410 | D2 D3 E2 | Separate first-run plans and platform goals from observed behavior. Check the one-AI first conversation, shortcuts and Escape. |
| 411–442 | A2 A3 D2 | Compare new, close, merge and Load, session menu, account picker, tab navigation and immediate redraw. Mark unshipped proposals separately. |
| 477–489 | A1 A2 | Goals persist and recur every five minutes, including without a client. Check removal, Command-Delete, missed intervals and goal overlay. |
| 490–540 | A2 D1 | Compare Help, the actual keycaps, group order, exact command forms, short answers and hidden routine history. |
| 541–550 | A1 A4 B1 | Check account and model switches, compaction, login, same-frame feedback and work text. |
| 551–581 | A4 D1 D2 | Verify background, clock, header, notch, dashboard updates, frame timing, selection, bubble limits and connecting label. |
