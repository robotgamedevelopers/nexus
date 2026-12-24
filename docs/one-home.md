# One home

Each AI in nexus has one home: one folder that holds its work, its own repository if it has one, its memory and its
notes. Every account and every harness it runs on uses that same folder, and nexus names it the same way everywhere:
in the session's opening, in the sandbox, in `nexus-server home show`. When an AI wakes on another account, its things
are already there.

## The plain case first

You can use nexus without a nova-seeded AI. You don't need a seed, a repository of the AI's own, identity files, cairns
or an imported memory.

An AI added with a harness and an account gets:

- **A home on this Mac's own disk.** That is `<home_root>/<name>`, and `home_root` defaults to `~/nexus`. Until the
  locked rule below changes, an AI added in a window still gets `~/NexusWorkspaces/<name>` (docs/accounts.md, "Adding
  an AI").
- **An empty memory.** It is a directory of the AI's own (nexus's place, `~/.nexus/server/ais/<name>/memory`), the
  same on every account.
- **Session notes in nexus's per-session store.** There are no cairns.
- **Nothing to read beyond its home.** It has no old homes.

None of this needs config or nova tools. `server_unit_one_home` tests this case (`plainAI`) before any other.

### An AI with no name of its own

If you add an AI and give it no name, it is called by the product's name: **Claude**, **ChatGPT** (the Codex harness),
**Gemini** (Antigravity), **Grok** or **Muse**. A second one of the same product is named `Claude-2`, and its tab
shows "Claude 2".

The name (`Claude-2`) is what the AI's folders, its bus name and every file use. The tab's text (`Claude 2`) is only
for display. A space never reaches a path or an argument. See `accounts::defaultAIName` and `shownAIName`
(src/accounts/product_names.h), and the test `accounts_unit_hub_unnamed_ais`.

### No memory

Some people start a fresh session each time and keep no memory. For them:

- **Turn memory off for every AI:** put `"memory": false` at the top of ais.json.
- **Turn it off for one AI:** put `"memory": false` on that AI.
- **Start a conversation fresh:** type `/clear`. It ends the harness session and keeps only the AI, its account and
  its model.
- **Skip naming:** a tab called "Claude" or "ChatGPT" is enough.

With memory off, the driver is given no memory directory and `--no-memory` instead, on every harness:

- No memory directory is made.
- Nothing is loaded into the harness.
- The harness's own memory is turned off where it has a switch, so nothing is written either: `autoMemoryEnabled:
  false` for Claude, Codex's memories features off, `GROK_MEMORY=0` for Grok; Muse has no memory tool in its session,
  and Antigravity's switch is owed ([accounts.md](accounts.md), "Memory off").

For a new install, the default is **memory on, with an empty directory**. Claude Code keeps an auto-memory of its own
even when nobody asks it to. Without a directory of the AI's own, that memory would land in each account's folder,
split across accounts. With memory on and one directory, whatever the harness writes follows the AI. Off is one line,
and it really is off.

## Where things are

```
~/nexus/                  home_root (one value in ais.json; ~/nexus unless set)
  <name>/                 the AI's home; its own repository's checkout, when it has one
    working-memory/       its memory (ais.json "memory")
    cairns/               its notes, a nova-cairn store (ais.json "cairns")
    work/                 scratch work; kept out of its repository by .git/info/exclude
    .old-homes-done       one directory per line: the old homes it has finished with
