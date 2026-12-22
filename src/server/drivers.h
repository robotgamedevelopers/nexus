// nexus-server's AIs: one driver supervisor (server/supervisor.h) per session, and the processes it asks for.
// Several sessions may be with one AI: each has a driver of its own. This is the hub's Responder: a prompt sent in
// a session goes to the session's supervisor, whose entries and durable state are committed with the window's action,
// and only then is anything written to a driver. A prompt queued goes at the end of the session's queue, and the
// supervisor takes the oldest at a turn's end (one per turn; a take and the person's entry are one step of the store).
// A stop goes to the session's supervisor at once, never behind anything, once the hub has counted the action. A
// change of the session's model or effort goes with its next turn's send; a change of its account ends its driver once
// no turn is open, and the next driver starts under the new account (part 5 of the roadmap gives it the account, and a
// summary of the session to start from). The AI's text not yet in a closed entry is the hub's open entry for the
// session (Hub::setOpen), shown to the windows as it grows and kept in memory only: it becomes a durable closed entry
// at its block's end, so a restart loses at most that block, and its turn is cut with a notice. It runs inside the
// server's one poll loop: each driver is a child process with non-blocking pipes for its standard input and output (its
// standard error goes to the server's log), in a process group of its own so that a signal reaches the harness it runs
// too. Its output is read a bounded chunk per round and cut into protocol lines, and its exit is collected without
// waiting. A driver that floods is read no faster than its effects are committed, so it fills its pipe and waits, and
// the link to the windows keeps its turn in the loop.
//
// Which program is a session's driver comes from the drivers file (server/driver_table.h), by the session's AI,
// read at each prompt.
//
// The process must ignore SIGPIPE, as nexus-server does: a driver that exits mid-write is then an error from write.
//
// Prax's process layer (lib/process) is not used: it can only end a process with SIGKILL, so a driver could not be
// sent SIGTERM and given a grace period first, and it serves each process from a thread of its own where the server
// runs one poll loop.

#pragma once

#include <sys/types.h>

#include <array>
#include <cstddef>
#include <functional>
#include <map>
#include <atomic>
#include <future>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "driver/protocol.h"
#include "server/bus_relay.h"
#include "server/credits_book.h"
#include "server/driver_table.h"
#include "server/note_store.h"
#include "server/reply_image.h"
#include "server/supervisor.h"
#include "policy/limits.h"
#include "server/swap_record.h"
#include "server/turn_stall.h"
#include "sync/hub.h"

struct pollfd;

namespace nexus::server {

// How long a driver whose output ended, or that stopped taking its input, has to exit before that is taken as the
// driver closing a pipe while it runs. A judgement, not measured: an exit follows the end of a process's output within
// milliseconds.
constexpr Millis kPipeGraceMs = 1000;

// The longest the loop waits while a driver process is alive, so that an exit is collected even when a process the
// driver started outside its group holds its output open (no end of output wakes the poll). A judgement, not measured:
// nexus-server's own loop wakes at least this often.
constexpr Millis kCollectMs = 1000;

// How often the drivers file is read again for the sessions that show down for want of a driver, so that one given a
// driver shows idle (and its queued prompts go on) without waiting for the person's next prompt. A judgement, not
// measured: the file is small, and a person who has just fixed it looks back within seconds.
constexpr Millis kResolveMs = 1000;

// The most of one driver's output read in one round of the loop. A judgement, not measured: a round's commits stay
// short, while a driver streaming text is read far faster than a person reads it.
constexpr std::size_t kReadChunk = 64 * 1024;

// The most a driver that has stopped reading its input may have waiting for it before it is taken as broken, as one
// whose input pipe fails (Drivers::flushInput): twice the most the protocol has written to it at once (a send, its
// settings and kMaxQueued steers, each a line of at most kMaxLineBytes), so a driver that is only slow never meets it.
constexpr std::size_t kMaxDriverInput = 2 * (driver::kMaxQueued + 2) * driver::kMaxLineBytes;

// The harnesses a driver adopted from an older build is retired at idle for (Drivers::Options::retireAtIdle): the rpc
// driver's (drivers/rpc). Its harness's process lives on between turns only while child agents or background programs
// it counts run, or their results wait, and it says busy all that while; with neither, no process of the harness's is
// alive but Antigravity's parked one, which runs nothing (the driver ends it the moment it does work of its own:
// driver.PARKS, models/RpcChildAgents.tla ParkedQuiet), so a retirement cuts nothing (a Codex code-mode cell, which
// Codex 0.167.2's app server reports to no one,
// ends with the app server at its turn's end: drivers/rpc/fixtures/codex-0.167.2-code-mode-cell.json). Never
// Claude: Claude Code keeps Monitor watchers (ambient tasks) and session schedules (CronCreate, ScheduleWakeup, /loop)
// alive between turns, and its driver reports neither.
inline constexpr std::array<std::string_view, 4> kRetireAtIdleHarnesses{"codex", "muse", "grok", "antigravity"};

// How long after its SIGKILL a driver's end reads the process table again, for evidence that what it killed is gone
// (Drivers::sweep). A judgement: a SIGKILL takes effect at once, and the read costs about a millisecond.
constexpr Millis kKillLookMs = 100;

class Drivers : public sync::Responder {
public:
    // Process and pipe seam so tests and trace walks (tests/server/pass_walk.cpp) run Drivers over in-memory pipes
    // with no OS processes, files or clock; null Options::host uses PosixHost.
    class Host {
    public:
        virtual ~Host() = default;
        virtual pid_t spawn(const std::vector<std::string>& argv, int* in, int* out, std::string* why) = 0;
        // With `env` (NAME=VALUE) over this process's environment: the process wall (wallEnv). A host that keeps
        // no environment (the walks' fakes) starts it as above.
        virtual pid_t spawn(const std::vector<std::string>& argv, const std::vector<std::string>& env, int* in,
            int* out, std::string* why) {
            (void)env;
            return spawn(argv, in, out, why);
        }
        virtual ssize_t write(int fd, const char* data, std::size_t size, int* err) = 0;
        virtual ssize_t read(int fd, char* data, std::size_t size, int* err) = 0;
        virtual void close(int fd) = 0;
        virtual void killGroup(pid_t pid, int sig) = 0;
        virtual bool exited(pid_t pid) = 0;
        virtual std::string reap(pid_t pid) = 0;
        // This user's processes, for following each driver's tree (server/driver_jobs.h). A host with no OS
        // processes (the walks' fakes) lists none, and nothing is followed.
        virtual std::vector<ProcRow> processes() { return {}; }
        // One signal to one process (an ended driver's job, by the pid processes() listed).
        virtual void killOne(pid_t pid, int sig) { (void)pid; (void)sig; }
    };

