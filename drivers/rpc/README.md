# nexus harness drivers

`nexus server setup` (docs/setup.md) installs this Python 3.11+ package, with the policy launcher, into the server's
own environment, `~/.nexus/server/venv`; by hand, `~/.nexus/server/venv/bin/python -m pip install ./policy
./drivers/rpc` from the checkout. Nothing goes outside the server's directory. The adapters use the
installed vendor executables. The server and client binaries can keep running
while the package or driver table is updated.

Each command in the server's `drivers` file selects a protocol adapter and an absolute
path to the harness program. For example:

```text
driver codex /home/me/.nexus/server/venv/bin/python -I -m nexus_policy ai-driver /home/me/nexus-profile {ai} {harness} /home/me/.nexus/server/venv/bin/python -I -m nexus_rpc.driver {harness} --binary /usr/local/bin/codex --account work
signin codex /home/me/.nexus/server/venv/bin/python -I -m nexus_rpc.enroll codex --binary /usr/local/bin/codex
ai reviewer codex /srv/review
```

The server supplies the session's actual account, working directory and resume ID.
Configure a linked subscription account and instance in the server's accounts and
AIs files. The program's home is a private server-owned directory at
`~/.nexus/server/harness/<harness>/<account>`. The driver starts the program with
a fresh environment. A missing home or a rejected credential produces a nexus error.
Each installed adapter declares which limits it enforces. Codex checks the effective
native permission profile on both start and resume. Antigravity, Grok and Muse
use dialogue sessions in a private working directory. The deployment must use a
vendor version and operating system supported by that adapter.

