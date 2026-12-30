// Engine Layer A10: Sync (docs/design/nexus-2-layers.md, "A10 Sync").
// Replicates committed A2 Store snapshots and incremental tx batches over Core named byte channels
// ("sync.state", "sync.cmd", "sync.blob"), deduplicates client commands by (client_id, cmd_seq), and
// preserves zero-drop replica + pending-command state across live Engine swaps and link outages.
#pragma once

#include "codec.h"
#include "status.h"
#include "store.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::sync {

inline constexpr const char* kChannelState = "sync.state";
inline constexpr const char* kChannelCmd = "sync.cmd";
inline constexpr const char* kChannelBlob = "sync.blob";
inline constexpr const char* kSyncDedupKind = "__sync_cmd_dedup";

// Sync wire 2 adds the window incarnation (client_epoch) to the hello, commands, acks and the
// window handover, the acked watermark in the hello's third field, and CommandWatermark (13).
// A wire-2 server still serves wire-1 windows as wire 1 did (their hello's third field is not
// trusted, their dedup is in memory). A wire-2 window needs a wire-2 server: it states
// min_reader_major 2, so a wire-1 server refuses it with a SyncError (VersionMismatch) and the
// window says, in one line, that the server is too old. min_reader_major is the oldest peer
// major an end works with; SyncVersion::compatible applies it both ways.
// The records themselves (transcript_log.h, session_info.h) are of one build: window and server are swapped as a pair
// (docs/design/nexus-2.md), so a record a newer server writes is not promised to an older window.
inline constexpr std::uint16_t kWireMajor = 2;
// Wire minor 1 adds BlobRefused (14): a blob request the server will not answer with bytes.
// Wire minor 2 adds UploadChunk (15) and UploadAnswer (16): a file the window sends the server (an attachment).
// Wire minor 3 adds HistoryFloors (17), HistoryRequest (18) and HistoryPage (19): a window that asks for it in its
// hello is sent the newest entries of each transcript, and the older ones when it asks.
// Wire minor 4 adds WindowVersion (20): the version of the window's build, for nexus_version. It is no field of the hello:
// a server of wire 2.3 refuses a hello with a byte more than it knows, and the hello goes before the server has said its wire.
inline constexpr std::uint16_t kWireMinor = 4;
inline constexpr std::uint16_t kWireMinorBlobRefused = 1;
inline constexpr std::uint16_t kWireMinorUploads = 2;
inline constexpr std::uint16_t kWireMinorWindowVersion = 4;
inline constexpr std::size_t kMaxWindowVersionBytes = 64;
// What a snapshot carries of each transcript for such a window: v1.0.80's Tail (src/sync/sessions.h:252): the newest
// entries, at most so many, while their text totals at most so many bytes; the newest always. And one page of older
// ones: v1's Hub::historyPage (src/sync/hub.cpp:4500).
inline constexpr std::size_t kHistoryTailEntries = 16;
inline constexpr std::size_t kHistoryTailBytes = 16u * 1024u;
inline constexpr std::size_t kHistoryPageEntries = 256;
inline constexpr std::size_t kHistoryPageBytes = 64u * 1024u;
inline constexpr std::uint8_t kHelloTailBit = 0x80;     // in the hello's view byte
inline constexpr std::uint16_t kMinReaderMajor = 1;        // a server reads windows of wire 1 and up
inline constexpr std::uint16_t kWindowMinServerMajor = 2;  // a window needs a server of wire 2 and up
inline constexpr std::size_t kMaxFrameBytes = 32u * 1024u * 1024u;
inline constexpr std::size_t kDefaultChunkBytes = 32u * 1024u;
// What the server does for one window in one tick before it goes on with its loop: a time (ServerOptions::now_ms), for what a
// frame costs is known only then (a command writes to the disk), and the bytes sent in answer on a channel. A share, not a
// limit: the next tick takes the next (ServerSync::more_to_read), and each channel has one frame a tick whatever the time.
inline constexpr std::int64_t kMsPerTick = 20;
inline constexpr std::size_t kBytesPerTick = 4u * 1024u * 1024u;
// One upload (an attachment) at most: v1.0.80's bound (tools/nexus-receive MAX_BYTES). It goes in chunks of at most
// kUploadChunkBytes, one at a time: the window sends the next only when the server has answered the last. A chunk's
// frame must fit what a link takes in one write: the UDP link refuses a write past its queue (core/link/link.h
// tx_queue_limit, 262,144 bytes), for ever, so the chunk is half of that (engine.cpp checks it as it compiles).
inline constexpr std::size_t kMaxUploadBytes = 32u * 1024u * 1024u;
inline constexpr std::size_t kUploadChunkBytes = 128u * 1024u;
inline constexpr std::size_t kMaxUploadNameBytes = 255u;
inline constexpr std::size_t kMaxBlobIdBytes = 4096u + 64u;   // a path (Linux's PATH_MAX, the longest) and its session
inline constexpr std::size_t kMaxUploadSessionBytes = 128u;

enum class Code {
    Ok,
    Refused,
    NotFound,
    Failed,
    Busy,
    Closed,
    VersionMismatch,
    OutOfOrder,
    GapCompacted,
    AckEvicted,
};

struct Status {
    Code code = Code::Ok;
    std::string message;
    bool is_ok() const noexcept { return code == Code::Ok; }
    static Status ok() { return Status{}; }
    static Status make(Code c, std::string why) { return Status{c, std::move(why)}; }
};

const char* code_name(Code code) noexcept;