    struct Options {
        std::string table;              // the drivers file's path
        std::string home;               // the home directory, for an AI with no directory
        Timing timing;
        std::function<Millis()> clock;  // now, for the prompts the hub hands over
        std::string machine{};          // this server's machine, by its name in the fleet (server/home.h
                                        // serverMachine): an instance on another machine, or every instance while
                                        // this is empty, starts no driver here yet
        std::string hostName{};         // this machine's full host name, which an instance may name instead
                                        // (server/home.h sameMachine)
        bool secrets = false;           // the hub takes secret asks (Hub::secretsWith): each driver is told so after
                                        // its hello, and its ask-secret lines go to the hub
        std::function<std::string()> tableNow{};   // the drivers file's present path, read each time (the server
                                                   // gives it through its held server directory, so a directory moved
                                                   // aside keeps its file); `table` by name when empty
        Host* host = nullptr;           // null: PosixHost
        std::function<bool(std::string* text, std::string* problem)> readTable{};
        bool quiet = false;
        std::string verifiedHelper{};
        std::string authClaude{};
        std::string roadmap{};
        std::string cairn{};
        std::string cairnRoot{};
        std::string reserve{};
        std::string reserveRoot{};
        std::string toolkit{};
        std::string sandbox{};
        std::string vault{};
        std::string vaultRoot{};
        std::string fleetConfig{};
        std::string fleetStore{};
        std::string sprint{};           // nexus-sprint: nova-sprint's verbs as the calling AI (tools/sprint)
        std::string sprintServices{};   // the services.json whose `nova-sprint run` row it runs nova-sprint as
        std::function<void(const std::string&)> logged{};  // each line the drivers log, as written (the tests read it)
        std::string nova{};             // nexus-nova (tools/nova), the nova-tools commands as MCP tools
        // Recovery of a broken session (Supervisor's Config, kMaxRecoveries): 0 recoveries turns it off. Last (with
        // buildHold), so the server's positional initialiser of the fields above keeps its order.
        int maxRecoveries = kMaxRecoveries;
        Millis recoveryWindow = kRecoveryWindow;
        std::vector<Millis> recoveryBackoff{5'000, 30'000, 120'000};
        int maxFailedStarts = kMaxFailedStarts;  // consecutive failed starts before none starts (policy server_limits)
        int buildHold = -1;             // the server's hold on its build (builds::BuildHold::fd): each driver the
                                        // PosixHost starts inherits it as descriptor 3, so the build whose helpers
                                        // the driver was given stays held while the driver lives, across any swap
                                        // (a prune never removes it from under an adopted driver)
        // Runs a nova-bus send for a native send to an AI outside Nexus (server/bus_relay.h): runCommandWithInput in
        // the server; empty, every such send is refused.
        BusRelay::Runner busRun{};
        BusRelay::Spawn busSpawn{};     // a walk's or a test's: empty, std::async
        std::size_t maxInput = kMaxDriverInput;  // kMaxDriverInput; smaller in the tests
        // The time now in milliseconds since 1970 (Config::wallMs), for a usage limit's reset time: empty, nothing is
        // held for one. The server's system clock.
        std::function<std::uint64_t()> wall{};
        // The build this server runs (builds::BuildHold::hash; empty for a server run from no placed build): named in
        // the log line of a driver adopted from an older build and retired at idle (Supervisor::retireStale).
        std::string build{};
        // The harnesses whose driver reports every kind of live work the harness runs between turns as child agents or
        // busy, so that a stale driver of one, idle with neither, runs nothing (Supervisor::adoptedFromSwap): only
        // such a driver is retired at idle. The server's config may name others (`retire-at-idle`, docs/builds.md).
        std::set<std::string> retireAtIdle{kRetireAtIdleHarnesses.begin(), kRetireAtIdleHarnesses.end()};
        // The house (docs/house.md, server/house.h): an AI's nexus_rough_edge or nexus_asked, answered with the receipt or
        // why not; empty, no driver is told of the house and every such line is refused. `turnEnded` hears each turn an
        // AI ends, well (true) or in a harness or driver error (false).
        std::function<driver::BusResult(sync::SessionId, const std::string& ai, const std::string& harness,
                                        const driver::House&)> house{};
        std::function<void(const std::string& ai, bool ok)> turnEnded{};
        // nexus_ui (server/ui_call.h): an AI's call on the person's customization layer, a `house` line with action
        // "ui", answered with the layer's answer or why not. Empty: no driver is told "ui" and every such line is
        // refused.
        std::function<driver::BusResult(const std::string& ai, const driver::House&)> ui{};
        // nexus_version: a `house` line with action "version", answered with the server and client build versions.
        std::function<driver::BusResult(const driver::House&)> version{};
        // nexus_discord (server/discord_call.h): a `house` line with action "discord", run off the loop via
        // startFileJob with the AI's own Discord bot credential. Empty: no driver is told "discord" and every such line
        // is refused.
        std::function<driver::BusResult(const std::string& ai, const driver::House&)> discord{};
        // nexus_bsky (server/bsky_call.h): prepares an AT Protocol call synchronously (validating and checking
        // credentials.json) and returns either an immediate BusResult refusal or an off-loop worker returning BusResult.
        std::function<std::variant<driver::BusResult, std::function<driver::BusResult()>>(
            const std::string& ai, bool admin, const driver::BskyCall&)> bsky{};
        // The running build's source folder, its hash and Nexus's version (house::Source): each driver is told them,
        // and serves nexus_source from the folder. Empty: no source.
        std::string source{};
        std::string sourceBuild{};
        std::string sourceVersion{};
        // Where the wakes and the board are kept (server/note_store.h; the server's <dir>/notes): empty, or no wall
        // clock, and an AI's timed messages and board verbs are refused, saying so.
        std::string notesDir{};
        // The same, as it is when the notes are first opened: the server's directory held by descriptor
        // (Server::dirNow), so a server whose directory was moved keeps its notes in the moved one and makes nothing at
        // the old name. Empty: notesDir as given.
        std::function<std::string()> notesDirNow{};
        // Whether timed notes from other AIs wake `ai` (the friend-status notify filter's wake-from-others kind:
        // Hub::notifyOff(ai) & bit(NoteKind::WakeFromOthers) off). When not, one waits for a driver of its own already
        // running (its next turn's end), and never starts one. Empty: every AI is woken.
        std::function<bool(const std::string& ai)> wakesFromOthers{};
        // Runs a board file copy (in or out) off the loop. Empty: a thread of its own (std::async), joined before
        // Drivers goes. A test's: held, and run when the test chooses (no thread, no time).
        std::function<void(std::function<void()>)> runFiles{};
        // How a nexus_* tool's answer too large for one turn is given (policy server_limits tool_answer_bytes and the
        // rest, docs/policy.md): the NEXUS_TOOL_ANSWER value each driver is started with (toolAnswerEnv). Empty: the
        // defaults' value (policy::ServerLimits{}).
        std::string toolAnswer{};
        // How long a sub-agent shows no step before its driver shows it stalled (policy server_limits child_stall_ms):
        // the NEXUS_CHILD_STALL_MS value each driver is started with.
        std::uint64_t childStallMs = policy::ServerLimits{}.childStallMs;
        // When a session's turn shows stalled (policy server_limits turn_stall_ms and turn_stall_messages;
        // server/turn_stall.h): who shows it, and each admin AI is told.
        StallLimits stall{policy::ServerLimits{}.turnStallMs,
                          static_cast<std::uint32_t>(policy::ServerLimits{}.turnStallMessages)};
        // The accounts out of credits with a reset time ahead, kept across a start (server/credits_book.h; the server's
        // <dir>/credits). Read at start(), each session's supervisor taking its account's entry (Config::outAtStart),
        // and written as a session's credits run out with a reset time and come back (keepBook). Empty: in memory only.
        std::function<void(const std::string&)> sessionStarted{};
        std::string creditsBook{};
        // A planted fault for the swap record's reversed witnesses (models/SwapAdopt.tla, tests/server/swap_adopt_walk):
        // the code before 2026-12-05. RecordClosed names a closed session's supervisor in the record; AllOrNone refuses
        // the whole record for one entry it cannot adopt; ClosedLive takes a swap point while a closed session's driver
        // is still ending; DropEarly ends a dropped entry's driver inside adopt, before the image is sure to serve;
        // DroppedIdle leaves a dropped entry's session, still in the store, with no supervisor.
        enum class SwapFault { None, RecordClosed, AllOrNone, ClosedLive, DropEarly, DroppedIdle };
        SwapFault swapFault = SwapFault::None;
        // nexus_mail (server/mail_call.h, roadmap t-v1-mail-min): called on-loop to validate and resolve the calling
        // AI's own Mox mailbox credential, returning either an immediate BusResult refusal or an off-loop closure.
        std::function<std::variant<driver::BusResult, std::function<driver::BusResult()>>(
            const std::string& ai, bool admin, const driver::MailCall&)> mail{};
    };