An Antigravity, Grok or Muse session with `--limit cwd` gets project work in its
working directory by default; `--project-root /absolute/project` names that root
explicitly and must equal the working directory. nexus bundles the sandbox executable and supplies its path
to the driver at startup; without it a default project has no shell, and the AI is told so.
Grok reaches the tools through its `search_tool` and `use_tool` meta-tools (catalog keys
`nexus_project__<tool>`), in a private temporary directory under its account's `.grok`.
Muse gets them as session MCP tools `mcp__nexus__<tool>`: it trusts its private chat room, runs
under `promptUnmatched`, and the driver allows once only a tool it serves to that session.
The `project_shell` tool can read and edit project files, run Git, build, and
test. Each command runs with the project and private scratch space as its
writable directories, and the AI's memory directory (`--memory-dir`) beside
them; a `--read-dir` is read only. The startup text carries the memory's
`MEMORY.md`, at most 16 KiB (`nexus_rpc/ai_dirs.py`; docs/accounts.md, "Memory
on Codex, Grok, Antigravity and Muse"). The Google login stays in the separate harness process.

A Muse host keeps its connection to these tools for its whole life. When a call passes Muse's per-call
deadline, Muse ends the connection (`mcpServer/forfeited`) and reconnects only when told: the driver tells it
(`mcpServer/reconnect`), asks again after a refusal, and if the tools still cannot be reached, the next turn ends
that host and starts a new one. Each drop is logged in the server's log with its cause, and the AI's next tool
result says the connection dropped and came back (`nexus_rpc/tool_link.py`, `models/ToolLink.tla`).

Every harness holds that one connection for the life of its host, and any of them may end it with no notice (its MCP
client or its `nc` goes away while the harness runs on). The driver counts the harness's connections: when the last
one ends on a host that runs on, the drop is logged, Muse is told to reconnect at once, and any other harness (Codex,
Grok, Antigravity, which have no request that restarts one MCP server inside a running process) has its host ended at
the next turn's start and a new one started, the AI told in the same one line with its first tool result. A line the
driver cannot take (longer than its 1 MiB reader limit, or not JSON) is answered with an error and the connection kept.
The words the AI is given are defined once, in `tests/driver/tool_link_cases.json`, and the Claude driver says the
same (`drivers/claude/src/tool-link.ts`).

The AI and all of its sub-agents share one connection to these tools. Each call is answered as soon
as it is ready, so a long call (a build over `nexus_ssh`) never holds a short one behind it.

| Harness | Program and transport | Startup instructions | Subscription evidence before sending |
| --- | --- | --- | --- |
| Codex | `codex app-server --stdio` | Developer instructions on thread start and resume | ChatGPT account and plan from `account/read` |
| Antigravity | `agy acp --stdio` | Native system-prompt append on session creation and load | Antigravity tier on the session |
| Grok | `grok agent --no-leader stdio` | Named ACP context resource with the first prompt of a conversation the driver began, never again | Grok account billing extension returns a subscription tier |
| Muse | `muse serve --provider meta` | Opening text part before the first prompt of a conversation the driver began, never again; the original prompt as the display text | MSP `account/read` and `usage/refresh` confirm an active subscription |

Antigravity's ACP session lists the effort levels (its `thought_level` option) of
the current model only, and they differ by model. Before each prompt the adapter
selects each offered model in turn, records the levels it reports in the model
catalog, then selects the turn's model and sets its effort. A model with no
levels runs at its own, and an effort it lacks is refused before sending.

An rpc turn's start rewrites its harness's model catalog
(`~/.nexus/server/catalogs/<harness>.json`, read by the model and effort
pickers). To refresh one by hand, `python -m nexus_rpc.refresh_catalog
<harness> <binary>` for `claude`, `codex` and `muse`, which list their models
with no login; Grok and Antigravity list theirs only to a signed-in session, so
they take the account too: `python -m nexus_rpc.refresh_catalog grok <binary>
--account <name>`. It opens a session for the list alone and sends no prompt.

Each adapter resumes the specific conversation from the server. A missing conversation
starts a fresh one with the same identity. A stop ends the provider process for the
current turn. nexus controls the next prompt and can restart the driver.

### Enroll a named account

Add a `signin` line for each provider alongside its `driver` line. Both lines
must point to the same installed vendor executable. Link accounts to AIs in
the order the fork should offer them. A signed-out account marked
`"sign_in_on_use": true` defers its sign-in offer until use. In the selected AI's tab,
press **Enter** or click **Sign in to** to open that account’s browser flow. Its draft stays in the prompt.

For Codex, Grok and Muse, the local nexus window opens a private page for that
account. Complete the vendor's browser authorization there. Initial enrollment
for Grok and Muse needs a window connected to the server over loopback. On macOS
and Linux, Codex can also enroll from a desktop connected to a remote server over
SSH: the window forwards the account’s private page to the same loopback port on
the desktop. A remote window can keep chatting on an enrolled account.

Antigravity signs in from any nexus window, on the server's machine or another
one (an iPad, an iPhone, a Mac over ssh). The window that started the sign-in
opens Google's page in its own browser. When Google shows a code to paste into
your application, the same tab asks for it in a masked field: paste it and press
Enter. The code goes once, over the window's authenticated link, to the waiting
`agy` enrollment of that account, and the field is wiped. It is never logged,
shown in the transcript or written anywhere but where `agy` keeps its own login.
A code sent with no sign-in waiting, a second code, or a code sent from a window
that did not start the sign-in is refused with a plain line. A wrong code ends
the enrollment; start it again from the account's tab (`models/SignInPaste.tla`).

The server probes the account-specific enrollment receipt on restart. The driver
checks the actual subscription before sending the prompt.

Run `python3 .github/python-tests.py --tier pr --start drivers/rpc` from the repository
root (each PR runs this on Linux), `--tier native --list .github/python-mac-tests.txt` on a
Mac (each PR runs this too: the tests that need a real Mac and no vendor CLI), and
`--tier native --list .github/python-vendor-tests.txt` on a Mac with codex (the nightly runs
this). The tests in `.github/python-no-runner-tests.txt` need agy, grok or Muse, which no CI
machine carries, and no job runs them. The tests run real adapter processes and scripted vendor peers with
temporary account homes. A skipped test fails the run.

### Provider throttling

A terminal provider rate limit or overload ends the turn with `rate-limit`.
Nexus sends no automatic recovery prompt. The person can retry when ready.
The scripted cases in `fixtures/throttle.json` exercise RPC rejections, Grok
completion metadata, Muse's failed turn and Antigravity's executor diagnostic.
They use synthetic data. The driver leaves normal assistant text untouched.

Muse reports an upstream HTTP status in `turn/retryScheduled`. The fixture
uses the visible field names of `TurnRetryScheduledParams` from the 1.4.7
binary. Values are placeholders, including the opaque `errorKind`. Only
a terminal `modelError` following a last retry with status 429, 503 or 529
in that same session and turn counts. Item progress or token usage on the
turn clears the earlier retry status before the next model step. A refusal at `turn/start` with
`data.kind=overloaded` describes the local Muse server.

### Muse's host command admission

Muse admits only a few commands in flight on one host (its words: "host command admission capacity 4 is
exhausted"), a number built into its binary with no setting, and refuses the rest with its retryable
`overloaded` (-32001) or `backpressured` (-32031) error. nexus sets no limit of its own on this path but the
1024 child agents. Such a refusal is never a failure: `turn/start` and every other call wait and are sent
again, with a new `commandId`, until Muse admits them, reading the harness's stream meanwhile; an
`approval/decide` is decided again by a sweep within two seconds; a steer is offered again rather than held
for the next turn (`driver.harness_busy`, `test_muse_admission.py`). Muse also refuses
`agents.execution_capacity` over 64 at startup, so a Muse AI runs at most 63 sub-agents at once.

A Muse session can stop being able to start workers at all. When Muse resumes it from an older checkpoint, its
sub-agent id counter goes back too, and each spawn whose reused id collides with an owner Muse still holds is admitted
and then fails ("owner attempt predecessor conflicts with the durable admission"), keeping one of the root's slots for
good, through any restart. The driver tells the AI to stop spawning and ask the person for a fresh session
(`spawn_slots.stuck_line`) on one trigger alone: a `subagent_spawn` call of this host failed with those words
(`spawn_slots.conflicted`; `Conflict` in `models/SpawnSlots.tla`). It says so once a host: in the running turn when
there is one and it takes the line, else at the start of the next turn on the same host (`backends.muse_owed`). A
host that ends before then takes the owed line with it, and the next spawn that fails on the next host says it again;
for Muse a new host can be each turn. On a host that saw the failure the free-slot line ("you can spawn again") is
never said, and a refusal's readout promises none. Nothing else says the line. What the read of `session.jsonl`
before a resume finds (`muse_account.settle_session_subagents`, which writes nothing for it) goes to the driver's log
alone, one line each: the `session.resumed` records' `prior_turn_count` gone down, and the admissions that never
started, which an ordinary spawn cut off by its host's end leaves too and which stay in Muse's log for the life of the
session. A spawn refused `root_capacity_exhausted` gets its readout and no more, however few children run.

Grok distinguishes RPC failure kinds from prompt result metadata. Its
`rate_limited`, `global_rate_limit`, `service_unavailable` and `concurrency_limit`
RPC refusals count, as does a `rate_limited` completion. Antigravity uses
`RESOURCE_EXHAUSTED` for per-model quota as well. An explicit quota reason
takes precedence over the general gateway status.

### Subscription exhaustion

The bridge emits `usage-limit` on a turn that the provider reports failed because
the account used its included credits. Codex distinguishes this from its session
budget and temporary rate limit. Grok identifies exhausted usage separately from
concurrency and global limits. Muse reports a tier limit on the failed turn.
Antigravity can report exhausted credits explicitly. Its generic quota code also
covers individual models, so nexus needs the account-credit diagnostic before
requesting rotation. The driver keeps the enrollment receipt in all these cases.

A `usage-limit` carries `resets_at` only as the harness said it: Muse's failure
(`quota.resetsAtMs`), else the usage the turn read (Codex's used-up rate-limit
window, Muse's used-up usage window, Grok's used-up billing period's end), else one
query of the harness's usage read (`backends.RESET_QUERIES`), made once while the
account is out. Antigravity reports no quota over ACP. Its reset query reads
Cloud Code. A verification refusal can also ask Cloud Code for a missing link.

Ordinary Antigravity prompts report their token meter without polling Cloud Code.
A person's `/usage` or account switch asks the server for model quotas. The
server shares one lookup per account per five minutes across sessions, with the
existing exception when a reset arrives. The latest nonempty snapshot replaces
the previous model windows. The usage card shows the highest percentage.