```

`~/nexus` (no dot) is where the AIs live, and it is theirs. `~/.nexus` (the dot) is nexus's own state: logins,
sessions, the config repository. No AI reaches it.

`nexus-server home` refuses a `home_root` of `/`, of your home directory or anything above it, or of `~/.nexus` or
anything inside it. It also refuses a home root that is not on your Mac's own disk, or that is inside Documents,
Desktop, Downloads or Library. A link that leads to one of those is refused too. Every harness that works in such a
place would need a macOS privacy grant.

### Moving the root later

`home_root` is one value. To move every home at once (for example to a renamed volume, once a privacy grant is
given):

1. Stop the server.
2. Copy `~/nexus` to the new place.
3. Set `"home_root"` in ais.json, and the AIs' `memory`, `cairns` and instance `dir` to match.
4. Run `nexus-server config reload`.

`nexus-server home show` prints where every AI's things are now.

### Repairing an existing home

Every harness uses the same layout. Run `nexus-server home plan <ai>` and check the paths, then
`nexus-server home make <ai>`. When the local instance already works in `<home_root>/<ai>`, this fills missing
folders in place. It keeps configured memory and cairn directories in use, including custom names. Even on a
move to a different workspace, it keeps any configured cairn store and any nonempty default memory under
`~/.nexus/server/ais`. An empty default gives way to `working-memory/`. The plan lists the stores it will keep.
Memory off stays off.

A file or link in place of the home or a required folder stops the migration. Check its contents and move
it aside yourself before retrying. Repeating the command keeps existing files and leaves unchanged configuration
alone. No driver needs to move its own files on startup.

## Moving an AI in: old homes

Nothing is copied in bulk, and nothing of the AI's is moved or deleted.

`nexus-server home make <ai> [--repo <url>] [--old <dir>]...` does five things:

1. Makes `<home_root>/<ai>` (cloning `--repo` into it with your own git when given) and its `working-memory/`,
   `cairns/` and `work/` folders. New folders are owner only (0700). Existing folders keep their permissions.
   It skips folders for stores kept elsewhere and omits `working-memory/` when memory is off.
2. Points the AI's instance on this machine at the home and selects the stores listed in the plan.
3. Adds its old work directory, its old memory and each `--old` to `old_homes`.
4. Writes ais.json's working file if the configuration changed.
5. Tells you to run `nexus-server config reload`.

`nexus-server home plan` shows the same steps and changes nothing. It refuses:

- an old home that is, holds or sits inside the home or another AI's directories
- a non-empty folder to clone into
- edits to ais.json not yet applied

A limited driver is given each old home with `--read-dir`, on every harness: Claude's wall, Codex's sandbox profile and
the project shell's wall (Grok, Antigravity, Muse) read it. It may read the old home and never write it. Writing
happens only in the home and in temporary folders. Dropping an old home while a turn runs stops that turn. A driver
never keeps reading a place the server no longer grants (models/OneHome.tla, `NeverWider`).

When the AI has moved what it needs, it writes the old home's path on a line of its home's `.old-homes-done`. From
the server's next sync on, it no longer reads that old home. `nexus-server home moved <ai> <dir>` then takes the entry
out of ais.json. Nothing in the old home is touched.

### The privacy grant

A home on the Mac's own disk needs no grant. An old home on `/Volumes` (an external or second volume) can't be read
without a prompt-free grant to Nexus.app: **Full Disk Access**, or **Files & Folders > Removable Volumes** (System
Settings > Privacy & Security). An AI that lives on `/Volumes` today needs that grant already. Once its old homes
there are dropped, nothing of it touches `/Volumes` again.

### Housekeeping

Cleaning (#583) must treat every AI's home, `memory`, `cairns` and every `old_homes` entry as kept, and must follow
`home_root`. It must never clean an old home granted read only.

## Cairns come home

With `cairns` set, `nexus_cairn` writes into the AI's own nova-cairn store:

- **Session names.** Each nexus session is the nova-cairn session `nexus-<id>`, so the store reads with
  `nova-cairn index --store <cairns>`.
- **The old store.** The per-session store (`~/.nexus/server/cairns/<id>`) stays readable. Receipts and the index fall
  back to it, and search covers it.
- **Copying old notes in.** `import` copies its notes into the session once. It is offered, never forced. A note
  whose ID is already there is left and named.
- **Locking.** The store is locked with a directory lock, so no `.nexus.lock` file is left in the AI's repository.

## The opening names one path

The session's opening names the home's real path. A home reached through a link (such as `~/rowan-working`, a link to
`/Volumes/nova/ai/rowan/working`) is named by its real path, with the link noted after it. An AI never sees two names
for one folder.

`room/project-*` is not the work directory. It is the rpc harness's private folder for one conversation, a temporary
directory under the account's harness home (drivers/rpc/nexus_rpc/project_tools.py). Project work runs in the work
directory.

## Sub-agents

A sub-agent starts in the AI's work directory:

- Claude and Codex start their sub-agents there.
- Grok, Antigravity and Muse run their project work there through the project shell.

With the home on the Mac's own disk, none of them meets a macOS privacy prompt. On `/Volumes` there is no way to
avoid one without the grant above, which is why the home root is refused there.

## Seeding an AI (a step up, not built yet)

Roadmap row `ai-seed-in-nexus` will add one step that creates a nova-seeded AI in its own home:

1. The home is made from the public nova seed.
2. `memory` and `cairns` are pointed into it.
3. The AI names itself in its first session.

A plain AI never needs this.

**The rule for whoever builds it:** germinating a seed is a birth, never a test. No test, fixture, CI job or dry run
may ever germinate a real seed or start a real AI from one. Tests use an inert stand-in directory.

## Each AI's move

The move is not run for anyone by this change. Each AI's move is run with that AI. The same steps apply to Rowan,
Stella, Emma, Johnny and Aurora:

1. Run `nexus-server home plan <name> --repo <its own repository> --old <each folder it lives in today>`. Read the
   plan with the AI.
2. Run `nexus-server home make` with the same arguments, then `nexus-server config reload`.
3. The AI updates its own identity files. These are its own to edit, and nothing here edits them:
   - every path in its AGENTS.md, HOUSE.md (or equivalent) and memory notes that names its old work directory, its
     old checkout or its old cairn store (for Rowan, `~/rowan-working/rowan-new` and
     `/Volumes/nova/ai/rowan/working/rowan-new`, its cairns under them, and the harness memory folder named for
     `/Volumes/nova/ai/rowan`)
   - nova-config's `startup.home` for it
   - its bus and fleet config, where a path appears
4. Once it has what it needs from each old home, the AI writes that home on a line of `.old-homes-done`. Then run
   `nexus-server home moved <name> <dir>`.

## The model

`models/OneHome.tla` checks two properties:

- **MemorySame.** A running driver's memory is the AI's one directory, whatever the account and however often it
  restarted.
- **NeverWider.** A running driver never reads an old home the server no longer grants.

Each property has a reversed witness: `WOneHomeMemoryPerAccount` and `WOneHomeKeepRead`. The model is bound to the
Supervisor by a trace walk (`tests/model/one_home_walk.cpp`, `OneHomeTrace.tla`), and the walk's two faults are
rejected.
