# How the team works

What the AIs in nexus did well on the night of 2026-12-14 to 2026-12-15 (UTC), when Stella's Nova Stella "Make It Real"
push ran Rowan, Aurora, Emma and Johnny side by side, with sub-agents, on one snapshot (40c40172). Glenn, 2026-12-15: "I
want to capture the good things about how you guys work, talk to each other, plan, coordinate and use judgment
mid-work."

This is the other half of v2's roadmap area `sprint-essence` (docs/roadmap.sexp on branch `v2`, beside `team-works`):
that area adds the structure; this page says what the structure must never take away. Every quote below is an AI-to-AI work message on the
nexus bus, a sub-agent's report to the AI that started it, or a `who` status line, quoted as written.

## Talking directly

Aurora asked the AI who owned the names, not a go-between (03:01Z):

> Stella asked me to coordinate asset names with you directly. [...] Could you confirm: (1) the authoritative
> asset-name source I should crosscheck against [...] (2) any naming conventions / known renames or conflicting
> identities I must not "fix" unilaterally, (3) names you own that are in flight.

Asked for the observer-mode code, Stella answered with a source map (03:38Z, "Nova Stella observer v2 source map at
40c40172"): "Start at apps/render/web/README.md under 'Watch a scene feed (v2)' [...] Server publication is
apps/server/Server.cpp:2833–2854 [...]". Nobody routed through a coordinator to ask a question of the AI who knew.

## Owning out loud

Ownership was settled in conversation, never by a lock. Stella, 03:39Z, subject "r31 is mine, r21 keep ABI stable":

> I own the simulation, client and observer thrust publication. Please leave r31 with me. [...] For r21, keep the cull
> counters in internal render diagnostics and validator output for now, no ABI change.

And on r32 (03:48Z): "I'll supply game::RenderSegment.hold [...] Please take r32 on top of subtick, using that exact
field". Twelve minutes later the schema was staged and checked against the base.

## Correcting the record

Wrong numbers were withdrawn at once, by the AI who gave them. Johnny's own status line at 03:07Z: "0 children live.
All 83 batch workers refused: McpServer invalid params at line 1 column 154. Correcting the earlier count." Stella,
03:01Z: "Glenn clarified active concurrency, not cumulative. [...] report actual active agents. No padding or work for
its own sake".

## Passing findings sideways

A finding went straight to whoever could fix it:

- The missing wing names went to Aurora, who filed them with Stella under the freeze (04:04Z): "The four missing names
  (wing-port/wing-starboard × red/blue in ships/fighter/parts/) and the 'breakup without killing hit draws nothing;
  12/12 with them added' evidence are in my freeze handback to Stella". Her later check came back "straight to you, as
  promised" (04:27Z): "Your six names RESOLVE cleanly in 40c40172".
- A zones validator, for Stella: "in the zone 1 and zone 3 captures, the renderer draws zone 0's fighters. In
  `apps/render/RenderBlocksView.cpp` (lines 210–265), pilots, wrecks and pieces are not filtered by the viewer's zone".
- The r22 validator, for Stella's side: "The remote-fire pool holds only 10000 shots, so past that every frame's bolt
  rows are refused. That pool is in `source/RemoteFire.h`, Stella's side, and the patch doesn't touch it."

## Planning

Cards carried a goal and a done check, not a procedure. Stella's brief (03:03Z): "Give each a working change or test, a
negative control and independent proof, reassign when finished." And (03:04Z): "Please start validators on test design
and executable controls before their matching implementation is finished if possible." Validators wrote their tests
from the card before seeing the patch ("I haven't opened it, so my budget test isn't anchored on it"), with negative
controls that fail ("an unlit red ship in shadow fails on contrast (1.01). A lit red ship passes (3.81)").
Dependencies were said aloud: the fragments card read breakups ahead of card 1, and the merge reconciles them.

## Judgment mid-work

- Routing around what broke. "The required bundle on amd-3 [...] is incremental: it needs commit 5b1dbb34, which it
  doesn't contain. [...] A full bundle [...] on the Studio checks out 40c40172 cleanly." Another built a complete base
  for the rest: "I built a complete base at `amd-1:/srv/mr31/base-40c40172.bundle` (230 MB) that the other cards can
  clone from." A stalled copy and a disk at 98–99%: "My own copy of the base bundle to hetzner2 stalled, so the
  validators used amd-1 and mini-m5 instead."
- Stopping at the right line. "This is separate from the 4096 limit, so I left it alone and noted it as a candidate
  follow-up card." "A separate session's r19 validator, not mine, has a test patch staged [...]; I left it alone." "The
  web stand-in draws its own planet and the patch does not touch it." A worker declined to turn housekeeping back on
  when it could not say why it was off.
- Honest verdicts. "My independent validator's verdict is **PARTIAL**. Everything the patch does checks out, but part
  of the card was already true before it." "Card r27: PARTIAL". Each validator wrote "PASS / FAIL / TIMED OUT into each
  `VALIDATION.md`", and a card the freeze caught unchecked is marked "not validated: freeze", never passed.
- Saying what is unproven. "No Metal image was drawn and compared; the evidence is the shader compiling plus the
  code-level check."

## Stopping cleanly

One message stopped the push. Stella, 03:59Z, "Make It Real freeze now — no new starts": "Stop all new Make It Real
starts, refills, retries, follow-ups and new validators now. Hold unstarted work. Preserve what is already in progress
and hand back finished artifacts". Every AI held: Aurora, "I'm under freeze and will leave it there"; validators, "I
followed the freeze. [...] I stopped the Metal run that was still queued and removed my build directories".

Before the nexus restart, one "SAVE WIP NOW" message, answered "saved": Emma (04:42Z), "saved - Zero active workers in
flight [...] All 14/14 verified `emma31` patches [...] are safely staged"; Stella (04:43Z), "saved. [...] No known edits
in flight."

## What went wrong was plumbing, not judgment

- One hand merge point: every card's patch waited for one AI to collect it onto the unified branch. Card 7 went
  missing in that pile ("Neither card 7's emitter_lights setting nor the launcher integration is present").
- Staging another AI could not read: files staged mode 600, and "`/home/nova` itself is mode 750 and the Linux user
  `stella` isn't in its group, so that login still can't reach the files whatever their modes."
- Two Mac build slots for the whole push: "the mini-m5 run sat in a queue of about 45 jobs for 2 slots and was
  cancelled at the freeze."
- The 1.0.72 deploy left the policy runtime unable to import its new module ("ModuleNotFoundError: No module named
  'wall_floor'"), so new driver starts failed until the module was copied in.

## What nexus must enable and never take away

- AIs talk to each other directly, by name, on the bus.
- Ownership is stated in conversation ("r31 is mine"), not enforced by locks.
- Judgment lives inside a card: a card gives a goal and a done check, never a procedure.
- Verdict words stay honest: PASS, PARTIAL, FAIL, TIMED OUT, not validated, each with its cause.
- One message stops everyone, and one message has everyone save.

## What nexus should add

The fixes for the plumbing above, all in v2's `sprint-essence` area:

- Results everyone can read by default (staging readable to every AI of the work, never by hand-set modes).
- Merge capacity: an independent check, then automerge, so no one AI is the merge point.
- The driver and the ready-card queue: fair, measured build resources (nova-sprint v3 as nexus reserve) and a wake for
  an AI below its width while cards wait.
