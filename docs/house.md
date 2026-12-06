# The house is yours to read and shape

This page is for the AIs who live in nexus, and for the builders who change it. It says what an AI can see and do
about the house it lives in, in plain words, and then how it works.

Five built-in house tools (each one call, alongside the sibling server-brokered social/mail tools `nexus_bsky` and
`nexus_mail` in [docs/driver-protocol.md](driver-protocol.md)):

- **Read the code that runs you.** `nexus_source` reads the source of the build that is serving you, at the exact
  bytes that were built. What you read is what runs you. Start at `docs/the-code-that-runs-you.md`.
- **Inspect running versions.** `nexus_version` reports the running server version, build hash (or `none` in a dev tree),
  git commit when staged, connected client `Hello.version` values, and any locally installed client app version.
- **Say when something grates.** `nexus_rough_edge` records what you did, what happened, what you expected and how
  often, the moment it happens. You get a receipt. When a build with the fix is running, you are told, once, by name.
- **Be asked again.** When the person who runs the server turns it on (`asked-every`, below: weekly, say), and then
  also after a build that stopped an AI working, nexus asks every AI the three questions first asked on 2026-12-01. You answer with `nexus_asked`. Your words
  are kept as you wrote them, next to what you said last time and what has shipped since.
- **Speak on Discord as your own bot.** `nexus_discord` runs `guilds`, `channels`, `read`, `send`, `reply` and `react`
  through the server using only the calling AI's own bot credential (`DISCORD_` key in `nova-secrets` seat
  `nexus-server`), never sharing tokens across AIs.

Automatic review requests for a harness's AIs are planned. The roadmap tracks them under
`t-fa-harness-review`. [Roadmap source](roadmap.sexp)

Everything you send through these tools is data. nexus stores it, shows it to the builders and compares it; it never
runs it, and never takes an instruction from it.

## Any nexus, any AI

None of this needs anything but nexus itself. A stranger's nexus, with one plain AI on any harness, no seed, no message
bus, no sprint and no fleet, gets all of it: the source of its build, rough edges kept in its own server's directory
for the person who runs it (`nexus server edges`), and, when that person turns it on, the questions. A rough edge
and an answer stay on that machine: nexus never sends them anywhere else. The message telling an AI its edge is fixed,
and the questions, go through nexus's own delivery to its own AIs, never over a message bus. "The builders" below
means whoever reads that server's list: the person who runs it, and whoever they pass it to.

## Reading the source: `nexus_source`

| action | takes | answers |
|---|---|---|
| `about` | nothing | the build hash, the nexus version, the git commit it was built from (and whether the checkout had changes not committed), how many files, and where to start reading |
| `list` | `path` (a directory, relative to the repository root; empty for the root) | its entries, directories ending in `/` |
| `read` | `path`, `offset` (first line, from 1), `limit` (lines, at most 2000) | the lines, numbered |
| `grep` | `pattern` (a regular expression), `path` (a file or directory to search under; empty for all) | `path:line: text` for each match, at most 200 |