    // Over the sessions in `store`; attach() the hub that commits to it before anything else.
    Drivers(const sync::SessionStore& store, Options options);
    ~Drivers() override;            // ends every driver still running: input closed, SIGKILL, collected
    // Whether the session `info` runs as admin (isAdmin, server/driver_table.h, over the drivers file and the accounts
    // and AIs held now): the one answer the server gives every admin check, the hub's `who` seat among them.
    bool admin(const sync::SessionInfo& info) const { return adminOf(info); }
    Drivers(const Drivers&) = delete;
    Drivers& operator=(const Drivers&) = delete;

    // The hub, which reads of each session what its driver holds untaken of its open turn (Hub::setHeldOf).
    void attach(sync::Hub& hub);
    // Each account out of credits with a reset time still ahead (the credits book; Unix seconds), for the health check
    // (health::World::outUntil): an AI on one is out of credits until then, not signed out.
    std::map<std::string, std::uint64_t> outUntil() const;
    // Each account whose harness could not reach its provider on its last turn (Supervisor::unreachable), with the
    // driver's cause, for the health check (health::World::unreachable): "can't reach", never signed out.
    std::map<std::string, std::string> unreachable() const;
    // The policy's timers and limits (policy/limits.h) for every session, running or started later: a driver's steps,
    // its failed starts and its recoveries. Takes effect from the next decision; writes and starts nothing.
    void setLimits(const policy::ServerLimits& limits);

    // What the server finds when it starts: each session whose driver had a turn open has it cut, and each with prompts
    // waiting starts a driver for them. False when the store did not take a step.
    bool start(Millis now);