struct SyncVersion {
    std::uint16_t wire_major = kWireMajor;
    std::uint16_t wire_minor = kWireMinor;
    std::uint16_t min_reader_major = kMinReaderMajor;
    std::uint32_t core_version = 1;
    std::uint32_t interface_version = 1;
    std::uint32_t engine_version = 1;

    static bool compatible(const SyncVersion& local, const SyncVersion& remote) noexcept {
        return local.wire_major >= remote.min_reader_major && remote.wire_major >= local.min_reader_major;
    }
    // A saved blob (a handover) only has to be readable: its writer may be older than this end.
    static bool readable(const SyncVersion& local, const SyncVersion& blob) noexcept {
        return local.wire_major >= blob.min_reader_major;
    }
};

// The one-line refusal for an incompatible peer, naming the end that is too old and what to do.
// local_is_server: this end is the server (the peer is a window), else the reverse.
std::string version_refusal(const SyncVersion& local, const SyncVersion& remote, bool local_is_server);

// Named byte-stream transport abstraction matching Core Layer 4's named channels.
class ChannelTransport {
public:
    virtual ~ChannelTransport() = default;
    virtual Status send(const std::string& channel, const void* data, std::size_t size) = 0;
    virtual Status receive(const std::string& channel, void* data, std::size_t capacity, std::size_t& out_got) = 0;
    virtual std::uint64_t connection_id() const { return 0; }
    // The server gives up on this link (its outbox passed ServerOptions::max_outbox_bytes): a
    // transport that can closes it, so the window reconnects and says hello anew. why is one line.
    virtual void drop_link(const std::string& why) { (void)why; }
    // The two ends speak versions of the sync that do not go together (version_refusal): why, and whether the
    // window is the one to update, by the versions themselves. The words may be the other end's.
    virtual void refused(const std::string& why, bool window_too_old) { (void)why; (void)window_too_old; }
    // How the link to the server stands, for a transport that knows: one to another machine (app/engine/remote_link.h).
    // Core's own two children are one pair on one machine: their transport says nothing, and is never quiet.
    struct Standing {
        bool connected = false;         // a session whose server is heard; false from the first moment it is lost
        std::uint64_t heard_ms_ago = 0; // with connected
        std::string problem;            // why the latest attempt failed, while there is no session
        std::string host;               // the machine, as the person named it
    };
    virtual std::optional<Standing> standing() const { return std::nullopt; }
};

// In-memory bidirectional named-channel pair supporting outage/drop/partial-read simulation for tests and walks.
class MemoryChannelPair {
public:
    MemoryChannelPair();
    ChannelTransport& server_side() { return server_ep_; }
    ChannelTransport& window_side() { return window_ep_; }

    void set_outage(bool down) { std::lock_guard<std::mutex> g(mu_); outage_ = down; }
    bool in_outage() const { std::lock_guard<std::mutex> g(mu_); return outage_; }
    void set_max_read_chunk(std::size_t n) { std::lock_guard<std::mutex> g(mu_); max_read_chunk_ = n; }
    void inject_server_to_window(const std::string& ch, store::ByteSpan bytes);
    void inject_window_to_server(const std::string& ch, store::ByteSpan bytes);
    void drop_channel_queues(const std::string& ch);
    // Times the server side dropped the link (drop_link), and the last reason it gave.
    std::uint64_t links_dropped() const { std::lock_guard<std::mutex> g(mu_); return links_dropped_; }
    std::string last_drop_reason() const { std::lock_guard<std::mutex> g(mu_); return last_drop_reason_; }
    // Test hook: while held, the server reads nothing on this window->server channel (bytes queue),
    // so a test can deliver sync.cmd before sync.state, as a real transport may.
    void hold_window_to_server(const std::string& ch, bool held) {
        std::lock_guard<std::mutex> g(mu_);
        if (held) held_w2s_.insert(ch); else held_w2s_.erase(ch);
    }

private:
    class Endpoint final : public ChannelTransport {
    public:
        Endpoint(MemoryChannelPair& pair, bool to_server) : pair_(pair), server_side_(to_server) {}
        Status send(const std::string& channel, const void* data, std::size_t size) override;
        Status receive(const std::string& channel, void* data, std::size_t capacity, std::size_t& out_got) override;
        void drop_link(const std::string& why) override;
    private:
        MemoryChannelPair& pair_;
        bool server_side_;
    };

    struct ChannelRing {
        std::vector<std::uint8_t> buf;
        std::size_t head = 0;
        std::size_t available() const noexcept { return buf.size() - head; }
        void reset_keep_cap() noexcept {
            buf.clear();
            head = 0;
        }
    };

    mutable std::mutex mu_;
    bool outage_ = false;
    std::size_t max_read_chunk_ = 0;
    std::map<std::string, ChannelRing> w2s_;
    std::map<std::string, ChannelRing> s2w_;
    std::set<std::string> held_w2s_;
    std::uint64_t links_dropped_ = 0;
    std::string last_drop_reason_;
    Endpoint server_ep_{*this, true};
    Endpoint window_ep_{*this, false};
};

struct SyncCommand {
    std::string client_id;
    std::uint64_t cmd_seq = 0;
    std::string name;
    store::Bytes payload;
    std::uint64_t client_epoch = 0;
    // The window's name for what others may read (ServerOptions::public_name), set for a handler. Its client_id and epoch
    // are its own secret: a handler decides by them, and writes them nowhere a window or a log reads.
    std::string public_name{};
};

struct CommandResult {
    std::uint64_t cmd_seq = 0;
    bool accepted = true;
    std::uint32_t code = 0;
    store::Bytes payload;
};

