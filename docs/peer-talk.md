# Peer talk

The AIs of a nexus talk to each other over the bus: a card, a question about a file, "merged, go ahead". The person
watching an AI's tab reads it as their conversation with that AI, and the table's chatter stays out of it (Glenn,
2026-12-01, on AIs talking to each other without it filling his chat: "i'm totally OK with this."; and 2026-12-02,
on the count line this first drew: "i don't need or want to see 3 messages with stella").

## What the person sees

In stock hide mode (Command-H, on by default; `transcript_style.hide_mode.peer_talk` `"show"`), peer talk is drawn by
`transcript_style.hide_mode.kinds` (stock `["tool", "bus"]`): incoming bus messages and tool calls in the peer turn are
hidden, while the AI's own white prose messages (completed and growing) stay visible so the person sees the AI receiving
a message and acting on or discussing it (the owner, 2026-12-06; `window_functional_peer_talk`).

When `transcript_style.hide_mode.peer_talk` is set to `"fold"`, peer talk shows nothing at all in hide mode: no count
line, no Show control, no placeholder, no gap, except the AI's text that ends a peer turn with a question. The
transcript lays out as it would if the folded peer entries were not there (`window_functional_peer_talk`).

Nothing is hidden for good. Hide mode off (Command-H) shows every entry as it always did, each bus message whole under
its "message from <sender>" line; the store keeps every entry, and a reconnect keeps the same marks
(`durable_unit_peer_reconnect`).

Never hidden (even under `"fold"`):

- a turn the person started, and everything in it, including another AI's message the person's turn took in;
- everything after the person writes into a peer turn (a steer, or the queue taken in with an empty Enter): from
  there the turn is the person's;
- a notice: an error, a stop, an answer to the person's command, a sign-in, a switch;
- the AI's text that ends a peer turn with a question: it shows as the AI's text, whole, once the turn is over,
  because the person is the one it asks.

A goal's reminder, a wake and a recovery are not peer talk either.

## What the AI sees and does

The AI gets the same prompts and messages as before; only the person's view changes. Its bus tools say so
(`nexus_bus_send`'s description and `nexus_bus_status show agents`):

- in a turn another AI's message opens (peer talk), hide mode hides incoming bus messages and tool calls while showing
  any text the AI writes to the person;
- answer that AI with `nexus_bus_send`, and write text when the person should see what the AI is doing or asking;
- the AI may end a routine peer turn with no text when nothing needs to be reported to the person.

## How it is decided

The server decides, never the window: the driver supervisor (`src/server/supervisor.h`) marks a turn peer talk when
the prompt that opens it is a bus message the server admitted (`Supervisor::prompt` with `peer`, the
`peerWaiting_` list, `peerTurn_`). Every AI text and tool line of a peer turn is marked; a notice never is. A person's
message written into the turn clears the mark from there on; another AI's message written into a peer turn is marked
with it, into the person's turn is not; one given back at the turn's done waits as peer talk again. The bus entry
carries its prompt's mark (`Hub::receiveBus`, `Responder::busPeer`). The mark is stored with each entry
(`SessionEntry::peer`, `EntryChange.peer`, `StoreEntry.peer`; docs/formats.md) and sent to the window, which lays it out
in `itemsOf` (`src/view.cpp`, `src/peer_talk.h`).

The waiting marks and the open turn's mark are in memory only: after a swap or a restart, a bus message still waiting
opens a turn shown in full, which claims least.

The window's hiding is policy: `transcript_style.hide_mode.peer_talk`, `"show"` (stock: drawn by `hide_mode.kinds`, so
the AI's prose shows while bus messages and tool lines hide) or `"fold"` (shown as nothing except an ending question)
(docs/policy.md "Hide mode").

## The model

`models/PeerTalk.tla` owns the marks and the window's hiding over them: `PersonNeverPeer`, `PersonTurnNeverPeer`,
`JoinedIsPerson`, `Surfaces` (a notice always shows), `PeerFolded` (a peer turn's text before the person wrote into
it is marked, so hidden) and `FoldKeepsShown` (every entry that shows is exactly one item, and no item is peer talk).
Reversed witnesses: `keeps` (the person's message leaves the mark on), `busmarks` (another AI's message into the
person's turn is marked), `foldall` (the hiding swallows the shown entry after peer talk). It is
bound to the code by `tests/server/peer_talk_walk.cpp`, whose traces of the real supervisor TLC checks against the
model (`models/PeerTalkTrace.tla`); a walk with the `keeps` bug planted is rejected.

## Addressing a conversation tab

Use `nexus_bus_status` with `action: "show sessions"` to list open tabs across Nexus. Each row gives the owning AI, the session ID, the current display name, its bus address, and the model and effort the tab runs now (columns `Model` and `Effort`, after the address). Each is the tab's own setting, or `default` for its harness's default; in brackets, what it runs as when the harness's model catalog says: an alias's full id (`opus (claude-opus-5-5)`), the default model when the catalog names one (`default (grok-4.7)`), and a default effort the catalog gives for the model (`default (high)`). A default the catalog does not name (Claude Code picks its own) is `default` alone, never a guess. `who` with `name` lists the same per tab: `<ai>\tsession\tnexus-<ai>-<id>\t<tab name>\tmodel <model>\teffort <effort>\tpip <colour>[ since <time>][: <why>]`, one line per open tab, oldest first. Reading them changes nothing: only the person (`/model`, `/effort`) changes a tab's setting. Pass `name` to list one AI's tabs. When a page gives an `after` value, pass it as a string to read the next page.

Send to `nexus-<ai>-<session-id>` with `nexus_bus_send`. The ID survives a rename. Send to `nexus-<ai>-*` to reach that AI's open tabs. A send never comes back to the tab that sent it: to the AI's own tabs it reaches the others, and an address naming the sending tab itself is refused; the sender has its receipt alone. A reply with the received message ID goes back to the sending tab. An ordinary AI name still goes to its continuing conversation.