    // sync::Responder: a send, a queue (Command-Enter) and a stop (Command-Escape) of the person's, each committed by
    // the hub with the window's action before anything is written to a driver.
    std::vector<sync::SessionChange> sendGoal(sync::SessionId id, const std::string& prompt) override;
    std::vector<sync::SessionChange> send(sync::SessionId id, const std::string& prompt) override;
    // A goal reminder (/goal): the server's prompt, not the person's, so it is skipped while the session's credits
    // are held (Supervisor::creditsHeld): nothing changes, and the next reminder comes at its time.
    std::vector<sync::SessionChange> remind(sync::SessionId id, const std::string& prompt) override;
    // The send or reminder just prepared was taken by a supervisor (pendingSup_), not refused with a notice.
    bool admitted() const override { return pendingSup_.has_value(); }
    // Claude Code, Codex and Grok report their native goal through driver::GoalReport.
    std::string nativeGoal(sync::SessionId id, const sync::SessionInfo&) const override;
    std::vector<sync::SessionChange> prepareBus(sync::SessionId id, const std::string& prompt, std::string& why) override;
    bool busHeld(sync::SessionId id) const override;
    bool busPeer() const override { return busPeer_; }
    std::vector<sync::SessionChange> queue(sync::SessionId id, const std::string& prompt) override;
    std::vector<sync::SessionChange> queueGoal(sync::SessionId id, const std::string& prompt) override;
    std::vector<sync::SessionChange> resetContext(sync::SessionId, const sync::DriverState&, bool compact) override;
    std::string aiInfo(const std::string&) const override;
    std::string catalog(const sync::SessionInfo&) const override;
    std::vector<sync::SessionChange> stop(sync::SessionId id) override;
    // The blank slate of session `id` (sync::Hub::blankSlate): its supervisor's (Supervisor::blankSlate), logged like
    // a stop with what it did; with no driver, the queue and what waits dropped as the hub's default does.
    std::vector<sync::SessionChange> blankSlate(sync::SessionId id, std::size_t queued, const sync::DriverState& state,
                                                const std::string& clearGoal) override;
    // Every wake `ai` set for itself cancelled, the notes saved (sync::cancelSelfWakes); how many.
    std::size_t cancelSelfWakes(const std::string& ai) override;
    std::vector<sync::SessionChange> flushGrowing(sync::SessionId id) override;
    std::vector<sync::SessionChange> takeQueue(sync::SessionId id, const std::string& join) override;
    void sent(sync::SessionId id, bool committed) override;
    // sync::Responder: what a new session with an AI is (its harness; no default account, model or effort yet), and
    // a session's settings, changed: from its next turn on.
    std::optional<sync::AccountRoutes> accountRoutes() const override;
    sync::SessionInfo defaults(const std::string& aiName) const override;
    void configured(sync::SessionId id, const sync::SessionInfo& info) override;
    void accountSwitched(sync::SessionId id) override;
    void settingChanged(sync::SessionId id, const std::string& line) override { log(id, line); }
    // sync::Responder: a session just made shows down when its AI has no driver configured.
    void made(sync::SessionId id) override;
    // sync::Responder: the login of `account` arrived (the secret dialog stored it): each session on it whose starting
    // is held back goes on (Supervisor::signedIn), without a restart.
    void signedIn(const std::string& account) override;
    // `account` was proved to have credits (a turn on it answered, or a usage lookup read Available): clears the
    // credits book and lifts out-of-credits state and holds across every session on `account`.
    bool accountCreditsAvailable(const std::string& account, Millis now, bool* changed = nullptr);
    std::string retireForSignOut(const std::string& account);
    // Whether a driver runs on `account` (its login is in use, so the server's renewer keeps it renewed), and whether
    // one holds work (busy: a turn, a start, a background agent; a renewal would end the access token it holds;
    // models/Renewal.tla).
    struct AccountUse {
        bool inUse = false;
        bool busy = false;
    };
    AccountUse accountUse(const std::string& account) const;
    // sync::Responder: the session's AI was taken out of ais.json, or put back (Supervisor::setPresent): taken
    // out, its open turn gets the person's stop and its driver is ended; while out, no driver starts for it, a prompt
    // sent is refused with a notice, and what is queued stays queued; put back, what waits goes on.
    void present(sync::SessionId id, bool present) override;
    // sync::Responder: the session was closed, idle (the hub closes no session a turn runs in or prompts wait in): its
    // driver is ended quietly, as at a server's stop, and nothing of it is committed from then on (commit drops it).
    void closed(sync::SessionId id) override;
    // sync::Responder: /merge is about to archive the session (docs/merge.md): its driver's end that follows signals
    // none of its background jobs (nothing is killed), and each job nexus has seen running is returned with its pid and
    // group, for the merged session's ledger.
    // sync::Responder: an archived session was loaded, its driver's state cleaned in the store (Hub::loadSession):
    // what is left of the driver its archive ended goes unread (its slot with it, so nothing of the archived turn is
    // committed into the loaded session), and the session shows as a restart shows it; its next prompt starts a
    // driver on the harness's own session (Supervisor's --resume of DriverState::session), as after a restart.
    void loaded(sync::SessionId id) override;

    // The secret dialog (docs/secrets.md): a driver's ask-secret goes to the hub once every slot is served (serve());
    // a malformed one (Hub::askSecret: not names, an account not set up or not linked to its AI, a file its
    // provider does not document, a reason that is not a safe line) ends the driver as a line refused. The one answer
    // to an ask comes back as its `secret` line (server/secret_lines.h), written to session `id`'s driver if that is
    // still alive past its hello (else it has nowhere to go, and is dropped). It never holds the value.
    void tellSecret(sync::SessionId id, const std::string& line);
    // The server is stopping: every driver is ended. Serve on until alive() is false.
    bool shutdown(Millis now);
    bool alive() const;     // any driver process not yet collected
    // Any session at work (Supervisor::holdsWork): a turn open, a driver starting for one, or a background agent its
    // driver reports. A server draining for a handover (server/drain.h) stops once this is false, and withdraws the
    // drain rather than cut what runs; a prompt that only waits is kept in the store, and the next server sends it.
    bool busy() const;

    // The loop: the descriptors to poll and how long the poll may wait; after it, serve() writes and reads what it can,
    // collects exits and passes deadlines. False when the store did not take a step; *changed when a session changed.
    std::vector<pollfd> fds() const;
    int waitMs(Millis now) const;
    bool serve(Millis now, bool* changed);