enum class SyncStep {
    SendHello,
    ApplySnapshot,
    ApplyDelta,
    RefuseOutOfOrder,
    SendCmd,
    ExecCmd,
    DedupCmd,
    SaveHandover,
    RestoreHandover,
    VersionRefused,
    SyncBlob,
};

struct SyncEvent {
    SyncStep step = SyncStep::SendHello;
    std::uint64_t seq = 0;
    std::uint64_t cmd_seq = 0;
    std::size_t count = 0;
};

class SyncObserver {
public:
    virtual ~SyncObserver() = default;
    virtual void on_step(const SyncEvent& ev) = 0;
};

// An optional WindowHello field. Old windows keep the complete stream.
enum class TranscriptView : std::uint8_t { Full, HideBus, FoldPeers };

struct ServerOptions {
    SyncVersion version;
    std::size_t max_chunk_bytes = kDefaultChunkBytes;
    // Acks past this many move from the recent list to the spillover list; neither list drops an
    // ack by count (row 3.9). An ack leaves only once the window's watermark is at or above its
    // seq (apply_watermark_unlocked), so a retried command always gets its real outcome.
    std::size_t max_cmd_history_per_client = 64;
    // Durable dedup records, one per (client_id, client_epoch). There is no count bound (row 3.9;
    // v1 has none). A drained record (its window reported every outcome in it) keeps no ack, only its
    // last seq, so a replay under that epoch is refused; a newer epoch of the client_id erases it.
    // So drained records grow by one per fresh window lineage: production windows have no client_id
    // of their own, so the newer-epoch erase never fires for them. Each is a few bytes; acceptable.
    // Bytes of acks a wire-2 window has been sent but not reported, per window. Past this the server
    // drops the link (as for max_outbox_bytes): it must not stop reading, since the report itself comes
    // on sync.cmd. The window's next hello carries its watermark on sync.state and trims the list. A
    // wire-1 window never reports, so past this its oldest acks go. v1 has no bound on held command
    // outcomes (it holds none per command); 4 MiB is an analogue of v1's nearest bound, the largest
    // diff a v1 window takes (src/sync/codec.h:108 kMaxDiffBytes). 0 = no bound.
    std::size_t max_unreported_ack_bytes = 4u * 1024u * 1024u;
    // Commands held per client while their epoch waits for its hello (see handle_command), by
    // bytes, not by count (row 3.9; one command is always held, whatever its size). Past the bound
    // the server stops reading sync.cmd until the hello is in: nothing is dropped or answered early.
    // v1 holds no commands on the server, so it has no value here; 4 MiB is the same bound as the
    // unreported acks above (an analogue of v1's kMaxDiffBytes), the most one window may make the
    // server keep.
    std::size_t max_parked_bytes_per_client = 4u * 1024u * 1024u;
    // Bytes the server may hold for the window in its outbox (frames the link refused), all
    // channels together. It reads no hello or resync request while sync.state frames wait, so a
    // slow window holds at most one snapshot (plus acks and blob chunks); a window that stops
    // reading for good would make it grow without end, so past this the server drops the link
    // (ChannelTransport::drop_link), forgets what it held for it, and tick returns Closed with the
    // reason. Keep it above the largest snapshot a window may need. 0 = no cap.
    std::size_t max_outbox_bytes = 256u * 1024u * 1024u;
    SyncObserver* observer = nullptr;
    // A clock that only goes forward. With one, a tick ends its share after kMsPerTick as well.
    std::function<std::int64_t()> now_ms;
    // If supplied, only these Store kinds are visible to the window. Sync internals
    // stay private regardless of this filter. session_prompts_applied is visible where the
    // transcript is; the filter is asked about the transcript in its place.
    std::function<bool(std::string_view)> expose_kind;
    // Optional dedicated text listener, scoped by the server to one conversation.
    std::string text_session;
    // Several windows on one store, each with a ServerSync of its own. A client_id is the window's own secret: who says it
    // is that window, and its commands are answered from its durable record. Asked once a link, before the first hello or
    // command of an id is taken, with this ServerSync's lock held: false refuses the link; true says no other ServerSync
    // speaks for the id from here on, and what the last one recorded is then read again from the store.
    std::function<bool(const std::string& client_id)> claim;
    // The name a command handler is given for a window beside its client_id and epoch, for what it writes where every
    // window reads (SyncCommand::public_name; prompt_outbox.h command_request_id). Unset: there is none.
    std::function<std::string(const std::string& client_id, std::uint64_t client_epoch)> public_name;
    // Files on their way from one link at once, by bytes, each with an allowance for its names. A window sends one file at
    // a time (at most kMaxUploadBytes), so this is met only by one that begins files and leaves them: its link is dropped.
    std::size_t max_arriving_bytes = 2u * kMaxUploadBytes;
};

class ServerSync {
public:
    // Single atomic command handler: runs inside the same A2 Store transaction as the durable dedup write.
    // Returning a non-OK store::Status rolls back every write the handler made. The cmd_seq is still
    // consumed, with a definite CommandAck{accepted=false, code=Failed} recorded durably in its own
    // transaction, so a resend gets the same Failed answer and the window's next seq is in order.
    // If that record cannot be written either, the seq is consumed in memory only: should the Failed
    // ack then be lost and the server restart, the window's resend runs the handler again. Its store
    // writes were rolled back, but anything the handler did outside the transaction (process state,
    // calls out) happens twice, so a handler must keep such effects idempotent or inside the tx.
    using CommandHandler = std::function<store::Status(const SyncCommand&, store::Transaction&, CommandResult&)>;

