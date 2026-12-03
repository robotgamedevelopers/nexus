# Peer talk

The AIs of a nexus talk to each other over the bus: a card, a question about a file, "merged, go ahead". The person
watching an AI's tab reads it as their conversation with that AI, and the table's chatter stays out of it (Glenn,
2026-12-01, on AIs talking to each other without it filling his chat: "i'm totally OK with this."; and 2026-12-02,
on the count line this first drew: "i don't need or want to see 3 messages with stella").

## What the person sees

In hide mode (Command-H, on by default), peer talk shows nothing at all: no count line, no Show control, no
placeholder, no gap. The transcript lays out as it would if the peer entries were not there
(`window_functional_peer_talk`).

Nothing is hidden for good. Hide mode off (Command-H) shows every entry as it always did, each bus message whole under
its "message from <sender>" line; `transcript_style.hide_mode.peer_talk` `"show"` draws peer talk in hide mode as any
entry of its kind; the store keeps every entry, and a reconnect hides the same (`durable_unit_peer_reconnect`).

Never hidden:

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

- a turn another AI's message opens is peer talk, which the person does not see;
- answer that AI with `nexus_bus_send`; text in the turn does not reach the person;
- the AI may end such a turn with no text at all: nothing is owed to the person;
- to ask the person something from it, end the turn with the question.

## How it is decided

The server decides, never the window: the driver supervisor (`src/server/supervisor.h`) marks a turn peer talk when
the prompt that opens it is a bus message the server admitted (`Supervisor::prompt` with `peer`, the
`peerWaiting_` list, `peerTurn_`). Every AI text and tool line of a peer turn is marked; a notice never is. A person's
message written into the turn clears the mark from there on; another AI's message written into a peer turn is marked
with it, into the person's turn is not; one given back at the turn's done waits as peer talk again. The bus entry
carries its prompt's mark (`Hub::receiveBus`, `Responder::busPeer`). The mark is stored with each entry
(`SessionEntry::peer`, `EntryChange.peer`, `StoreEntry.peer`; docs/formats.md) and sent to the window, which hides it
in `itemsOf` (`src/view.cpp`, `src/peer_talk.h`).

The waiting marks and the open turn's mark are in memory only: after a swap or a restart, a bus message still waiting
opens a turn shown in full, which claims least.

The window's hiding is policy: `transcript_style.hide_mode.peer_talk`, `"fold"` (stock: shown as nothing) or
`"show"` (docs/policy.md "Hide mode").

## The model

`models/PeerTalk.tla` owns the marks and the window's hiding over them: `PersonNeverPeer`, `PersonTurnNeverPeer`,
`JoinedIsPerson`, `Surfaces` (a notice always shows), `PeerFolded` (a peer turn's text before the person wrote into
it is marked, so hidden) and `FoldKeepsShown` (every entry that shows is exactly one item, and no item is peer talk).
Reversed witnesses: `keeps` (the person's message leaves the mark on), `busmarks` (another AI's message into the
person's turn is marked), `foldall` (the hiding swallows the shown entry after peer talk). It is
bound to the code by `tests/server/peer_talk_walk.cpp`, whose traces of the real supervisor TLC checks against the
model (`models/PeerTalkTrace.tla`); a walk with the `keeps` bug planted is rejected.
