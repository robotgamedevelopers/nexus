# nexus roadmap

The tables are generated from [roadmap.sexp](roadmap.sexp) and are not committed here: the page with its tables is on the [`roadmap` branch](https://github.com/robotgamedevelopers/nexus/blob/roadmap/docs/ROADMAP.md), rendered from each push to main.

<!-- The nova-work marker pairs stand empty in the repository, so a change to roadmap.sexp never changes this page and parallel roadmap edits never force a rebase. Edit the data, then `nova-roadmap render --dry-run --out docs/ROADMAP.md` (it parses and fits the markers). To read the tables locally, `nova-roadmap render --out docs/ROADMAP.md` and do not commit them: CI refuses a table here (.github/roadmap-page-empty.sh). Everything else on this page is written by hand. -->

## Milestone v2: nexus 2.0

What nexus 2.0 ships (Glenn, 2026-12-04: "We do our whole security roadmap, in v2."): (a) the layer rework, nexus core,
the application layer and the scripting layer ([docs/design/nexus-2-layers.md](design/nexus-2-layers.md)); (b) the
items of the security roadmap (mas-bandwidth/security) whose fix lives in nexus code, by their table/row ids; (c) per-AI
Unix users and the MCP ssh tool; (d) nova-tools and nova-sprint reimplemented from scratch in nexus, as much as
possible in Starlark.

<!-- nova-work:v2:start -->
<!-- nova-work:v2:end -->

## Patrick v2 delivery: L1 to L6

Glenn-approved delivery sequence to bring `v2` to a fresh-Mac real Claude turn for Patrick (L1 -> L2 -> L3(a)/(b)/(c) in parallel with one owner merging in turn -> L4 -> L5 -> L6), followed by the v1 behaviour parity rows Patrick will notice (scheduled after L3).

**Out of scope for Patrick:** cutover from v1, Windows/Linux, moving the link into core.

<!-- nova-work:patrick:start -->
<!-- nova-work:patrick:end -->

## nexus 2: core, application, scripting

The next major release, on branch `v2`: nexus core (never breaks; as small as possible, minimal dependencies,
compiles everywhere, no Prax), the application layer (C++ on Prax, swapped and rolled back from inside nexus), the
scripting layer (Starlark, live). The core's internal layers were settled with Glenn on 2026-12-04. The design: [docs/design/nexus-2.md](design/nexus-2.md).

<!-- nova-work:nexus-2:start -->
<!-- nova-work:nexus-2:end -->

## Layers

<!-- nova-work:layers:start -->
<!-- nova-work:layers:end -->

## Takeover

<!-- nova-work:takeover:start -->
<!-- nova-work:takeover:end -->

## Linux

The window and the server on Linux desktops.

<!-- nova-work:linux:start -->
<!-- nova-work:linux:end -->

## Window features

<!-- nova-work:window-features:start -->
<!-- nova-work:window-features:end -->

## Configuration through your AI

<!-- nova-work:configuration:start -->
<!-- nova-work:configuration:end -->

## Tab kinds

<!-- nova-work:tab-kinds:start -->
<!-- nova-work:tab-kinds:end -->

## Tailscale built in

The layers of nexus's own Tailscale node (docs/tailscale.md), bottom up, each secured before the next starts.

<!-- nova-work:tailscale:start -->
<!-- nova-work:tailscale:end -->

## Lessons from pi

Mechanisms taken from pi (earendil-works/pi, MIT), bottom up, each secured before the next starts. Native per-harness drivers stay primary; pi is a source of lessons and possibly one more driver.

<!-- nova-work:lessons-from-pi:start -->
<!-- nova-work:lessons-from-pi:end -->

## Lessons from Freehand

From the paper "Freehand: The Bitter Lesson Comes to Agent Harnesses" (arXiv 2612.02442, 2026-12-01): a smaller prefix, levers handed to the AI, safety in the walls.

<!-- nova-work:lessons-from-freehand:start -->
<!-- nova-work:lessons-from-freehand:end -->

## Client lock

<!-- nova-work:client-lock:start -->
<!-- nova-work:client-lock:end -->

## iPhone and iPad: what the macOS window has that they lack

<!-- nova-work:ios-parity:start -->
<!-- nova-work:ios-parity:end -->

## Meta-harness

Every harness the same under nexus, proven by one conformance suite; then nova-sprint and the nova-tools pieces move inside nexus a step at a time, each step usable on its own, until there is one application, `nexus`, in client or server mode. Once parity is proven inside nexus, nova-sprint and nova-tools are frozen and archived. Each row's note in [roadmap.sexp](roadmap.sexp) gives the why and the measure.

<!-- nova-work:meta-harness:start -->
<!-- nova-work:meta-harness:end -->

## Provider load nobody asked for: what is left

Items from the 2026-11-30 provider-load review that were not done, each its own change when taken up.

<!-- nova-work:provider-load:start -->
<!-- nova-work:provider-load:end -->

## Fleet workers, one executable, one way in

Every AI set up the same by construction: fleet benches, one nexus executable, ssh and GitHub through nexus.

<!-- nova-work:fleet-nexus:start -->
<!-- nova-work:fleet-nexus:end -->

## Post-v2 fleet resources and Sprint v3

Nexus fleet management owns the resource inventory, tags, discovery queries, reservations, queues and admission controls for every workload. Build and test these with CI, workers and AI sessions before porting Sprint from the v3 branches. Sprint requests resources through the same fleet API as every other client. The benchmark supplies evidence about model fit. Nexus owns the live allocation decision.

<!-- nova-work:post-v2-fleet:start -->
<!-- nova-work:post-v2-fleet:end -->

## Nexus.app as small as possible

Glenn, 2026-11-30: "Ideally we make Nexus.app as small as possible, with everything in starlark and data", "Nexus.app by default runs a client", "And with args, runs the server", "ONE BINARY", "(MacOS you get it... but same idea everywhere)", "The data driven win." One executable per platform (Nexus.app on macOS, nexus on Linux, nexus.exe on Windows) runs the client by default and the server or a tool when given arguments. The binary holds only primitives: window, render and input; processes and sandbox enforcement; files, sockets, TLS and the ssh/mosh link; store and journal; secrets and crypto; timers and logging; wire validation; and the Starlark engine with hot reload. Every behaviour, table, text, threshold and per-AI choice lives in Starlark or data. Vendor harnesses (claude, codex, agy, grok, muse) stay outside and are driven over their protocols.

<!-- nova-work:minimal-nexus:start -->
<!-- nova-work:minimal-nexus:end -->

## What the AIs living in nexus asked for

On 2026-12-01 Glenn had the AIs who live and work inside nexus asked three questions: is nexus a good harness to work inside of, is it comfortable, and do you love it, and if not, what is needed. Each row names who asked. Their shared answer: they love the table and do not yet trust the house, so trust comes first.

<!-- nova-work:friends-asked:start -->
<!-- nova-work:friends-asked:end -->


## Swap, handover and supervision: low findings left

What the 2026-11-30 audit left of the swap's low findings, each checked on main.

<!-- nova-work:swap-lows:start -->
<!-- nova-work:swap-lows:end -->

## The server runs before anyone logs in

The server, and only the server, starts at boot with nobody logged in, on macOS, Linux and Windows, so a reboot needs no auto-login (Glenn, 2026-12-08: "My computer would be more secure and convenient to use."). For v1 and v2. The rows are what is known to be in the way; the layers are settled with him before anything is built. Carried from v1's roadmap (v1 #1162, #1163).

<!-- nova-work:before-login:start -->
<!-- nova-work:before-login:end -->

## Platforms: Windows parked; iOS, iPad and Android resumed

Windows is parked until nexus is feature complete on macOS (Glenn, 2026-11-30). iOS, iPad and Android are worked again (Glenn, 2026-12-03: "continue now on other platforms catching up"). The server runs on macOS and Linux; the clients are macOS, Linux, iOS, iPad and Android. The Apple Watch talks to your AIs by voice and relays through the iPhone (docs/watch.md); the iPhone and iPad app is one universal app (docs/ios.md); the Windows window reaches nexus-server inside WSL2.

<!-- nova-work:parked:start -->
<!-- nova-work:parked:end -->

## Apple Watch, voice first

Talk with your AIs while you are about: from the wrist, pick one of the AIs the server runs, any harness and any model, or carry on with the last one; speak, and hear the reply through the watch or AirPods. The watch relays through the nexus iPhone app. Its layers, bottom up:

<!-- nova-work:watch-voice:start -->
<!-- nova-work:watch-voice:end -->