    // Group commit (DurableStore::beginBatch, flush): from hold() until release(), what a step tells a driver (bytes
    // written to its input, its input closed, a signal) is kept, not carried out, so that nothing of a step leaves the
    // server before the batch's flush has made it durable. A crash before then loses the batch and told no driver
    // anything: a prompt is still written at most once (AtMostOnce in models/Supervisor.tla; the reversed witness
    // WSupWriteBeforeFlush is a write carried out before its step is durable). release() carries out what was kept,
    // in the order it was told (writes, closes and signals interleaved as told), and is called only once the flush
    // has returned. A driver may be started while held, by a step of the same batch: its process exists before the
    // flush, but nothing reaches it, not even its input's first byte, until release(). A crash before the flush
    // leaves a started driver that was told nothing; its input closes with the server, and it ends.
    void hold() { holding_ = true; }
    void release(Millis now);
    bool holding() const { return holding_; }

    // Where session `id`'s reply images may come from (server/reply_image.h, docs/policy.md "Images in replies"): its
    // working directory on this machine, without the home's credential folders (homeDenied), ais.json's
    // "limit_keeps_out" and every other AI instance's directory inside it. False, with why, for a session this server
    // does not hold or whose directory is not here.
    bool imageScope(sync::SessionId id, ImageScope* scope, std::string* why) const;
    // The same scope, the one function both use: what a session's AI may read or write as files the server handles
    // for it (reply images; the board's attachments, with the temporary directory added, and saves).
    bool fileScope(sync::SessionId id, ImageScope* scope, std::string* why) const;

    // The process wall's own directories (policy::WallContext): each AI's directory on this machine (the drivers
    // file's `ai` rows and ais.json's instances here) and the temporary directories. Housekeeping's managed roots
    // start from these (docs/housekeeping.md).
    void wallDirs(std::vector<std::string>* aiDirs, std::vector<std::string>* temp) const;

    // The swap (docs/builds.md, "The swap"; models/handover/Handover.tla SrvSwap). swappable(): whether this is a swap
    // point for the drivers: no batch held and nothing kept for one (holding), no send between send() and sent(), no
    // secret ask or bus message read and not yet handed on, and no driver starting (its hello not yet read: what it
    // was started with is not settled until then), and no closed session's driver still ending. False, with why,
    // otherwise. swapSessions(): every open session's supervisor (Supervisor::snapshot) and driver process, for the swap
    // record; a closed session's is never named (models/SwapAdopt.tla RecordHeld).
    bool swappable(std::string* why) const;
    // The routes a native send to an AI outside Nexus takes (BusRelay::setRoutes): the config's bus launcher and
    // bus-names, and each inbox this server hooks with its Redis address. The server sets them at each read of the bus
    // roster.
    void setBusRoutes(std::string launcher, bool prefixed, std::map<std::string, std::string> inboxes,
                      std::map<std::string, std::string> lookupProblems = {}) {
        relay_.setRoutes(std::move(launcher), prefixed, std::move(inboxes), std::move(lookupProblems));
    }
    std::vector<SwapSession> swapSessions() const;
    // The sessions the store holds closed (install's `processes`: a driver of one ended by the person's close).
    std::vector<sync::SessionId> closedSessions() const { return store_.closedIds(); }
    // Each session whose driver, adopted from the build before by the swap into this image, this server retired at its
    // idle point (retireStale), with that driver's process: the `processes` answer's `retired` lines, so an install's
    // confirm takes it as carried through the swap (install.h Processes).
    const std::map<sync::SessionId, pid_t>& retiredAtIdle() const { return retiredAtIdle_; }
    // In the image swapped to, in place of start(): each session's supervisor adopted (Supervisor::adopt, under the
    // Config this server builds for it) and its driver process taken back with its pipes, its unwritten bytes and its
    // reader where it was. Nothing is started, written, committed or shown as anyone's act (PromptOnce,
    // NothingAsPerson, SwapKeepsWork): the windows are shown each session's open text and activity as they were. Every
    // other session is shown idle or down, as start() shows one with nothing to run, and nothing is started for it.
    // An entry for a session the store does not hold (a closed one), or whose reader state does not restore, is
    // dropped with a line in the log and its driver ended; every other entry is adopted (models/SwapAdopt.tla
    // SwapKeepsAdoptable). False, with why, only when the store fails. `from` is the build swapped from (SwapRecord::from). Each driver adopted runs that older build's
    // code and helpers (Supervisor::adoptedFromSwap), and is retired at its next idle point, so the next prompt starts
    // one of this build (Supervisor::retireStale; retireStale below); one idle now is retired here.
    bool adopt(const std::vector<SwapSession>& sessions, std::string* why, std::string from = {});
    // Once the image serves (the swap's point of no return): each entry adopt dropped is ended, its driver's whole tree
    // as any driver's end, its driver collected by serve when it has exited (never waited for here), and a session the
    // store still holds is started as start() starts one (an open turn recovered as after a restart). Returns how many
    // drivers were adopted. False, with why, when the store fails.
    bool endDropped(Millis now, std::size_t* adopted, std::string* why);
    // `nexus-server stale`: one line for each driver adopted from an older build that still runs, with why it is kept
    // (Supervisor::staleKept), or none.
    std::vector<std::string> staleReport() const;

    // A harness update (server/harness_update.h): while one runs, every driver started runs each program in `pins` as
    // the real file it names (a word of the driver's command equal to a key is replaced by its value), so that no turn
    // starts on the version being tried (models/HarnessUpdate.tla TurnsOnGood). Empty: none. A driver already running
    // keeps what it was started with; every session's next start is told at once.
    // `harness` names the harness being updated: for claude, a start whose command names no --claude (a drivers file
    // written before setup named the person's own claude) is given `--claude <the real file>`, as setup now writes it,
    // so that such a line is held to the version before like any other (harness_update.h pinHolds); empty: none given.
    void pinPrograms(std::map<std::string, std::string> pins, std::string harness = {});
    // Whether no AI on `harness` works: no turn open, no driver starting, no child agent or background work its
    // driver reports, on any session whose driver runs that harness (Supervisor::holdsWork), and no send between its
    // step and its commit. False with which session, otherwise (models/HarnessUpdate.tla NeverCut).
    bool harnessQuiet(const std::string& harness, std::string* why) const;

