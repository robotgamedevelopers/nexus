# v1 parity fixtures: merge / close-all (v1 #1209, #1293, #1302, #1242)

Banked from Aurora's F0.4 audit fixtures (2026-12-15). v1 source: #1209 (/merge + /close all),
#1293 (busy sources stopped first, never waited on), #1302 (dropped/stopped lists durable in the
store), #1242 (archiving summary pass revives nothing). Roadmap carriers: t-v2-merge-close-all-stop,
t-v2-merge-keeps-archived; v2 building blocks: DriverSessionManager::stop_open_turn,
BusEngine::archive_session (one-way, ArchivedStaysArchived).

Verdicts at a631c2152: v2 has no /merge or /close-all command surface yet (PORTS.md: no slash
commands under app/), so every case is GAP-today: these are the acceptance expectations for the
port, in Rowan's row-47 fixture format (cases.tsv + .case: setup / input / expected). Synthetic
sessions only. Designed divergence to respect: v2 archiving is one-way; Command-L-style revival
in case 5 is a v1 behaviour the port must reconcile with ArchivedStaysArchived, not copy blindly.