    // What a resolver says of a blob the window asked for and the server does not hold.
    struct BlobResolution {
        // True: the resolver has started the work and answers later with put_blob or refuse_blob.
        bool later = false;
        // With later false: why the blob is refused, a code the window words. Empty means "not-found".
        std::string refusal;
    };
    // Called on the tick that reads the request, under the server's lock: it must not call back into
    // this ServerSync. It answers at once (a refusal) or starts the work and answers later. While a
    // blob's answer is awaited, a repeated request for it waits for the same answer (the resolver is
    // not called again). Without a resolver an unknown blob is refused at once as "not-found".
    using BlobResolver = std::function<BlobResolution(const std::string& blob_id)>;

    // A file the window sent whole (an attachment), for the session it names. Nothing in it is trusted.
    struct Upload {
        std::uint64_t id = 0;      // the window's, unique on its link; a later window counts from 1 again
        std::uint64_t ticket = 0;  // the server's, never given twice in this process: what answers it
        std::string session;
        std::string name;
        store::Bytes bytes;
    };
    // What the receiver says of an upload: placed later (place_upload or refuse_upload), or refused now.
    struct UploadDecision {
        bool later = false;
        // With later false: why, a code the window words. Empty means "unsupported".
        std::string refusal;
    };
    // Called on the tick that reads an upload's last chunk, under the server's lock: it must not call back into
    // this ServerSync. Without a receiver every upload is refused as "unsupported".
    using UploadReceiver = std::function<UploadDecision(Upload upload)>;

    ServerSync(store::Store& store, ChannelTransport& transport, ServerOptions opts = {});
    ~ServerSync();
    ServerSync(const ServerSync&) = delete;
    ServerSync& operator=(const ServerSync&) = delete;

    void set_command_handler(CommandHandler handler);
    void set_blob_resolver(BlobResolver resolver);
    void set_upload_receiver(UploadReceiver receiver);
    [[nodiscard]] Status bind_connection(std::uint64_t conn_id, const std::string& client_id);
    void unbind_connection(std::uint64_t conn_id);
    void set_active_connection(std::uint64_t conn_id);
    [[nodiscard]] Status start();
    void stop();
    [[nodiscard]] Status tick();
    // The last tick left some of what the window sent unread, for its share was done: tick again without waiting.
    bool more_to_read() const { std::lock_guard<std::mutex> g(mu_); return more_; }

    // Holds the blob and sends it to the window (and answers a request awaiting it): a blob the server has, whose bytes
    // never change.
    [[nodiscard]] Status put_blob(const std::string& blob_id, store::ByteSpan data);
    // Answers a request with bytes the resolver read for it: sent, and not held, so the next request for the id is
    // the resolver's again (a file may have been rewritten since, and nothing piles up while the link lives).
    [[nodiscard]] Status answer_blob(const std::string& blob_id, store::ByteSpan data);
    // Answers a request awaiting a resolver with a refusal: the window learns the reason (a code).
    // Does nothing for a blob no request awaits (no answer is sent twice, or unasked).
    [[nodiscard]] Status refuse_blob(const std::string& blob_id, const std::string& reason);
    // Blob ids whose answer the resolver still owes; whether it owes one for this id; whether the server
    // holds this blob's bytes (the trace walk reads both).
    std::size_t blobs_awaited() const;
    bool blob_awaited(const std::string& blob_id) const;
    bool holds_blob(const std::string& blob_id) const;
    // Answers an upload the receiver took (later): placed at `path`, or refused with a code. Does nothing for an
    // upload no answer is owed (none is sent twice, unasked, or to a later link than the upload's). Named by the
    // upload's ticket, not its id: a later window's upload may have the same id.
    [[nodiscard]] Status place_upload(std::uint64_t ticket, const std::string& path);
    [[nodiscard]] Status refuse_upload(std::uint64_t ticket, const std::string& reason);
    // Uploads still arriving, and those whose answer the receiver owes (the trace walk reads both).
    std::size_t uploads_arriving() const;
    std::size_t uploads_awaited() const;
    bool upload_awaited(std::uint64_t upload_id) const;
    [[nodiscard]] Status save_handover(store::Bytes& out) const;
    [[nodiscard]] Status restore_handover(store::ByteSpan data);

