// The versions of what the window and nexus-server send each other, and how a window and a server of different
// versions agree on one (docs/formats.md says the whole scheme). A window and a server never have to be the same
// version: each reads every older format, a format from 2 on frames each session and entry so that a reader skips the
// fields it does not know, and a link uses the newer format both ends read.

#pragma once

#include <cstdint>
#include <string>

namespace nexus::sync {

// The sessions state (sync/sessions.h), down from the server to the window, and the actions (sync/actions.h), up.
//   1  the first: no activity, entry kinds Person, AI and Notice; nothing framed, so a reader of 1 reads exactly 1.
//      A server that states no format (one before formats were stated) sends 1, and a window that states none reads 1.
//   2  each changed session and each entry framed by its length, the session's activity after its settings, and entry
//      kind Tool. A reader of 2 reads any later format, skipping what it does not know.
//   3  the open secret requests after the sessions (sync/secrets.h), each framed by its length; and the actions, up,
//      framed too (sync/actions.h), with the secret dialog's answer and cancel. A window of format 2 receives no
//      requests, and the server counts it as unable to take one.
//   4  the state and the actions as schema's variable tables (schema/Nexus.schema: SessionsDiff and ActionsDiff), where
//      every field, enum value and list rides under the hash of its name: a reader skips and counts what it does not
//      know, reads what an older writer left out as its declared default, and reads an enum value it does not know as
//      None (an entry kind as a notice, an activity as busy, an action kind as unknown). From 4 a later version adds
//      fields and values in the .schema file and does not raise the format; a new format number is for a change an
//      older reader cannot read through. Formats 1 to 3 are the hand-written codecs, kept for windows and servers from
//      before 4 and never extended.
//   5  format 4's tables with the in-app sign-in (sync/signin.h): SessionsDiff.signins, the live flows as each window
//      sees them, and the action kinds SignInClaim, SignInOpened and SignInCallback. A format 4 reader reads through
//      them (the field skipped, the kinds unknown and refused alone) but would never act on a flow, so the server
//      must know which windows do, and that is the link's format, from the Hello: it writes the flows and takes the
//      sign-in actions only on a link of 5 or later, and while no linked window is, it asks for a login by a paste.
//   6  format 5 without bus message folds (a bus message shows whole): SessionChange.folds, the table Fold and the
//      action kind SetFold are out of the schema. Each end of 5 and 6 reads the other through (a SetFold from a window
//      of 5 reads as an unknown kind, counted and refused alone; a server of 5's folds are skipped and counted), so a
//      server's floor (kMinPeer) stays 1; the number marks where folds left the wire (docs/formats.md). Every server of
//      6 was built after the last action kind (TakeQueue) and carries out every kind a window sends; a server of 5
//      may predate one (SignOut's account, ResolveLimit, SignInCancel, SignInCode, Close, View, TakeQueue, each added
//      within 5), read it as unknown, count it and drop it while the window goes on as if it took. So 6 is also the
//      first format whose server acts on all a window sends (kActsFormat), and a window states it as its Hello's
//      min_peer (kOldestServer): a server of 5 is refused in one line that says to update nexus-server. No number
//      moved for that, nor for Hello.schema (below): both read through.
//   7  a changed queue sends what changed: SessionChange.queue_skip and queue_keep name the run of the queue the window
//      holds that the new one keeps, and `queue` carries only the prompts after it. A reader of 6 would skip the two
//      and take the rest for the whole queue, so the server writes them only on a link of 7 or later; on an older link
//      a queue goes whole, as before. A diff of 7 that keeps no run (both 0) is one a reader of 6 reads the same, so
//      no floor moves: each end of 6 and 7 links, at 6. It is what lets a queue of any length reach a window over
//      several frames (sync/pacer.h, models/QueueFrames.tla).
//   From here on, every edit of schema/Nexus.schema moves schema's build version (kSchemaBuild, below), and the build
//   fails until kSchemaBuild is set to the new one: the author of the edit decides, there, whether an older peer must
//   be refused (a kind or a field the other end must act on: raise kStateFormat and the floor of the end that must act,
//   so a new action kind raises kActsFormat with it) or reads through (the default: the number stays).
constexpr std::uint32_t kStateFormat = 7;

// The first format that carries secret requests down and secret answers up.
constexpr std::uint32_t kSecretsFormat = 3;

// The first format written as schema's tables.
constexpr std::uint32_t kTablesFormat = 4;

// The first format that carries sign-ins down and the sign-in actions up.
constexpr std::uint32_t kSignInFormat = 5;

// The first format whose queue diffs keep a run of the queue the window holds (SessionChange.queue_skip, queue_keep).
constexpr std::uint32_t kQueueRunFormat = 7;

// The first format whose server carries out every action kind a window sends (format 6 above).
constexpr std::uint32_t kActsFormat = 6;

// The oldest format this build reads, and the oldest window a server of this build serves: the server's Hello's
// min_peer. Every format is, today.
constexpr std::uint32_t kMinPeer = 1;

// The oldest server a window of this build works with: the window's Hello's min_peer. A server below it would read
// an action kind this window sends as unknown and drop it, so the window refuses it, and the server (from Hello on)
// refuses the window, each with the one plain line that says to update nexus-server.
constexpr std::uint32_t kOldestServer = kActsFormat;

// schema's build version of schema/Nexus.schema (the generated nexuswire::BuildVersion, schema/gen/NexusTable.h):
// the version of the tables this build speaks, which each end's Hello names. formats.cpp fails the build when the
// generated one differs, so the link's format and the schema cannot drift apart (kStateFormat, above, says what to
// decide). schema's tables carry no order between build versions and no mark of what a peer must act on, so the
// refusal itself is decided on the formats; two ends of the same format whose build versions differ are compatible
// (schema's read rule: a name a reader does not know is skipped and counted), and each end logs the two.
// AI.readiness, ready_reason and ready_fix (the health check) read through: an older window skips them, as it does
// EntryChange.continues (an AI text that goes on its block: it draws the pieces apart, as before).
// SessionChange.credits_account (the "Out of credits" bubble names the account) reads through: an older window skips it
// and its bubble says "Out of credits" alone.
// EntryChange.answer (an answer to the person's own command, shown in hide mode) reads through: an older window skips
// it and shows the answer as the notice it was.
// SessionChange.primary_name (the primary conversation's AI's own name, on its tab) reads through: an older window
// skips it and labels the tab with its harness's product, or "Chat" before that.
constexpr std::uint64_t kSchemaBuild = 0x8056dea551d1b020ull;

// What each end says first on a link (schema/Nexus.schema table Hello): the format it speaks (proto), the oldest of
// the other end it works with (minPeer), and schema's build version of the tables it speaks (schema; 0: an end from
// before it, which stated none). An end refuses the link only when the other's proto is below its own minPeer;
// otherwise the link speaks the older of the two protos.
struct Hello {
    std::uint32_t proto = 0;
    std::uint32_t minPeer = 0;
    std::uint64_t schema = 0;
    bool operator==(const Hello&) const = default;
};

// This build's Hello as a server says it: it serves every window from kMinPeer.
constexpr Hello kHello{kStateFormat, kMinPeer, kSchemaBuild};
// This build's Hello as a window says it: it works with a server from kOldestServer.
constexpr Hello kWindowHello{kStateFormat, kOldestServer, kSchemaBuild};

// The Hello of an end that sent none but stated a format, as an end from before Hello did: it speaks that format (0:
// it stated none, so 1) and works with every older one.
inline Hello statedFormat(std::uint32_t format) {
    return Hello{format == 0 ? 1 : format, 1, 0};
}

// A Hello as schema's variable table, in lowercase hex, which goes in one word of a line (link/bootstrap.h).
std::string helloText(const Hello& hello);
// The Hello `text` holds. False, with why in one line, when it is not lowercase hex of a Hello that loads, or its
// proto is 0. `unknown` (when given) counts the fields of a later version's Hello this build skipped.
bool readHello(const std::string& text, Hello* out, std::string* why, int* unknown = nullptr);

// How the window states its Hello and its format to `nexus-server new` over ssh: environment variables, which a
// nexus-server from before them ignores (an argument it would refuse). A nexus-server from before Hello reads only the
// format.
constexpr const char* kStateFormatVariable = "NEXUS_STATE_FORMAT";
constexpr const char* kHelloVariable = "NEXUS_HELLO";

// The format a link uses: the newer of the two that both ends read, so the older of the two stated.
inline std::uint32_t linkFormat(std::uint32_t window, std::uint32_t server) {
    return window < server ? window : server;
}

// Whether a window on a link of `format` (linkFormat of the two Hellos' protos) acts on the in-app sign-in: the one way
// the server knows it, with no second capability mechanism. With no such window linked, a login is asked for by a
// paste (sync/hub.h SignInHooks::takers).
inline bool takesSignIn(std::uint32_t format) {
    return format >= kSignInFormat;
}

// Empty when a window stating `window` can be served by a server whose floor is `oldest`; otherwise the one plain
// line the window shows (the server also logs it).
std::string windowRefusal(std::uint32_t window, std::uint32_t oldest = kMinPeer);
// Empty when a window can read a server answering with `server`, given the window's floor `oldest`; otherwise the one
// plain line the window shows.
std::string serverRefusal(std::uint32_t server, std::uint32_t oldest = kMinPeer);

// The server's decision on a window's Hello, against its own: empty when the link may be made, else the one plain line
// the window shows (the server logs it too). It refuses a window whose proto is below the server's minPeer, and, so
// that the window hears it at once rather than from its own check, a server whose proto is below the window's minPeer.
std::string refusalOfWindow(const Hello& window, const Hello& server = kHello);
// The window's decision on the server's Hello, against its own: empty, or the one plain line it shows.
std::string refusalOfServer(const Hello& server, const Hello& window = kWindowHello);

// Which end a refusal (refusalOfWindow, refusalOfServer) says to update: the end whose proto is below the other's
// minPeer. None when the two may link.
enum class UpdateSide { None, Window, Server };
UpdateSide sideToUpdate(const Hello& window, const Hello& server);

// The refusal in a failed bootstrap's line (link/bootstrap.h: nexus-server new's last line, a server's ERROR line
// after "nexus-server: "): the sentence from where windowRefusal or serverRefusal starts it (every server from Hello
// on says it in the same words); empty when the line holds none.
std::string refusalIn(const std::string& line);

// Two Hellos that may link but name different schema build versions (both stated one): compatible, by schema's read
// rule, and the one line each end logs; empty when they name the same, or either stated none.
std::string schemaDifference(const Hello& window, const Hello& server);

} // namespace nexus::sync
