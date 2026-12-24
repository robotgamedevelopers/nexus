# v1 parity fixture: tab-address

v1's behaviour for `nexus_bus_send` addressing as an AI sees it through MCP, written as data. Taken from release
v1.0.80 (`6f6b54693`); the lines cited are main `01058c7a`'s, where the cited code is the same. All names, ids and times are made up.

Covered:

- the four address forms: a bare name, `nexus/<name>`, `nexus-<ai>-<id>` and `nexus-<ai>-*`
- `reply_to`
- every refusal on the native path, including "Address the reply to the AI that sent the message."
- the receipt lines: the message id followed by `QUEUED ...`, `QUEUED since ...` or (through `nexus_bus_status delivery`)
  `DELIVERED ...`, and `Scheduled ...` / `Scheduled timer ...` for timed sends

`cases.json` holds 49 cases and 2 world events, run in order: later steps reply to ids that earlier steps captured.
The behaviour test that drives v2 with these cases is `tests/behaviour/v1-parity/tab-address/`.

## How v1 forms the answer

The MCP result is `{isError: Boolean(error), content: [{type: "text", text: error || receipt}]}`
(`drivers/claude/src/bus-sender.ts:155-156`, and `:88` for `nexus_bus_status`).

- **Immediate send:** `receipt` is `Hub::sendBus`'s id `nx-<sending session>-<32 hex nonce>`, then `"\n"`, then
  `Hub::busDelivery`'s line (`src/server/drivers.cpp:3253-3260`).
- **Timed send** (`at`, `in` or `every`): the receipt is `Drivers::postWake`'s `Scheduled ...` sentence
  (`src/server/drivers.cpp:3222-3232`, `3414-3462`).
- **Driver checks:** the driver refuses some things itself before the server sees them
  (`bus-sender.ts:131-153`): a key without a time, `every` without a key, `at` together with `in`, and a subject
  holding U+2028 or U+2029. It also handles `reply_to` given as a message bus id (`<digits>-<digits>`): it turns that
  into a native send whose body starts `In reply to message bus id <id>`.

## Address resolution (`src/sync/hub.cpp:1658-1768`)

| What `to` is | What v1 does | Lines |
|---|---|---|
| `nexus/<name>` | The same AI as `<name>`. This prefix turns off tab addressing, and an unknown `<name>` is refused with "No nexus AI here is named ..." | 1661-1663, 1714-1718 |
| `nexus-<ai>-<digits>` or `nexus-<ai>-*` (when that whole string is not itself the name of an AI) | A tab address. It must match open tabs of that AI, excluding the sender's own tab. With no match, the refusal says either "this session" or "No open tab matches". A non-numeric suffix is just a name | 1671-1700 |
| A tab-addressed send | The recipient's header gets `Reply address: nexus-<sender>-<sending session>` | 1762-1764 |
| Your own name with no `reply_to` | Refused with "Choose another AI" | 1708-1712 |
| A name that is not an AI here | Goes to the message bus roster; if the roster doesn't have it, refused | 1713-1737 |
| A `reply_to` that was not received in this tab | Refused with "Reply with the message ID received in this conversation." | 1740-1746 |
| A `reply_to` whose original sender isn't the `to` AI | Refused with "Address the reply to the AI that sent the message." | 1748-1752 |
| A tab address plus a `reply_to` naming a different tab | Refused with "The tab address and the original sender of this reply differ." | 1755-1758 |
| A bare name | Goes to that AI's first tab on its default instance, or to the replied-to tab | 1767, 1800-1808 |
| A recipient that is stopped, off duty or signed out | The message is held | 1812-1827, 2082-2112 |

## Receipt lines (`Hub::busDelivery`, `src/sync/hub.cpp:2269-2324`)

- `DELIVERED at <UTC>: <ai> was given it in a turn.`: a turn took the message in (`busWritten`, 2156-2170).
- `QUEUED at <UTC>: given to <ai>'s driver, for its next turn.`: written to the recipient's driver and not yet taken in.
- `QUEUED since <sent UTC>: nexus holds it. <hold reason>`: held, with the reason from `holdReason` (2082-2112).
- `<UTC>` is `YYYY-MM-DDTHH:MM:SSZ` (`busSentLine`, `src/sync/bus_peer.h:89-100`; `timeOf`, hub.cpp 2007-2010).
- For a send to several tabs, the line describes the lowest-numbered recipient session (2283-2286).
- `nexus_bus_status delivery <id>`:
  - answers that line to any tab of the AI that sent the message
  - answers anyone else with "No message with that id was sent from this conversation's AI." (1241-1244), which is not
    an error

The `STOPPED`, `WAKE FAILED`, `RETURNED` and restart suffixes need a restart or the person's stop, so they are left out
of this card.

## Timed sends (`src/server/drivers.cpp:3414-3462`, `src/sync/notes.cpp:197-293`)

- A timed send goes to yourself, or to an AI named with `nexus/` or bare. A tab address is refused as "not one".
- A timed send can't also carry `reply_to`.
- Times are UTC, as `YYYY-MM-DDTHH:MM:SSZ`.
- When a keyed wake or timer replaces an earlier one, the receipt says `replacing <old id> (key <key>)`.

## Not covered

- Schema-level refusals (`drivers/rpc/nexus_rpc/tools.json:129-175` patterns such as `/` in a name or a bad
  `reply_to` shape): the harness refuses those before nexus answers, so they produce no nexus text.
- A successful relay to an AI outside nexus: that answer comes from nova-bus (`src/server/bus_relay.h`), not from
  nexus.

## Placeholders

| Placeholder | Meaning |
|---|---|
| `{tab:N}` | The session id of world tab N |
| `{id:NAME}` | Captures a message id |
| `{wake:NAME}` | Captures a wake id |
| `${NAME}` | A value captured earlier |

Any other text is exact.