    bool has_client(const std::string& client_id) const;
    // The windows with a live link, by their public names (ServerOptions::public_name), each with the version it told since
    // its hello ("": it told none). None: "none connected".
    struct ConnectedClient {
        std::string id, app_version;
    };
    std::vector<ConnectedClient> connected_clients() const;
    std::uint64_t client_stream_seq(const std::string& client_id) const;
    std::uint64_t client_last_cmd_seq(const std::string& client_id) const;
    std::size_t durable_dedup_records() const;
    // Acks kept in durable records whose every outcome was delivered: 0 always (the watermark trims them).
    std::size_t drained_dedup_acks() const;
    // Pruning attempts that leave durable records above the soft cap.
    // Times sync.cmd reading stopped because a client's held commands reached their bound.
    std::uint64_t cmd_read_stalls() const;
    // Commands held for this client_id while its epoch waits for its hello.
    std::size_t held_cmds(const std::string& client_id) const;
    // Bytes of acks kept for this client_id's session that its window has not reported.
    std::size_t held_ack_bytes(const std::string& client_id) const;
    // The acks themselves (the model's srvLastCmd - drained), and the links dropped at that bound.
    std::size_t held_acks(const std::string& client_id) const;
    std::uint64_t unreported_ack_drops() const;
    // Frames the link refused (its queue full) and the server kept to send on a later tick.
    std::uint64_t sends_deferred() const;
    // Bytes waiting in the outbox now; links dropped because it passed max_outbox_bytes.
    std::size_t outbox_bytes() const;
    std::uint64_t links_dropped() const;
    std::uint64_t executed_cmds() const;
    std::uint64_t deduped_cmds() const;
    std::uint64_t snapshots_sent() const;
    std::uint64_t deltas_sent() const;

private:
    using TranscriptCache = std::pair<std::string, store::Bytes>;
    struct ClientSession {
        std::shared_ptr<const TranscriptCache> last_transcript;
        std::string client_id;
        SyncVersion version;
        bool initialized = false;
        std::uint64_t stream_seq = 0;
        std::uint64_t scanned_seq = 0;
        std::uint64_t client_epoch = 0;
        std::uint64_t last_cmd_seq = 0;
        std::deque<CommandResult> recent_acks;
        std::deque<CommandResult> spillover_acks;
        std::uint64_t touch = 0;    // logical clock of the last durable write, for the LRU cap
        std::uint64_t drained = 0;  // highest watermark this epoch's window reported (durable)
        TranscriptView view = TranscriptView::Full;
        bool tails = false;         // its hello asked for each transcript's newest entries, older ones on request
        bool hello_seen = false;    // this link has had a hello for this epoch
        std::string app_version;    // what the window told since its last hello (WindowVersion)
        std::deque<store::Bytes> parked;  // commands ahead of last_cmd_seq + 1 before the hello
        std::size_t parked_bytes = 0;
    };

    struct FrameBuf {
        std::vector<std::uint8_t> buf;
    };

    void observe(SyncStep step, std::uint64_t seq, std::uint64_t cmd_seq, std::size_t count);
    Status pump_channel(const std::string& ch);
    Status handle_hello(store::ByteSpan body);
    Status handle_window_version(store::ByteSpan body);
    Status replay_parked_unlocked(ClientSession& client);
    Status send_frame_unlocked(const std::string& ch, store::Bytes frame);
    Status flush_outbox_unlocked();
    bool outbox_holds_unlocked(const std::string& ch) const;
    Status drop_link_unlocked(std::size_t would_hold);
    // Drops the link for one named cause: "outbox-full" (max_outbox_bytes) or "unreported-acks"
    // (max_unreported_ack_bytes). The reason the transport and the log get starts with the cause.
    Status drop_link_why_unlocked(const char* cause, const std::string& detail);
    bool ack_bound_passed(const ClientSession& client) const;
    Status drop_for_unreported_acks_unlocked(const ClientSession& client);
    Status handle_command(store::ByteSpan body, bool* stalled = nullptr);
    Status handle_resync(store::ByteSpan body);
    Status handle_watermark(store::ByteSpan body);
    void apply_watermark_unlocked(ClientSession& client, std::uint64_t watermark);
    Status handle_blob_request(store::ByteSpan body, const SyncVersion& asker);
    bool visible_kind(std::string_view kind) const;
    bool project_head(const ClientSession& client, store::Bytes& value) const;
    Status send_snapshot(ClientSession& client);
    Status handle_history_request(store::ByteSpan body);
    static void leave_out_older_entries(std::map<store::RecordKey, store::Record>& assembled,
                                        std::map<std::uint64_t, std::uint64_t>& first);
    Status send_delta_range(ClientSession& client, std::uint64_t after_seq);
    Status send_blob_payload(const std::string& blob_id, const store::Bytes& data);
    Status send_blob_refusal_unlocked(const std::string& blob_id, const std::string& reason, bool reads_refusal);
    Status handle_upload_chunk(store::ByteSpan body);
    Status send_upload_answer_unlocked(std::uint64_t upload_id, std::uint8_t state, std::uint64_t received,
                                       const std::string& text);
    void emit_sync_error(Code code, const std::string& msg);
    std::uint64_t current_link_unlocked() const;
    void clear_link_buffers_unlocked();
    Status check_and_bind_connection_unlocked(const std::string& client_id);
    void load_durable_dedup_unlocked();
    bool is_dedup_corrupt_unlocked(const std::string& client_id, std::uint64_t epoch) const;
    bool hydrate_from_durable_unlocked(ClientSession& client, const std::string& client_id, std::uint64_t epoch);
    bool enter_epoch_unlocked(ClientSession& client, const std::string& client_id, std::uint64_t epoch,
                              std::optional<std::uint64_t> acked_claim);
    store::Status write_dedup_unlocked(store::Transaction& tx, ClientSession& cs,
                                       std::vector<std::pair<std::string, std::uint64_t>>& dropped);
    void commit_dedup_unlocked(const ClientSession& cs,
                               const std::vector<std::pair<std::string, std::uint64_t>>& dropped);
    store::Bytes encode_dedup_record(const ClientSession& client) const;
    bool decode_dedup_record(store::ByteSpan data, ClientSession& out) const;

