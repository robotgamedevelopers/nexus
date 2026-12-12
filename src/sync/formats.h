// The versions of what the window and nexus-server send each other, and how a window and a server of different
// versions agree on one (docs/formats.md says the whole scheme). A window and a server of neighbouring builds link and
// read each other through (the link speaks the older of the two formats, and schema's tables skip and count what a
// reader does not know); an end below the other's floor is refused in one plain line.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace nexus::sync {

// The sessions state (sync/sessions.h), down from the server to the window, and the actions (sync/actions.h), up, as
// schema's variable tables (schema/Nexus.schema: SessionsDiff and ActionsDiff), where every field, enum value and list
// rides under the hash of its name: a reader skips and counts what it does not know, reads what an older writer left
// out as its declared default, and reads an enum value it does not know as None (an entry kind as a notice, an
// activity as busy, an action kind as unknown). A later version adds fields and values in the .schema file and does
// not raise the format; a new format number is for a change an older reader cannot read through.
//   1-5 gone (2026-12-01): the hand-written codecs of 1 to 3, format 4's tables before the in-app sign-in, and 5's,
//      whose server may drop an action kind a window sends. No window or server below 6 is served or linked to:
//      each end's floor is 6 (kMinPeer, kOldestServer), and docs/formats.md keeps their history.
//   6  the floor: every server of 6 carries out every action kind a window sends (kActsFormat), so no window's
//      action is dropped unread (models/Hello.tla NoSilentDrop).
//   7  a changed queue sends what changed: SessionChange.queue_skip and queue_keep name the run of the queue the window
//      holds that the new one keeps, and `queue` carries only the prompts after it. A reader of 6 would skip the two
//      and take the rest for the whole queue, so the server writes them only on a link of 7 or later; on an older link
//      a queue goes whole, as before. A diff of 7 that keeps no run (both 0) is one a reader of 6 reads the same, so
//      no floor moves: each end of 6 and 7 links, at 6. It is what lets a queue of any length reach a window over
//      several frames (sync/pacer.h, models/QueueFrames.tla).
//   Every edit of schema/Nexus.schema moves schema's build version (kSchemaBuild, below), and the build fails until
//   kSchemaBuild is set to the new one: the author of the edit decides, there, whether an older peer must be refused
//   (a kind or a field the other end must act on: raise kStateFormat and the floor of the end that must act, so a new
//   action kind raises kActsFormat with it) or reads through (the default: the number stays).
constexpr std::uint32_t kStateFormat = 7;

// The first format whose ends state a Hello (below). An end below it states its format alone, and is refused at once
// by its proto, which is below every floor.
constexpr std::uint32_t kHelloFormat = 4;

// The first format that carries sign-ins down and the sign-in actions up. Every link today is at or above it (the
// floor is 6); SignInHooks::takers (sync/hub.h) still asks it of each link.
constexpr std::uint32_t kSignInFormat = 5;

// The first format whose queue diffs keep a run of the queue the window holds (SessionChange.queue_skip, queue_keep).
constexpr std::uint32_t kQueueRunFormat = 7;

// The first format whose server carries out every action kind a window sends (format 6 above).
constexpr std::uint32_t kActsFormat = 6;