    const Supervisor* supervisor(sync::SessionId id) const;   // for the tests
    pid_t pid(sync::SessionId id) const;                      // -1 when no driver runs
    std::size_t unwritten(sync::SessionId id) const;          // bytes for its driver not yet written: for the tests

private:
    struct Process {
        pid_t pid = -1;
        bool nativeBus = false;
        std::string harness;            // as its hello names it
        int in = -1;                    // its standard input, our end
        int out = -1;                   // its standard output, our end
        std::string pending;            // bytes not yet written to it
        bool closeInput = false;        // close its input once `pending` is written
        driver::DriverReader reader;
        std::optional<Millis> brokenSince;  // its output ended, or its input stopped taking bytes
        std::string broken;             // which: "output" or "input"
        bool brokenTold = false;        // the supervisor was told
        Tracked tracked;                // every process it started, seen so far (server/driver_jobs.h track)
        Tracked finished;               // background jobs seen to end on their own since its last write (endJobs)
    };
    struct Slot {
        explicit Slot(Supervisor s) : sup(std::move(s)) {}
        Supervisor sup;
        std::unique_ptr<Process> proc;
        mutable int recoveries = 0;   // the supervisor's recoveries the hub was told of (showOpen, Hub::noteRestart)
        // An admin AI asked to start this session's driver again (adminStart): who, run at the slot's next serve.
        std::string startAskedBy;
        // Whether its turn answers (server/turn_stall.h): its driver's last output, and the messages delivered into the
        // open turn since. In memory only: a server that starts again watches afresh.
        TurnStall stall;
        bool stalledShown = false;    // told to the hub (and logged) as stalled
        bool stalledHeld = false;     // and stalled for messages its harness does not take in (TurnStall::Seen::held)
        std::uint64_t stalledSince = 0;   // the wall's time it went quiet, as told to the hub (0: not stalled)
        Millis stalledQuiet = 0;          // the watch's quietSince that time is of
        mutable std::string booked;   // the account this session put in the credits book as out (keepBook), or ""
    };

    std::string aiOf(sync::SessionId id) const;
    bool busPeer_ = false;      // the bus message prepareBus admitted last is peer talk (Supervisor's Prompt effect)
    bool listed(sync::SessionId id) const;     // its AI is in ais.json (false while the hub holds no registry)
    ResolvedDriver resolve(sync::SessionId id) const;           // resolveUnpinned with pins_ applied
    ResolvedDriver resolveUnpinned(sync::SessionId id) const;
    const accounts::Instance* instanceOf(const sync::SessionInfo& info) const;
    bool limitedOf(const sync::SessionInfo& info) const;
    bool adminOf(const sync::SessionInfo& info) const;
    bool sessionAdmin(sync::SessionId id) const;   // adminOf the stored session's info; false for none
    std::vector<std::string> keepsOut() const;
    // The old homes the AI may still read (docs/one-home.md): its ais.json "old_homes", less those its home's
    // .old-homes-done names, and only those that are directories now (a driver refuses a read directory not there).
    // None for a harness whose driver does not take --read-dir (home.h takesReadDirs).
    std::vector<std::string> readsOf(const std::string& aiName, const std::string& harness) const;
    // The process wall's variables for a driver started now (policy/host.h kWallReadVariable, kWallWriteVariable):
    // the server policy's lists for this machine's AIs, narrowed to the session's own directory for every driver, limited or not
    // (policy::limitedWall). Empty lists, never wider ones, when the policy fails.
    // Each configured directory the wall refused (policy::limitedWall) goes to `refused`, "<flag> <dir> <why>", and the
    // server starts the driver without it. NEXUS_AI_WRITERS names every directory an AI's tools write (each AI's own and
    // the temporary ones), for the launcher and the drivers to refuse a configured directory inside one.
    // An AI that is not the admin and has no temporary directory of its own (ownTemp refused it) gets `tempRefused`
    // set to why, and the caller does not start it: its TMPDIR is named empty, never left to the server's own.
    std::vector<std::string> wallEnv(const std::vector<std::string>& argv, std::vector<std::string>* refused = nullptr,
        std::string* tempRefused = nullptr) const;
    DriverTable readDriverTable(std::string& problem) const;
    ResolvedDriver resolveAI(const std::string& aiName, DriverTable* table = nullptr,
                             const std::string& account = std::string()) const;
    // The provider of `account` (empty: the AI's default account, else its first linked), as the hub holds it: the
    // harness of an AI the drivers file names no `ai` line for (resolveDriver). Empty when there is none.
    std::string accountHarness(const std::string& aiName, const std::string& account) const;
    Config config(sync::SessionId id, const ResolvedDriver& driver) const;
    Output syncSlot(sync::SessionId id, Supervisor& sup, Millis now);
    bool run(sync::SessionId id, Output out, Millis now, bool committed, bool* changed = nullptr);
    Supervisor& pending(sync::SessionId id, const ResolvedDriver& driver, Millis now);
    // `person`: typed by the person (a send), or the server's (a bus message, a goal reminder: Supervisor::prompt).
    std::vector<sync::SessionChange> prepareQueued(sync::SessionId id, const std::string& prompt, bool goalCommand);
    std::vector<sync::SessionChange> preparePrompt(sync::SessionId id, const std::string& prompt, std::string* busRefusal,
                                                   bool person, bool goalCommand = false);
    // `id` given (the driver's own step, commit): a failure is told in plain words (plainEntry); else as it is.
    // `session`: the session whose stored state the step follows (its turnMail; 0: `id`).
    std::vector<sync::SessionChange> changes(const Output& out, const Supervisor& sup, sync::SessionId id = 0,
                                             sync::SessionId session = 0) const;
    bool hiddenFailure(sync::SessionId id, const Effect& e) const;
    sync::EntryRef plainEntry(sync::SessionId id, const Effect& e) const;
    bool waitingInSession(sync::SessionId id);
    bool fileJobIn(sync::SessionId id) const;
    bool showOpen(sync::SessionId id, const Slot& t);
    void keepBook(const Slot& t);   // the session's credits into the credits book, written when it changed
    bool showResolved(sync::SessionId id, const ResolvedDriver& driver);
    bool commit(sync::SessionId id, const Output& out, bool* changed = nullptr);
    void carryOut(sync::SessionId id, Slot& t, const Command& c, std::vector<Output>& more, Millis now);
    void flushInput(Process& p, Millis now);
    void tell(Process& p, const std::string& line, Millis now);
    void readSome(sync::SessionId id, Slot& t, Output& out, Millis now, std::size_t limit, bool* changed = nullptr);
    // nexus_own release ended-work-<number> asked from session `id` (its output `out`): every session of the
    // same AI whose notice has that id releases it (Supervisor::releaseEndedWork). The answer names each and carries
    // its lines; none: empty, and `why` says so.
    std::string releaseEndedWork(sync::SessionId id, Output& out, const std::string& number, std::string& why);
    void collect(sync::SessionId id, Slot& t, Output& out, Millis now);
    void log(sync::SessionId id, const std::string& what) const;