    store::Store& store_;
    ChannelTransport& transport_;
    ServerOptions opts_;
    CommandHandler cmd_handler_;
    mutable std::mutex mu_;
    bool started_ = false;
    store::WatcherId watcher_id_ = 0;
    mutable std::mutex kinds_mu_;
    std::set<std::string> known_kinds_;
    std::map<std::string, ClientSession> clients_;
    std::map<std::pair<std::string, std::uint64_t>, ClientSession> durable_dedup_;
    std::set<std::pair<std::string, std::uint64_t>> corrupt_dedup_;
    bool corrupt_dedup_unparseable_ = false;
    std::uint64_t touch_clock_ = 0;
    std::uint64_t cmd_read_stalls_ = 0;
    // A Command frame body the server could not hold (its client's bound is reached): sync.cmd is
    // not read past it until it is judged (handle_command), after that client's hello.
    std::optional<store::Bytes> stalled_cmd_;
    // Frames the link refused, per channel, sent in order before anything newer on that channel
    // (send_frame_unlocked). While a channel's are waiting, no command is read (acks would pile
    // up) and no catch-up batch is made for sync.state (tick).
    std::map<std::string, std::deque<store::Bytes>> outbox_;
    std::uint64_t sends_deferred_ = 0;
    std::size_t outbox_bytes_ = 0;
    std::uint64_t links_dropped_ = 0;
    std::uint64_t unreported_ack_drops_ = 0;
    std::uint64_t active_conn_id_ = 0;  // unset: inherit a live handover, otherwise default to 1
    std::uint64_t buffered_conn_id_ = 0;
    std::string stream_client_;
    std::map<std::uint64_t, std::string> conn_to_client_;
    std::map<std::string, std::uint64_t> live_client_to_conn_;
    std::map<std::string, store::Bytes> blobs_;
    BlobResolver blob_resolver_;
    // Blob ids the resolver owes an answer (answer_blob or refuse_blob). Not part of a handover: a
    // window asks again on its new link.
    // Each with whether its asker reads BlobRefused (its request frame's wire version).
    std::map<std::string, bool> blobs_awaited_;
    // Uploads on this link: those still arriving, by id, and those the receiver owes an answer. Neither is part
    // of a handover, and a new link forgets both: the window's uploads on the old link have failed there.
    struct UploadArriving {
        std::string session;
        std::string name;
        std::uint64_t total = 0;
        store::Bytes bytes;
    };
    UploadReceiver upload_receiver_;
    std::map<std::uint64_t, UploadArriving> uploads_arriving_;
    std::map<std::uint64_t, std::uint64_t> uploads_awaited_;  // id -> ticket
    // The id of the upload whose answer this ticket owes, no longer owed; 0 for none.
    std::uint64_t take_awaited_upload_unlocked(std::uint64_t ticket);
    std::map<std::string, FrameBuf> rx_frames_;
    std::uint64_t executed_cmds_ = 0;
    std::uint64_t deduped_cmds_ = 0;
    std::uint64_t snapshots_sent_ = 0;
    std::uint64_t deltas_sent_ = 0;
    std::uint64_t bytes_sent_ = 0;
    bool more_ = false, snapshot_this_tick_ = false;   // more_to_read; one a tick
    std::int64_t tick_began_ = 0;
    // `done` of a kind of work are done in this tick, and it has had its share.
    bool share_over_unlocked(int done) const {
        return done > 0 && opts_.now_ms && opts_.now_ms() - tick_began_ >= kMsPerTick;
    }
};

struct WindowOptions {
    std::string client_id;          // empty = a unique id for this WindowSync ("window-<epoch hex>")
    std::uint64_t client_epoch = 0; // 0 = auto-generate unique incarnation epoch per WindowSync
    SyncVersion version{kWireMajor, kWireMinor, kWindowMinServerMajor};
    std::string app_version{};      // its build's, told after each hello to a server that takes it; empty: not told
    SyncObserver* observer = nullptr;
    TranscriptView view = TranscriptView::Full;
    // Takes the newest entries of each transcript, and the older ones when want_history asks (wire minor 3).
    bool history_on_request = false;
    bool durable_commands = false; // The window advances both limits after checkpoint persistence.
};

struct CommandCheckpointRange {
    std::uint64_t last_sequence = 0;
    std::uint64_t acked_through = 0;
};

class WindowSync {
public:
    WindowSync(ChannelTransport& transport, WindowOptions opts = {});
    WindowSync(const WindowSync&) = delete;
    WindowSync& operator=(const WindowSync&) = delete;

    void set_transcript_view(TranscriptView view);
    [[nodiscard]] Status send_hello(bool force_resync = false);
    [[nodiscard]] Status send_command(const std::string& name, store::ByteSpan payload, std::uint64_t* out_cmd_seq = nullptr);
    [[nodiscard]] Status request_blob(const std::string& blob_id);
    // The person looks at this session (v1 LinkPort::requestHistory): its older entries are asked for, a page at a
    // time, newest first, until it is whole, on this link and the next.
    void want_history(std::uint64_t session_id);
    // The first entry position this window holds of a session's transcript: 1 when it holds it whole. The entries
    // before it are the server's still, and are never in get, list or a watch.
    std::uint64_t history_first(std::uint64_t session_id) const;
    [[nodiscard]] Status tick();
    void on_link_reconnected();
    // After a VersionMismatch: whether it is this window that is too old for its server.
    bool too_old() const { std::lock_guard<std::mutex> g(mu_); return too_old_; }
    // How often the link has brought anything, and a question that brings something from any server that runs:
    // what LinkHeard goes by (link_heard.h). The question is a blob no server has, whose refusal is the answer, so
    // it needs no new message; a server of wire 2.0 refuses with a SyncError that names it, which is an answer as well.
    std::uint64_t arrivals() const;
    void ask_heard();