// The oldest format this build reads, and the oldest window a server of this build serves: the server's Hello's
// min_peer. A window below it is refused in one plain line that says to update nexus (windowRefusal).
constexpr std::uint32_t kMinPeer = kActsFormat;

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
// EntryChange.peer (peer talk, shown as nothing in hide mode) reads through: an older window skips it and shows the entry
// as it always did.
// EntryChange.compaction and SessionChange.compacting (the compaction bubble, docs/compaction.md) read through: an older
// window skips both, draws a compaction's entry as the notice it is, and shows no "Compacting…" while it runs.
// SessionsDiff.terminals_served, terminal_epoch and terminals, and the actions TerminalCreate, TerminalInput,
// TerminalResize and TerminalClose with Action.terminal, columns and rows, read through: an older window skips the
// terminals and shows none, and a window sends a terminal action only to a server that says terminals_served.
// Action.off_machine reads through: an older server ignores it and starts Codex's browser flow (a window off its
// machine then waits for a device page and says to sign in from the server machine), and an older window leaves it
// false, which is the browser flow it always had.
// SessionInfo.name, harness_name and prompt_name (a session's names, docs/formats.md "Session names") read through: an
// older window skips them and labels the session from the prompts it holds; an older server leaves them empty.
// SessionInfo.archived_ms and the action Load (Command-L, docs/formats.md "Archived sessions") read through: an older
// window skips the time and never sends a load; a window sends Load only for a session a server's page of archived
// sessions named (`nexus-server archived-page`), which an older server has no verb for, so it never reads one.
// Action.opening reads through: an older server skips it, shows Command-N's opening prompt as the person's entry and
// names the session from it (the window then labels it from the prompts it holds, past that one), and an older window
// leaves it false.
// SessionInfo.clean (a session with nothing in it yet but notices, docs/formats.md "Clean sessions") reads
// through: an older window skips it and asks before it archives; an older server leaves it false.
// Hello.version (the nexus build version that sent Hello, docs/formats.md "Agreeing on a format when the window
// connects: the Hello") reads through: an older peer skips it, and a newer peer reads its absence as empty.
// Hello.ui_bundle and SessionsDiff.ui_bundle_stamp and ui_bundle (the client UI bundle from the server,
// sync/ui_bundle.h) read through: an older server skips the window's stamp and sends no bundle, and an older window
// states no "ui-bundle" capability, so its link carries none (and would skip both fields if it got them); each keeps
// the window on its own file.
// ClientReply only answers SessionsDiff.client_call on a link advertising client-call.
// Neither an old server nor an old window can start that exchange (docs/formats.md).
// SessionsDiff.client_template is read through. A client omitting client-template
// gets no template, and a server predating it ignores the capability.
// Dashboard.id (#1894, the optional stable dashboard profile key) reads through: an older reader skips it, and its
// absence means the name (docs/formats.md, as #1894 decided; it left this number behind, and main stopped building).
constexpr std::uint64_t kSchemaBuild = 0xbc0d539e6801cb5full;

// What each end says first on a link (schema/Nexus.schema table Hello): the format it speaks (proto), the oldest of
// the other end it works with (minPeer), schema's build version of the tables it speaks (schema; 0: an end from before
// it, which stated none), and the nexus build version (version; empty: an end before 1.0.27). An end refuses the link
// only when the other's proto is below its own minPeer; otherwise the link speaks the older of the two protos.
struct Hello {
    std::uint32_t proto = 0;
    std::uint32_t minPeer = 0;
    std::uint64_t schema = 0;
    std::string version = {};
    // What this end does that an older end of the same proto may not, words separated by single spaces (kCapMerge);
    // empty from an end before it. Read through (docs/formats.md, "Capabilities in the Hello").
    std::string capabilities = {};
    // A window's: the stamp of its client policy bundle (sync/ui_bundle.h), stated with kCapUiBundle; empty, none.
    std::string uiBundle = {};
    bool operator==(const Hello&) const = default;
};

// A server that carries out /merge and /close all (docs/merge.md): a window sends neither to one whose Hello lacks it.
inline constexpr char kCapMerge[] = "merge";
// A server that makes the blank slate (Hub::blankSlate; Glenn, 2026-12-09): it takes a stop that says kStopAll
// (sync/client.h). A window sends one only to a server whose Hello names it; to one known to lack it, a plain stop of
// every session of the AI, as before.
inline constexpr char kCapBlankSlate[] = "blank-slate";
// A server whose every stop of the person's is the blank slate (Glenn, 2026-12-10: "its a blank slate. tabula rasa."):
// a plain stop (Command-Escape, /stop) stops the whole AI, so an archive's own stop says kArchiveClose (sync/client.h
// closeActions) to stop that session's turn alone. To a server known to lack it, the archive's stop is plain, as before.
inline constexpr char kCapStopBlank[] = "stop-blank";
// A window that takes the server's client UI bundle (sync/ui_bundle.h): its Hello says the stamp of its own
// (Hello::uiBundle), and the server's state for its link carries the server's once they differ. A window that does
// not say it gets none.
inline constexpr char kCapUiBundle[] = "ui-bundle";
// A window that takes a snapshot of the client template at connect. Older windows omit this capability.
inline constexpr char kCapClientTemplate[] = "client-template";
inline constexpr std::size_t kMaxClientTemplateBytes = 64 * 1024;
// The window answers preference requests on its own machine.
inline constexpr char kCapClientCall[] = "client-call";
// Whether `capabilities` (a Hello's) names `word`.
bool hasCapability(std::string_view capabilities, std::string_view word);

// This build's Hello as a server says it: it serves every window from kMinPeer.
extern const Hello kHello;
// This build's Hello as a window says it: it works with a server from kOldestServer.
extern const Hello kWindowHello;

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