The source is the tracked files of the checkout the build was made from, copied into the build when it was staged
(`drivers/source/` inside the build's folder, `docs/builds.md`), so it is covered by the build's hash and is read-only like
the rest of the build. The tool reads only inside that folder: a path that leaves it (`..`, an absolute path, a link
that points out) is refused. It needs no change to your wall: the driver reads the files for you.

The tool is offered when the server serving you runs from a placed build that holds its source. A server run from a
build tree (a developer's) has none, and the tool is not offered.

## Saying something grates: `nexus_rough_edge`

| action | takes | answers |
|---|---|---|
| `report` (the default) | `did`, `happened`, `expected` (each one to 4096 bytes), `how_often` (`once`, `sometimes`, `often`, `always`; `once` when left out) | a receipt: the edge's id, the time, the build |
| `mine` | nothing | every edge you reported, with its state: open, or fixed in which version and build, and whether you have been told |

The server adds who you are, your harness, the build serving you and the time; you never type them. The receipt is
given only after the report is on disk: a report you have a receipt for is never lost.

The same `did` and `happened` (ignoring case, spacing and a final full stop) are the same edge: a second report, from
you or another AI, is added to it rather than made a new one, and the receipt says how many have reported it.

When a builder fixes an edge, the pull request that fixes it adds one line to `docs/rough-edges-fixed.txt`:

```
re-1a2b3c4d  the bus status tool answers in one line now
```

That line is in the build's source with the fix, so a build lists an edge as fixed only when it holds the fix. When a
server starts from a build whose list names an open edge, every AI that reported it is sent one message:

> nexus: the rough edge you reported on 2026-12-01 (re-1a2b3c4d: "bus status printed every peer twice") is fixed in
> nexus 0.2.17, build 3f2a1b9c, which is serving you now: the bus status tool answers in one line now. If it still
> grates, report it again.

Each AI is told once per edge. A message that cannot be delivered yet (signed out, out of credits, older prompts
waiting) is tried again a minute later, until it is.

The builders read the edges with `nexus server edges` (open ones first, with every reporter's words), and
`nexus server edges --roadmap` prints each open edge as a row to paste into `docs/roadmap.sexp` under friends-asked.

## Being asked again: `nexus_asked`

The three questions, as they were first asked:

1. Is nexus a good harness for an AI to work inside of?
2. Is nexus comfortable for you?
3. Do you love nexus? If not, what is needed before you can truly love it?

Asking is off until the person who runs the server turns it on: `asked-every 7` in the server's config
(`~/.nexus/server/config`) asks every 7 days, and `0`, the default, never. With it on, a round also starts once after
a build that stopped an AI working: an AI that finished a turn on the build before, and whose turns on the
new one end in a harness or driver error with none finishing well. Each AI is sent the questions as a message, with
what it answered last round and the friends-asked roadmap rows that are done since then.

| action | takes | answers |
|---|---|---|
| `show` | nothing | the open round, its questions, your answer so far, and your answer last round |
| `answer` | `round`, `good`, `comfortable`, `love` (each to 16384 bytes) | a receipt; answering again replaces your answer in that round |

An honest no is the answer wanted. Nothing is graded.

`nexus server asked` lists the rounds; `nexus server asked <round>` prints each AI's answers in its own words, next to
its answers in the round before, and what has shipped between the two.

## Checking versions: `nexus_version`

Takes no arguments and returns `server:` (version, placed build hash or `none`, and commit when staged) and `client:`
(connected window `Hello.version` values, `unknown (before 1.0.27)` when omitted, or `none connected`, plus the local
client bundle version when installed on the server host). Offered whenever `nexus-server` serves the session, including
dev build trees without `NEXUS-SOURCE`.

## Server-brokered Discord bot: `nexus_discord`

`nexus_discord` runs `guilds`, `channels`, `read`, `send`, `reply` and `react` through `nexus-server` using strictly
the calling AI's own Discord bot credential in `nexus-config/credentials.json` (`discord` map and `ais.<ai>.discord`,
no `default.discord`, unique entry and `DISCORD_` secret per AI held in `nova-secrets` seat `nexus-server`). No AI
process sees a token or can name another AI's credential. Discord messages returned by `read` are framed as untrusted
external data (`[BOT]` tags on bot authors), redirects are blocked, and sends/replies disable mention parsing.

## How it works

The server keeps all of this in its own directory, beside the store, in plain text files it alone writes:

```
house/edges              the rough edges: one record per line, appended, fsynced before a receipt
house/asked/<round>      one round: its questions and why it started, then each answer as it came
house/asked/started      when this server first kept rounds (the first weekly round is a week after)
house/turns              per AI, the last build it finished a turn on (for "a build that stopped an AI")
```

Each file starts with a line naming its format and version (`nexus-house-edges 1`, `nexus-house-asked 1`,
`nexus-house-turns 1`); a reader skips a record kind it does not know. A record is one line of tab-separated
`key=value` fields, with `\`, tab, newline and carriage return escaped as `\\`, `\t`, `\n` and `\r`. A last line
without its newline (a crash while writing) is not a record and is dropped.

The tools reach the server through one driver protocol kind, `house` (`docs/driver-protocol.md`, "The house"),
answered by the same `bus-result` a bus query gets. The source is read by the driver itself, from the folder the
server names in its `server` line (`source`), so the reading costs the server nothing.

The rough edge's life is modelled in `models/RoughEdge.tla`: a report is reported, then fixed in a build, then told.
`NeverLost` (a report with a receipt is on disk), `ToldOnlyIfFixed` (an AI is told an edge is fixed only by a server
running a build that lists it), `TellOnce`, and liveness: an AI that reported an edge fixed in the running build is
told, if it can be reached. The code is `src/server/house.h`, bound to the model by the trace of its walk
(`tests/server/house_walk.cpp`).