    std::uint64_t applied_seq() const;
    std::uint64_t client_epoch() const;
    std::string client_id() const;
    // Highest seq whose outcome this window has (every seq at or below it is done and never resent).
    std::uint64_t acked_command_watermark() const;
    bool ready() const;
    // Tells what happens now from what happened while the window was away: odd while the window catches up with the
    // server (a link new or back, a snapshot due), even once it has. A change of state heard between two looks is news
    // only if both looks read the same even number.
    std::uint64_t catch_up_mark() const;
    Status last_error() const;
    std::optional<store::Record> get(const std::string& kind, const std::string& key) const;
    // Zero-allocation read view over a replicated record's raw value bytes.
    bool read_record_span(std::string_view kind, std::string_view key,
                          bool (*fn)(store::ByteSpan, void*), void* ctx) const;
    // One more each time something arrives that applied_seq does not count: a blob or its refusal, a page of a transcript's
    // older entries, or a snapshot. What draws any of them looks again when it changes.
    std::uint64_t uncounted_arrivals() const;
    // Of a session's transcript entries that came, changed or went after `mark` (a count this gives back in it), the lowest
    // number; 0 for none. What a page of older entries brings is no change.
    std::uint64_t lowest_entry_changed(std::uint64_t session_id, std::uint64_t& mark) const;
    // A replicated record's version, without its bytes; 0 for none.
    std::uint64_t record_version(std::string_view kind, std::string_view key) const;
    std::vector<store::Record> list(const std::string& kind, const std::string& key_prefix = {}) const;
    std::map<std::string, store::SchemaVersion> kinds() const;
    std::optional<store::Bytes> get_blob(const std::string& blob_id) const;
    // The same, given away: the window holds it no more, nor a refusal it had for it.
    std::optional<store::Bytes> take_blob(const std::string& blob_id);
    // The server's reason (a code) for not sending a blob this window asked for; cleared when the
    // window asks for it again or its bytes arrive. "link-lost" is the window's own: the link went before the answer.
    std::optional<std::string> blob_refusal(const std::string& blob_id) const;

    // Sends `bytes` to the server as the file `name` for `session` (an attachment), in chunks, one at a time,
    // each when the server has answered the last. The answer comes in upload_answer(id). A server older than
    // wire minor 2 cannot take it: the answer is then refused "server-too-old" at once, as is "too-large" past
    // kMaxUploadBytes. A link that ends before the answer ends it as refused "link-lost".
    [[nodiscard]] Status send_upload(const std::string& session, const std::string& name, store::Bytes bytes,
                                     std::uint64_t* out_upload_id);
    struct UploadAnswer {
        bool placed = false;
        std::string text;   // placed: the path the server gives; else the reason, a code
    };
    std::optional<UploadAnswer> upload_answer(std::uint64_t upload_id) const;
    std::optional<UploadAnswer> take_upload_answer(std::uint64_t upload_id);
    // Uploads not yet answered, and the bytes of an upload the server has taken so far (the trace walk reads both).
    std::size_t uploads_unanswered() const;
    std::uint64_t upload_acked_bytes(std::uint64_t upload_id) const;

    store::WatcherId watch(store::WatchFilter filter, store::WatchCallback cb);
    void unwatch(store::WatcherId id);

    std::optional<CommandResult> take_command_result(std::uint64_t cmd_seq);
    std::vector<CommandResult> take_command_results();
    std::size_t pending_command_count() const;
    CommandCheckpointRange command_checkpoint_range() const;
    void allow_checkpointed_commands(CommandCheckpointRange range);
    // The record of the window's commands cannot be written (WindowOptions::durable_commands): they go without it, under
    // a lineage (client_epoch) that no record has, so that a later start from an old one neither takes a command's
    // number a second time nor runs one twice. False, and to be asked again, while a command is unanswered that the
    // server may have run under the present lineage, or that the record has, whose next reader would send it; those go
    // meanwhile. models/AppUnsentFile.tla.
    [[nodiscard]] bool leave_checkpoint();
    // The record can be written again: from now on a command waits for it as before. It has none of this lineage yet, so
    // allow_checkpointed_commands follows with the first that is written.
    void rejoin_checkpoint();

    // A shell that already saves rendered state can keep just the command lineage.
    [[nodiscard]] Status save_handover(store::Bytes& out, bool include_replica = true) const;
    [[nodiscard]] Status restore_handover(store::ByteSpan data, bool force_snapshot = false);

    std::uint64_t out_of_order_refusals() const;
    std::uint64_t snapshots_applied() const;
    std::uint64_t deltas_applied() const;

private:
    struct PendingCmd {
        std::uint64_t cmd_seq = 0;
        std::string name;
        store::Bytes payload;
        bool sent = false;
        bool ever_sent = false;   // on this link or one before it, or by the window this one goes on from
    };

    struct Watcher {
        store::WatcherId id = 0;
        store::WatchFilter filter;
        store::WatchCallback cb;
    };

    struct StagingSnapshot {
        bool active = false;
        std::uint64_t snapshot_seq = 0;
        std::uint32_t expected_chunks = 0;
        std::uint32_t got_chunks = 0;
        std::map<store::RecordKey, store::Record> records;
        std::map<std::string, store::SchemaVersion> kinds;
        std::map<std::uint64_t, std::uint64_t> history_first;
    };

    struct StagingBlob {
        bool active = false;
        std::uint64_t total_size = 0;
        std::uint32_t crc = 0;
        store::Bytes bytes;
    };

