# The AI launcher

The launcher is the short-lived process the server runs in front of an AI's driver. It reads the server's profile
and the AI's registry row and committed home, decides the driver's flags (the profile's `policy.star`), writes the
AI's information for the server and the nova-* stand-ins, and then execs the driver. The driver gets its standing
instructions on a descriptor. A drivers file line names the launcher, then the driver:

```text
driver codex /home/me/.nexus/server/current/bin/nexus-server launch ai-driver /home/me/nexus-profile {ai} {harness} /home/me/.nexus/server/venv/bin/python -I -m nexus_rpc.driver codex --binary /usr/local/bin/codex
primary-driver claude ["/home/me/.nexus/server/current/bin/nexus-server", "launch", "primary-driver", "claude", "/opt/homebrew/bin/node", "/home/me/.nexus/server/current/drivers/claude/dist/src/main.js"]
```

There are two launchers. Both take the same commands and say the same words:

- **`nexus server launch`**, a verb of the one program (`src/server/launcher.cpp`). Under the name `nexus-server`
  the same verb is `nexus-server launch`. It needs no Python, and it runs profiles on the Starlark engine the server
  already embeds (`policy/native/src/driver_start.rs`). Setup writes it into new drivers files.
- **`python -I -m nexus_policy`** (`policy/nexus_policy.py`, `policy/ai_identity.py`, `policy/nova_steer.py`) is the
  reference. It stays installed and runs every drivers file written before the native launcher. It stays until the
  owner retires it, and CI runs the shared corpus against both launchers.

## Commands

```text
launch primary-driver <harness> <program> [<argument>...]
launch ai-driver <profile> <ai> <harness> <program> [<argument>...]      (friend-driver: its old name, with a notice)
launch driver <profile> <ai> <node> <entry> [<argument>...]              (the Claude driver of before identities)
launch check <profile> <ai> [--account NAME] [--resuming]
launch identity <profile> <ai> [--harness H]
launch bus-roster <profile> [--startup-policy]
launch bus-grants <profile>
```

Each command does what [policy.md](policy.md#ai-identity-at-startup) describes for the reference, in the same
order: the same checks, refusals and error lines. A start's failure goes out as a stand-in `hello` and one `error`
line. With `--check` among the arguments, the launcher does what a start does, writes nothing, and names the step
that failed ([driver-protocol.md](driver-protocol.md#checking-that-a-driver-can-start---check)). A command line
either launcher refuses exits 2. Each launcher words its usage in its own way, and `-h` prints the launcher's own
help.

A command the launcher does not have (a drivers file line written for another build's launcher) fails its AI loudly,
as a start's failure does: a stand-in `hello` and one `error` line naming the line and the launcher (the native
launcher its build, `build <hash>`; the reference "the Python launcher"), then the usage on standard error and exit 2.

## The launcher's line

The program starts its launcher from any of these, and nothing else (`src/launch_mode.h` `launcherWords`, the one
recogniser, which the bus roster asks):

```text
<dir>/current/bin/nexus-server launch ...                 (the name nexus-server)
<dir>/current/bin/nexus-server server launch ...
<path>/nexus server launch ...                             (any name that is not a helper's:
/Applications/Nexus.app/Contents/MacOS/Nexus server launch ...       nexus-signin-open, nexus-link-relay, a browser's)
<path>/nexus server server launch ...
```

A drivers file line may put absolute wrapper programs before it, each of which execs the rest. A plain line splits at
spaces and tabs; a `primary-driver` or `signin` line may instead be a JSON array, as setup writes it
(`["<dir>/current/bin/nexus-server", "launch", "primary-driver", "claude", ...]`).

## Switching a drivers file line, and back

An existing drivers file keeps working unchanged: nothing reads a line's launcher except to run it, and the
server's message bus reads its roster through the launcher of the line each AI starts on (`src/server/bus_grants.cpp`,
the line `resolveDriver` gives, its placeholders filled). To move one line to the native launcher, replace its launcher
words:

```text
<dir>/venv/bin/python -I -m nexus_policy      ->      <dir>/current/bin/nexus-server launch
```

In a JSON line, the first word `"<dir>/venv/bin/python", "-I", "-m", "nexus_policy"` becomes
`"<dir>/current/bin/nexus-server", "launch"`. To move it back, make the reverse change. The rest of the line stays as
it is. Each line moves alone.

**What a deploy of this build changes on a server whose drivers file was written before it.** `install` places the new
program, the drivers file is never rewritten (setup writes it only when there is none; an upgrade never runs setup's
config step over one), and every line keeps starting its driver through the Python launcher in `<dir>/venv`, which is
still installed. Rolling back, by `builds back` or by install's own rollback, works as before: an existing install
has no native line unless someone wrote one. What changes for the Python lines, as the reference itself was changed
to say what the native launcher says:

- A start's failure says "Check the server profile with the launcher's check command and retry." (a primary's,
  "Check the primary driver command in the server configuration and retry."), naming no program.
- A failure the reference used to end in a Python traceback (an exception outside the start's own refusals) is now
  the stand-in `hello` and one `error` line, as every other failure.
- Some refusals are worded by the launcher, not by Python: a registry answer that is not JSON ("nova-config could not
  read the AI registry"), a profile file that is not UTF-8 ("<file> is not UTF-8 text"), a file that is not JSON
  ("<file> is not valid JSON"). The 3-second timeout is the reference's own words, "driver_start did not finish within
  3 seconds (the policy evaluator was stopped)", in both.
- A profile JSON file (`config.json`, `identities.json`, `work-routes.json`) nested 901 levels deep or more is refused
  as "not valid JSON"; Python's reader took up to its recursion limit (about 990). The engine already refused a config
  past 256 levels.
- A command the launcher does not have is the stand-in `hello` and an `error` line (above), not the usage alone.
- With `LC_ALL` unset and a C or POSIX `LC_CTYPE`, the driver gets `LC_CTYPE=C.UTF-8` under every Python (below). On a
  Mac under Python 3.12, the version setup installs, it used to keep `LC_CTYPE=POSIX`.
- `hash()` in `policy.star` is refused (below): its value changed at each start.

The bus roster also recognises the native launcher's lines. A line moves only when someone edits it as shown above.
Each moved line stops one Python process at each driver start (the driver itself still runs on Python for the RPC
harnesses).

**A build older than the native launcher does not have it.** Native lines come only from setup on a server with no
drivers file (a fresh install, which has no older build to go back to) or from a deliberate edit. A server moved back
to a build from before this one by hand, with a native line in its drivers file, answers that line with its own usage
and exit 2, and no hello: that build's server ends the AI's start with "<ai>'s driver exited with status 2.", and after
its failed starts in a row the notice "nexus stopped starting <ai>'s driver after ... failed starts in a row", naming
the command; the other AIs are untouched. Move such a line back to the Python launcher as above. From this build on, a
command the launcher does not have says so in the AI's conversation (above).

## The driver's environment

The native launcher gives the driver what the reference's Python gave it, as well as what the launcher itself sets:

- SIGPIPE and SIGXFSZ ignored, as CPython ignores them at startup and its `execv` keeps them.
- With `LC_ALL` unset or empty and a C or POSIX `LC_CTYPE`, the environment's `LC_CTYPE` set to `C.UTF-8` (or
  `C.utf8`, or `UTF-8`, whichever the system has). This is CPython's own locale coercion (PEP 538) as 3.15 does it.
  Python 3.12 and before coerce `C` alone, and macOS names its locale `POSIX`, so the reference now does it itself
  (`nexus_policy.py` `coerce_c_locale`): the driver's locale no longer depends on the Python that runs the launcher.
- `PATH` with the stand-ins directory first, `NEXUS_NOVA_STAND_INS`, and `CLAUDE_ENV_FILE` when it is not already
  set (nova_steer.py). `NEXUS_WORK_ROUTES` is removed, and set again from `work-routes.json` for a Claude or
  Antigravity AI.
- The resource limits of the process that started it. Under the server that includes a core-file limit of 0, soft and
  hard: the server set it at its own start (`src/no_core.h`), so neither the launcher nor the driver writes a core
  file, as under the Python launcher. The `launch` verb does not set it again, so a launcher started by hand keeps
  the limits of the shell that started it.

## The corpus

`tests/launcher/corpus.json` holds 392 cases, `faults.json` 12 (below), and `corpus-darwin.json` and `faults-darwin.json`
the 4 a Mac alone has. Each case runs in a fresh directory of its own: a profile, a fake
`nova-config` registry on the `PATH`, an AI's home as a real git checkout, a server home, a temporary directory,
and a probe in place of the driver. The probe writes down how it was started: its argv, environment, the text on
its context descriptor, its working directory, open descriptors and ignored signals. The case also records the
launcher's status, standard output and error, the files it wrote (the ai-info file and the stand-ins, with their
modes), and the registry calls. `tests/launcher` (Go) runs them:

```sh
launcher-corpus check   --corpus tests/launcher/corpus.json --python <venv>/bin/python   # the reference
launcher-corpus check   --corpus tests/launcher/corpus.json --native <build>/nexus --installed   # the one program
launcher-corpus check   --corpus tests/launcher/faults.json --native <build>/tests/server/launcher_faults --faults
launcher-corpus compare --corpus tests/launcher/corpus.json --python <py> --native <nexus>
launcher-corpus record  --corpus tests/launcher/corpus.json --python <py>                # after a reviewed change
launcher-corpus record-native --corpus tests/launcher/corpus.json --native <nexus>       # the marked spans
```

`--installed` starts the native launcher as a drivers file does, `<dir>/current/bin/nexus-server launch`, with
`current` a link to a build under `builds/` and `nexus-server` the program's name there. A corpus file may name
another as `like_from`; its cases may then be like that file's.

The order of the cases is: the plain AI first (a primary conversation, no seed and no nova tools), then seeded AIs
for each harness, admin (`--no-sandbox`), limited (`--limit cwd`), each harness's extra flags, the profile
(missing, malformed, unreadable, through a link), the registry (missing, malformed, disabled, a harness mismatch),
the home (unreadable, not a checkout, uncommitted files, sizes), each refusal of `policy.star`'s answer, the
engine's language, `check`, `identity`, `driver`, `bus-roster` and `bus-grants`, the stand-ins, the locale, and the
command lines either launcher refuses. They cover every branch of nexus_policy.py, ai_identity.py and nova_steer.py
that a start, check or roster can reach; each case lists the branch it covers. `ctest -R
server_functional_launcher` runs the native launcher on every file for its system. The server-policy CI job (Linux)
runs the reference on `corpus.json` and `faults.json`, and the python-macos job on all four, each on Python 3.12 as setup
installs it (`uv venv --python 3.12`). On 3.12 the corpus found two differences from 3.14 and 3.15, each fixed in the
reference: a Mac's `LC_CTYPE=POSIX` was not coerced (above), and `hash()` of text changed at every start (below).

### Faults

A branch no input reaches on its own is taken on purpose. `tests/server/launcher_faults` is the launcher built with
`NEXUS_LAUNCHER_FAULTS`, where `NEXUS_LAUNCHER_FAULT` names the one branch a start takes (read once at its start and
taken out of the environment); a real build has none. The reference takes the same branch through
`tests/launcher/faults.py`, which runs `nexus_policy` with one call replaced:

| fault | the branch | the reference's call replaced |
|---|---|---|
| `program-timeout` | the registry or git past 10 seconds (it answers, and its time is up as it does) | `subprocess.run` raises `TimeoutExpired` |
| `evaluator-timeout` | policy.star past 3 seconds (its time is up at once) | `decision`'s clock past its deadline at once; the forked `evaluate_in_child` never answers |
| `evaluator-silent` | the evaluator exits 3 and says nothing: "policy evaluator exited 3 without an answer" | the forked `evaluate_in_child` returns 3 |
| `no-temporary-directory` | no candidate takes a file: "No usable temporary directory found in [...]" | tempfile's trial `open` refused |
| `stand-ins-disk-full` | a stand-in's write fails; the staging directory is removed | `Path.write_text` raises ENOSPC |
| `stand-ins-race` | another launcher places the stand-ins first; this one's staging is removed and theirs used | `os.rename` |
| `no-o-tmpfile` | the descriptor's file made by name and removed, as without `O_TMPFILE` | `tempfile._O_TMPFILE_WORKS` |
| `home-eperm` | macOS's privacy refusal of an AI's home (`faults-darwin.json`) | `os.listdir` raises EPERM |

The 4-line, 500-character cut on the evaluator's old-name notices needs none: the evaluator writes at most two
notices, each under 500 characters, so no input reaches the cut, in either launcher.

Run-dependent values are recorded as placeholders: `{root}` (the case's directory), `{uid}`, the ELOOP errno number,
macOS's `__CF_USER_TEXT_ENCODING`, and the identity digest in `check` and `identity` output. The stand-ins are
compared by the digest of their files, and a context over 4096 bytes by its digest. A case marked `show_stand_ins`
compares the files themselves.

## Where the engines differ

The reference runs profiles on the pure-Python `starlark` package, and the native launcher on starlark-rust 0.14.
The corpus found these differences:

- **Brought to the reference's behaviour** (in `driver_start.rs`; each has a case and a Rust test):
  - `if` and `for` at the top level of `policy.star` run. starlark-rust's standard dialect refused them.
  - A function that calls itself, directly or through others, is refused with "function 'f' called recursively". A
    check before each statement reads the call stack and places each frame in the `def` or `lambda` of policy.star
    it runs in: a definition twice on the stack is refused, as the reference refuses it, by its definition and never
    its name. Two functions of one name calling each other run in both; two closures made by one `def` are one
    definition in both. A lambda runs no statement, so a lambda that calls only itself is bounded by the step budget.
  - `json.decode` reads as the reference's own decoder does: keys in the order written, a repeated key's last value in
    its first place, integers past 64 bits exactly, NaN, Infinity and a lone surrogate refused, 256 levels deep at
    most, each refusal in the reference's words.
  - An AI's home file names take a part of letters, numbers, `_`, `.` and `-`, as Python's `\w` does: the Unicode
    categories L and N (`café.md`, `日記`, `½`), never a mark (`कि`). The tables are each engine's Unicode version.
  - `json.encode_indent` and `json.indent` exist and lay a value out as the reference does: one item to a line, an
    object's keys sorted, a tab by default, `prefix` and `indent` taken by name.
- **Brought to the native engine's behaviour in the reference** (`nexus_policy.py` `align_engine`; each has a case,
  "check: the engines on ..."). The pure-Python engine answers these by CPython's own rules, and starlark-rust's
  string methods cannot be changed from the host, so the reference takes Unicode's and the Starlark spec's rule, in
  its evaluator's process only:
  - `split`, `rsplit`, `strip`, `lstrip`, `rstrip` and `isspace` with no argument: U+001C to U+001F are text, not
    whitespace (CPython's `str.isspace` takes them; Unicode's White_Space does not). Every other code point the
    corpus tries (tab to carriage return, space, U+0085, U+00A0, U+1680, U+2000 to U+200A, U+2028, U+2029,
    U+202F, U+205F, U+3000; and U+180E, U+200B, U+FEFF, which neither takes) was already the same.
  - `splitlines`: lines end at `\n`, `\r\n` and `\r` alone (CPython's also at `\v`, `\f`, U+001C to U+001E,
    U+0085, U+2028 and U+2029).
  - `capitalize`: the first character upper case (`"ßx"` is `"SSx"`, CPython's title case gave `"Ssx"`).
  - `sorted(..., reverse = True)` keeps equal keys in their order, as the spec says (the pure-Python engine sorted
    and then reversed the whole list).
- **Refused in both:**
  - `hash()`, bound to None as `print` is. The reference's `hash` of text was CPython's, which takes a new seed
    at every start: a policy deciding by it could choose another model at each start.
  - `int()` and `float()` of text that is not ASCII (`int("١٢")`): CPython read every script's digits,
    starlark-rust reads ASCII alone.
- **The same, checked:** strings, numbers, big integers, collections, comprehensions, functions with defaults and
  `*args`/`**kwargs`, closures, lambdas, `set`, `json.encode`/`decode`, the frozen context and config, `print`
  bound to None, `load` refused, a name bound twice, `driver_start` defined twice, CRLF line endings, NaN in the
  config, the old names (`context["friend"]`, `"friends"`), `dict.popitem` (the first item), `%e`, `%f`, `%g`,
  `%x` and `%o`, `int("1_000")`, `int(" 12 ")` refused, `title`, `isdigit`, `lower` past ASCII, `split(None, 1)`,
  and `sorted` with equal keys.
- **Still different, marked in the corpus** (`engine_difference`; the status is the same, only the text differs):
  - A float's text. The reference writes Java's form; starlark-rust writes its own:

    | value | reference | native |
    |---|---|---|
    | `str(1e16)`, `"%s" % 1e16`, `"{}".format(1e16)`, `str([1e16])` | `10000000000000000.0` | `1e+16` |
    | `str(123456789.0)` | `123456789.0` | `1.234568e+08` |
    | `str(2.5e-5)`, `json.encode(2.5e-5)` | `2.5e-05` | `0.000025` |
    | `str(1e-3)`, `str(1e17)`, `str(0.0001)`, nan, inf, -0.0 | the same | the same |

  - A function's text: the reference writes `<function add>` and `<built-in function len>`; the native engine writes
    `policy.star.add` and `len`.
  - A lone surrogate in `config.json`'s text (`"a\ud800b"`): the reference keeps it, and the native launcher's JSON
    reader gives the engine U+FFFD in its place ("check: a config text with a lone surrogate").
  - A command the launcher does not have names the launcher: the native one `build <hash>`, the reference "the Python
    launcher (nexus_policy)" ("a command the launcher does not know").

  A profile that writes a float or a function into a model name, or compares a config text holding a lone surrogate,
  could get another model from each launcher. The shipped profiles do none of these.

  Each marked case holds the native text as exact spans (`native.spans`: the stream, the offset in the reference's
  text, the reference's words and the native's). Everything outside the spans is the reference's answer, and the
  driver's start, files and registry calls must be the reference's whole. A span is one line; a diagnostic's span lies
  inside the error's cause, after `Nexus driver policy: `.
- **The engines' error words** (`engine_diagnostic`, 38 cases): a syntax error, an undefined name, a failure the
  policy raises, a frozen value changed, `while`, type annotations, f-strings, `struct`, tabs, a byte order mark in
  `policy.star`, `int(" 12 ")`, `int()` and `float()` of text past ASCII, a call of `hash`, the tracebacks of
  recursion and of `json.decode`'s refusals (whose own words are the same), and the
  budgets. Both launchers refuse each of these, with the same status, the same stand-in hello, the same `fix`, and the
  same `Nexus driver policy: ` prefix. Only the engine's words after the prefix differ. The budgets are counted in each
  engine's own units: 50,000 steps and 2 MiB of allocations in the reference, 50,000 ticks and a 2 MiB heap in the
  native engine. A loop near the budget passes in both, and a policy past it is refused by both, though not always by
  the same budget. One allocation the engine makes whole before its heap counts it (`"x" * 2000000000`) is refused in
  the launcher's words, "policy.star used more than 256 MiB of memory": on macOS the launcher reads the evaluator's
  memory every 10 ms and stops it past 256 MiB; on Linux its address space is limited, and the engine's refused
  allocation is reported so. The reference refuses the same policy as an "excessive repeat".

## Where the two launchers could differ

These differences are outside the engine. The corpus reaches few of them, and they are listed here so that none is a
surprise:

- A lone surrogate (an escape such as `"\ud800"` in a JSON file) outside `config.json` (`work-routes.json`, the
  registry's answer) is kept as its three bytes and written back escaped. Text that Python could not encode at all is
  refused by Python with its own words, and the native launcher passes it through.
- `repr` of a string uses an approximation of Python's `str.isprintable` table (`launcher_text.cpp`). It is exact
  for ASCII and the common scripts, and it decides only how an error line quotes a path.
- JSON files nested more than 900 levels deep are "not valid JSON" in both launchers (the reference counts the
  nesting before Python's reader, whose own limit is its recursion limit), and the engine refuses a config past 256
  levels in both. The corpus holds 900 and 901.
- A NUL byte in a path or an argument: the native words are those of the Python version the corpus was recorded
  with (3.15). Python's own wording of these has changed between versions.
- An errno with two names (EAGAIN and EWOULDBLOCK, ENOTSUP and EOPNOTSUPP): the name `--check` reports is the one
  Python's errno module keeps on that system.
- An argument that is not UTF-8: Python escapes it as a surrogate and passes it on unchanged. The native launcher
  passes the bytes on as they are, which is the same on the wire.
- On Linux the policy evaluator's address-space limit is what the launcher has at the fork plus 256 MiB; on macOS,
  which has no such limit, the launcher stops an evaluator whose memory passes 256 MiB. The reference's limit is
  256 MiB of address space for its whole interpreter on Linux, and none on macOS. All are far above the engine's own
  2 MiB heap.
- The evaluator's timeout, and an evaluator stopped by a signal or ending with nothing said, are worded as the
  reference's forked evaluator words them (policy/nexus_policy.py decision): both launchers say the same.
- A start's failure says "Check the server profile with the launcher's check command and retry." (a primary's, "Check
  the primary driver command in the server configuration and retry."): the words name no program, since a server may
  have either launcher.

## What still needs Python at run time

After this layer, a server whose drivers file uses the native launcher still runs Python for these:

| What | Where it runs | Moves in |
|---|---|---|
| `python -I -m nexus_rpc.driver` | the driver of every Codex, Antigravity, Grok and Muse AI (drivers/rpc) | layers L3 to L5 |
| `python -I -m nexus_rpc.enroll` | each `signin` line: sign-in for those harnesses | layer L6 |
| `python -I -B -m nexus_rpc.usage` | the server's Codex subscription usage reader (src/server/server.cpp, found from the codex driver line) | layer L3 |
| `nexus-claude-auth` (`#!/usr/bin/python3 -I`) | the Claude login (src/server/nexus-claude-auth): `access` at each start of a Claude AI on a verified login (drivers/claude/src/verified.ts), `enroll`, `usage` and renewal from the server | layer L7 |
| `drivers/claude/bin/work/command` (`#!/usr/bin/python3 -I`) | inside a Claude AI's sandbox, its host-owned work routes (nova only) | when nova's pieces move |
| `nexus-receive` (`#!/usr/bin/env python3`) | each attachment the window sends (tools/nexus-receive) | plan item C3 |

`drivers/claude/bin/bus/nova-bus` is a shell script and needs no Python. Setup still makes `<dir>/venv`, with
`nexus_rpc` for the drivers above and `nexus_policy` as the reference launcher. A Claude AI on the native launcher
starts with no Python but the login helper's `access`, which layer L7 moves.