    struct CatalogCache {
        Millis nextRead = 0;
        std::string json;
    };
    mutable std::map<std::pair<std::string, std::string>, CatalogCache> catalogs_;
    mutable std::string oldNamesSaid_;   // the drivers file's old-name notice last logged (readDriverTable)
    const sync::SessionStore& store_;
    Options options_;
    Host* host_ = nullptr;
    sync::Hub* hub_ = nullptr;
    std::map<sync::SessionId, Slot> slots_;
    mutable std::map<sync::SessionId, std::string> sessionAIs_;
    CreditsBook creditsBook_;       // Options::creditsBook as read at start() and kept since
    std::string creditsBookSaid_;   // the book's last write failure logged, so that it is said once
    // A send between send() and sent().
    std::optional<Supervisor> pendingSup_;
    Output pendingOut_;
    std::set<sync::SessionId> unresolved_;  // the sessions shown down for want of a driver: read again each kResolveMs
    Millis resolveAt_ = 0;
    bool started_ = false;
    bool holding_ = false;
    // What a step told a driver while holding, in order: a signal (sig) to its process group, or (sig 0) its input
    // carried out as far as it was told.
    struct Held {
        pid_t pid = -1;
        int sig = 0;
    };
    std::vector<Held> held_;
    // An ended driver's processes, sent SIGTERM at its exit and SIGKILLed at `deadline` (Timing::termGrace) if
    // still running (models/DriverEnd.tla Sweep). alive() stays true while one waits, so a stopping server ends them
    // before it exits.
    struct Sweep {
        sync::SessionId id = 0;
        EndPlan plan;   // what the end signalled (planEnd): its targets are what the sweep may end
        Millis deadline = 0;
        std::string asked;      // when nexus asked them to stop (SIGTERM), for what the AI is told
        bool killed = false;    // SIGKILL sent to what was left: the next read is the last look
    };
    std::vector<Sweep> sweeps_;
    Millis nextLook_ = 0;       // the next look at the drivers' trees (kJobRefreshMs)
    // A look at the running drivers' trees now (track): every one's, or `only`'s.
    void lookAtTrees(Process* only = nullptr);
    // The driver of `t` (exited, not yet collected) ends: its tree looked at once more, every process of it signalled
    // SIGTERM (its own group gets SIGKILL from collect), a sweep set for what outlives the grace, one line logged and,
    // for background jobs outside its group, a note for the AI's next send; nothing in the session's transcript.
    void endTree(sync::SessionId id, Slot& t, Millis now);
    // What endTree signals of a driver's tree, for any driver process (a slot's, or a swap record entry dropped:
    // endDropped): its background jobs SIGTERM now, a sweep for SIGKILL after the grace, one line logged.
    EndPlan endJobs(sync::SessionId id, Process& p, Millis now, std::vector<std::string>* lines = nullptr);
    // One session as start() makes it: false when the store did not take a step.
    bool startSession(sync::SessionId id, Millis now);
    // The swap record's entries adopt() dropped, ended by endDropped once the image serves (never before: a refusal
    // after adopt hands the record back whole, every descriptor open, to the build gone back).
    struct Dropped {
        sync::SessionId id = 0;
        std::optional<SwapProcess> process;
        std::string what;
    };
    std::vector<Dropped> dropped_;
    // A dropped entry's driver, SIGKILLed: collected by serve once it has exited, never waited for; said loudly once
    // when it outlives the grace.
    struct Stray {
        sync::SessionId id = 0;
        pid_t pid = 0;
        Millis deadline = 0;
        bool told = false;
    };
    std::vector<Stray> strays_;
    void collectStrays(Millis now);
    std::map<sync::SessionId, Millis> closedAt_;   // when each closed session was closed (swappable's refusal line)
    std::size_t adopted_ = 0;                      // drivers adopted from the record (endDropped's count)
    // SIGKILL for every sweep whose grace has passed, or for all of them (`all`: the server is ending them now).
    void sweep(Millis now, bool all);
    // The drivers' asks for secrets read this round, for the hub once every slot is served.
    struct Ask {
        sync::SessionId id = 0;
        driver::AskSecret ask;
    };
    std::vector<Ask> asks_;
    std::string swappedFrom_;   // the build the swap adopted the drivers from (adopt), for the stale drivers' log
    std::map<sync::SessionId, pid_t> retiredAtIdle_;   // retiredAtIdle()
    // A stale driver retired, if it is at an idle point and does not wait for the answer to a secret it asked for
    // (an ask read and not yet given to the hub, or a request the hub holds open for the session): its sign-in is
    // never cut. Appended to `out`.
    void retireStale(sync::SessionId id, Supervisor& sup, Output& out, Millis now) const;
    std::string sessionHarness(sync::SessionId id) const;   // the harness the session's driver runs
    bool retireAtIdleOf(sync::SessionId id) const;          // its AI's retire_at_idle (ais.json; true when absent)
    bool waitsForSecret(sync::SessionId id) const;
    struct SendMail {
        sync::SessionId session;
        pid_t pid;
        driver::BusSend message;
    };
    std::vector<SendMail> mail_;
    // Ended-work notices of other sessions an AI released (nexus_own release ended-work-<N>): their outputs, run after
    // the read of every slot (readSome reads one slot's driver; another's output is not run in the middle of it).
    std::vector<std::pair<sync::SessionId, Output>> releasedElsewhere_;
    // The wakes and the board (sync/notes.h, server/note_store.h; docs/notes.md): read at the first use.
    std::unique_ptr<NoteStore> notes_;
    bool notesTried_ = false;
    // A due wake refused for a cause that may pass (Hub::NoteDelivery::Refused): kept, and tried again no sooner than
    // this wall time; logged once per wake, not on every pass.
    std::map<std::string, std::uint64_t> wakeRetry_;
    NoteStore* noteBook();
    std::uint64_t wallNow() const { return options_.wall ? options_.wall() : 0; }
    // nexus_bus_status's notes verbs: scheduled, cancel, board, board post | read | save | take. Empty: not one. A verb
    // that copies files (a post with attachments, a save, a take of a note with files) copies them off the loop: it
    // sets *later, and its answer goes to the driver when the copy is done (serveFileJobs).
    std::optional<std::string> notesQuery(sync::SessionId id, const driver::BusQuery& q, std::string* why, bool* later);
    // nexus_bus_status start <name>, from session `from` (docs/continuity.md, "Why a driver is down"): an AI with fleet
    // admin (isAdmin: ais.json "admin": true and not limited, or the primary conversation's primary-admin) asks nexus
    // to start AI `name`'s driver again. Each of its sessions here
    // that shows down is answered for, one line each: held for a sign-in (or on an account signed out), nothing is
    // done and no login is asked (only the person signs in); down for a reason a start mends (Supervisor::adminStartable)
    // the start is asked of its slot (startAskedBy, run at its next serve: Supervisor::adminStart) and logged; down for
    // another reason, what mends it. Refused, in one line, for an AI without admin.
    std::string adminStart(sync::SessionId from, const std::string& name);
    // nexus_bus_status restart <name>, from session `from`: an AI with fleet admin (as adminStart) asks nexus to
    // restart AI `name` as the person's stop restarts it (Hub::apply of a Stop: the blank slate, Hub::blankSlate, the
    // one path Command-Escape, /stop and `nexus-server stop-turn` take), its harness ended at its first idle point and
    // a fresh one resumed for what waits. Its stop is then ended, unless the person had stopped it, so the messages
    // other AIs sent it go to the fresh driver. What it ends is said in the answer, logged with who asked, and written
    // into the AI's ended-work notice. Refused for the asking AI itself (its own turn would be stopped, and with it
    // this answer). The restart is run at the next serve, after every slot is read (restarts_).
    std::string adminRestart(sync::SessionId from, const std::string& name);
    struct RestartAsk {
        std::string by;     // the admin AI that asked
        std::string ai;     // the AI to restart
        std::string ended;  // what it ends, as the ended-work notice says it
    };
    std::vector<RestartAsk> restarts_;
    // Run each restart asked since the last serve. False when the store failed.
    bool serveRestarts(Millis now, bool* changed);
    // The stall watch of slot `t` at `now`: told to the hub, and logged, when it changes.
    void watchStall(sync::SessionId id, Slot& t, Millis now, bool* changed);
    // The turn a prompt being prepared was delivered into (preparePrompt), noted in its slot's watch once committed.
    std::uint64_t pendingDelivered_ = 0;
    // A board file copy running off the loop, and what the loop does when it is done: the answer, or empty with why.
    struct FileJob {
        sync::SessionId id = 0;
        pid_t pid = 0;
        std::string nonce;
        std::shared_ptr<std::atomic<bool>> done;
        std::function<std::string(std::string* why)> finish;
    };
    std::vector<FileJob> fileJobs_;
    std::uint64_t nextNoteStage_ = 0;
    void startFileJob(sync::SessionId id, const std::string& nonce, std::function<void()> work,
                      std::shared_ptr<std::atomic<bool>> done, std::function<std::string(std::string*)> finish);
    void serveFileJobs(Millis now, bool* changed = nullptr);
    // The threads copying (Options::runFiles empty): after notes_, so that they are joined before the store goes.
    std::vector<std::future<void>> fileWorkers_;
    // A timed nexus_bus_send: held as a wake; its receipt, or empty with why.
    std::string postWake(sync::SessionId id, const driver::BusSend& m, std::string* why);
    // Due wakes, each delivered once at a turn boundary of its recipient. True when any went.
    bool serveWakes(bool* changed);
    // The cursor of `ai`'s sessions again, after its wakes changed (a pending wake for itself shows it waiting).
    void showWaiting(const std::string& ai, bool* changed);
    // Native sends to AIs outside Nexus, sent on the message bus; each answer goes back to its driver if it lives.
    BusRelay relay_;
    std::map<std::string, std::string> pins_;   // pinPrograms: a harness's program, and the real file starts run
    std::string pinHarness_;                    // pinPrograms: the harness those pins are for
};

// A session number as the control socket's requests write it: decimal digits alone, at most 20, that fit in 64 bits.
// False for anything else, a number too big for 64 bits among them; it never throws.
bool parseSessionNumber(const std::string& digits, sync::SessionId* id);

// The session `nexus-server stop-turn <target>` names: a session number the store holds, or the name of an AI with
// exactly one session (the primary conversation is never named so). False, with why, otherwise.
bool stopTurnTarget(const sync::SessionStore& store, const std::string& target, sync::SessionId* id, std::string* why);

} // namespace nexus::server