    void observe(SyncStep step, std::uint64_t seq, std::uint64_t cmd_seq, std::size_t count);
    Status send_hello_unlocked(bool force_resync);
    std::uint64_t acked_cmd_watermark_unlocked() const;
    Status send_watermark_unlocked();
    void send_app_version_unlocked();
    Status send_resync_unlocked();
    Status flush_pending_commands();
    Status pump_channel(const std::string& ch);
    Status handle_server_hello(store::ByteSpan body);
    Status handle_snapshot_begin(store::ByteSpan body);
    Status handle_snapshot_chunk(store::ByteSpan body);
    Status handle_snapshot_end(store::ByteSpan body);
    Status handle_delta_batch(store::ByteSpan body);
    Status handle_history_floors(store::ByteSpan body);
    Status handle_history_page(store::ByteSpan body);
    void ask_history_unlocked();
    bool below_history_unlocked(std::string_view kind, std::string_view key) const;
    void note_transcript_length_unlocked(std::string_view key, const std::uint8_t* value, std::size_t size);
    Status handle_command_ack(store::ByteSpan body);
    Status handle_blob_chunk(store::ByteSpan body);
    Status handle_blob_refused(store::ByteSpan body);
    Status handle_upload_answer(store::ByteSpan body);
    Status flush_uploads_unlocked();
    Status handle_sync_error(store::ByteSpan body);
    struct PendingWatch { std::uint64_t tx_seq = 0; std::vector<store::WatchEvent> events; };
    std::vector<PendingWatch> queued_watches_;

    ChannelTransport& transport_;
    WindowOptions opts_;
    mutable std::mutex mu_;
    bool needs_hello_ = true;
    bool force_snapshot_on_hello_ = false;
    bool version_told_ = false;  // since the last hello
    bool ready_ = false;
    std::uint64_t catch_up_mark_ = 1;
    std::optional<std::uint64_t> catch_up_to_;  // the server's seq as its hello gave it; none before that hello
    void catching_up_unlocked() {
        catch_up_mark_ |= 1u;
        catch_up_to_.reset();
    }
    void caught_up_unlocked() {
        if ((catch_up_mark_ & 1u) != 0 && catch_up_to_ && applied_seq_ >= *catch_up_to_) ++catch_up_mark_;
    }
    Status last_error_;
    std::uint64_t applied_seq_ = 0;
    std::uint64_t client_epoch_ = 0;
    std::uint64_t next_cmd_seq_ = 0;
    std::uint64_t reported_watermark_ = 0;
    CommandCheckpointRange checkpointed_commands_;
    bool leaving_checkpoint_ = false;   // leave_checkpoint waits for the answers of what was sent
    std::uint64_t arrivals_ = 0;
    bool heard_ask_due_ = false;  // asked and not sent yet: the link refused it
    void send_heard_ask_unlocked();
    std::uint16_t server_major_ = 0;  // the server's wire major, from its frames on this link (0 = none yet)
    std::uint16_t server_minor_ = 0;  // its wire minor, with that major
    bool refused_ = false;            // the server is incompatible: nothing is sent until a new link
    bool too_old_ = false;     // with refused_
    // A new link with commands pending from before it: only the lowest goes out until an ack comes
    // (flush_pending_commands).
    bool resend_probe_ = false;
    bool resync_due_ = false;         // a ResyncRequest the link refused, sent again on the next tick
    std::uint64_t next_watcher_id_ = 1;
    std::map<store::RecordKey, store::Record> records_;
    std::map<std::string, store::SchemaVersion> kinds_;
    std::deque<PendingCmd> pending_cmds_;
    std::vector<CommandResult> completed_cmds_;
    std::map<std::string, store::Bytes> blobs_;
    std::map<std::string, StagingBlob> staging_blobs_;
    std::set<std::string> blob_asks_;   // asked for on this link, and not answered yet
    std::map<std::string, std::string> blob_refusals_;
    std::uint64_t uncounted_arrivals_ = 0;
    // For lowest_entry_changed: of the changes that came since, those that no later one is below, oldest first. An older
    // one than are kept is told as entry 1: look at them all.
    struct EntryChanges {
        std::uint64_t forgotten = 0;
        std::deque<std::pair<std::uint64_t, std::uint64_t>> lowest;     // the change's count, the entry
    };
    static constexpr std::size_t kEntryChangesKept = 256;
    std::uint64_t entry_change_ = 0;
    std::map<std::uint64_t, EntryChanges> entry_changes_;
    void note_entry_changed_unlocked(std::string_view key);
    struct UploadOut {
        std::uint64_t id = 0;
        std::string session;
        std::string name;
        store::Bytes bytes;
        std::uint64_t acked = 0;   // bytes the server has answered for
        bool in_flight = false;    // a chunk sent, its answer not yet in
    };
    std::uint64_t next_upload_id_ = 0;
    std::deque<UploadOut> uploads_out_;
    std::map<std::uint64_t, UploadAnswer> upload_answers_;
    StagingSnapshot staging_;
    std::map<std::uint64_t, std::uint64_t> history_first_;  // sessions whose older entries are not here, by position
    std::set<std::uint64_t> history_wanted_;                // sessions the person looks at
    std::map<std::uint64_t, std::uint64_t> history_asked_;  // asks on this link not yet answered: session, before
    std::vector<Watcher> watchers_;
    std::map<std::string, std::vector<std::uint8_t>> rx_frames_;
    store::Bytes rx_body_scratch_;
    mutable store::RecordKey lookup_scratch_;
    void init_scratch_unlocked();
    std::uint64_t out_of_order_refusals_ = 0;
    std::uint64_t snapshots_applied_ = 0;
    std::uint64_t deltas_applied_ = 0;
};

}  // namespace nexus::app::sync

#include "session_cursor.h"
#include "prompt_outbox.h"
