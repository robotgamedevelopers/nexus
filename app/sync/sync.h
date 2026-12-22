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
inline constexpr std::uint16_t kWireMajor = 2;
inline constexpr std::uint16_t kWireMinor = 0;
inline constexpr std::uint16_t kMinReaderMajor = 1;        // a server reads windows of wire 1 and up
inline constexpr std::uint16_t kWindowMinServerMajor = 2;  // a window needs a server of wire 2 and up
// Server-handover layout mark, written as SyncVersion::min_reader_major only while a lazy
// snapshot cursor is saved. An older server refuses that blob in compatible() (VersionMismatch)
// instead of reading a tail it does not know and failing "corrupt server handover". Not a
// wire-major bump: frames and windows stay on kWireMajor.
inline constexpr std::uint16_t kServerHandoverCursorReader = 3;
inline constexpr std::size_t kMaxFrameBytes = 32u * 1024u * 1024u;
inline constexpr std::size_t kDefaultChunkBytes = 32u * 1024u;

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
    std::size_t max_cmd_history_per_client = 64;
    std::size_t max_spillover_acks_per_client = 4096;
    // Durable dedup records kept, one per (client_id, client_epoch). A record is erased only once
    // it is drained: its window reported (by hello or CommandWatermark) a watermark at or above the
    // record's last seq, so every outcome in it was delivered and none can be asked for again.
    // A new epoch of a client_id erases that client_id's drained older records. Past the cap, the
    // drained record least recently written goes; undrained records are never dropped, and when
    // only undrained ones are left over the cap, dedup_cap_overflows() counts it. 0 = no cap.
    std::size_t max_durable_dedup_records = 256;
    // Commands held per client while their epoch waits for its hello (see handle_command), by
    // count and by bytes (one command is always held, whatever its size). Past either bound the
    // server stops reading sync.cmd until the hello is in: nothing is dropped or answered early.
    std::size_t max_parked_cmds_per_client = 1024;
    std::size_t max_parked_bytes_per_client = 8u * 1024u * 1024u;
    // Bytes the server may hold for the window in its outbox (frames the link refused), all
    // channels together. It reads no hello or resync request while sync.state frames wait or a
    // snapshot cursor is open, so a slow window holds at most one snapshot (plus acks and blob
    // chunks). Snapshot frames are made from a key cursor as the outbox drains, and only up to
    // this cap minus a reserve of a few chunks, so an ack, a blob chunk, or a SyncError still
    // fits. A snapshot larger than the cap is streamed, not dropped. Any other frame that would
    // pass the cap drops the link (ChannelTransport::drop_link). 0 = no cap.
    std::size_t max_outbox_bytes = 256u * 1024u * 1024u;
    // How many tick() calls may pass with a snapshot open or bytes still held and not one byte
    // accepted by the transport, before the link is dropped. There is no injected clock; the
    // bound is this many ticks. The drop reason names the stall. 0 disables the bound.
    std::uint32_t snapshot_stall_ticks = 32;
    SyncObserver* observer = nullptr;
    // If supplied, only these Store kinds are visible to the window. Sync internals
    // stay private regardless of this filter.
    std::function<bool(std::string_view)> expose_kind;
    // Optional dedicated text listener, scoped by the server to one conversation.
    std::string text_session;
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

    ServerSync(store::Store& store, ChannelTransport& transport, ServerOptions opts = {});
    ~ServerSync();
    ServerSync(const ServerSync&) = delete;
    ServerSync& operator=(const ServerSync&) = delete;

    void set_command_handler(CommandHandler handler);
    [[nodiscard]] Status bind_connection(std::uint64_t conn_id, const std::string& client_id);
    void unbind_connection(std::uint64_t conn_id);
    void set_active_connection(std::uint64_t conn_id);
    [[nodiscard]] Status start();
    void stop();
    [[nodiscard]] Status tick();

    [[nodiscard]] Status put_blob(const std::string& blob_id, store::ByteSpan data);
    [[nodiscard]] Status save_handover(store::Bytes& out) const;
    [[nodiscard]] Status restore_handover(store::ByteSpan data);

    bool has_client(const std::string& client_id) const;
    std::uint64_t client_stream_seq(const std::string& client_id) const;
    std::uint64_t client_last_cmd_seq(const std::string& client_id) const;
    std::size_t durable_dedup_records() const;
    // Pruning attempts that leave durable records above the soft cap.
    std::uint64_t dedup_cap_overflows() const;
    // Times sync.cmd reading stopped because a client's held commands reached their bound.
    std::uint64_t cmd_read_stalls() const;
    // Frames the link refused (its queue full) and the server kept to send on a later tick.
    std::uint64_t sends_deferred() const;
    // Bytes waiting in the outbox now; links dropped because it passed max_outbox_bytes.
    std::size_t outbox_bytes() const;
    // Frames waiting in the outbox now, all channels.
    std::size_t outbox_frames() const;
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
        bool hello_seen = false;    // this link has had a hello for this epoch
        std::deque<store::Bytes> parked;  // commands ahead of last_cmd_seq + 1 before the hello
        std::size_t parked_bytes = 0;
    };

    struct FrameBuf {
        std::vector<std::uint8_t> buf;
    };

    void observe(SyncStep step, std::uint64_t seq, std::uint64_t cmd_seq, std::size_t count);
    Status pump_channel(const std::string& ch);
    Status handle_hello(store::ByteSpan body);
    Status replay_parked_unlocked(ClientSession& client);
    Status send_frame_unlocked(const std::string& ch, store::Bytes frame);
    // pause_if_full: a snapshot frame. Admitted only up to max_outbox_bytes minus a reserve
    // of a few chunks. Past that it is left unsent and Busy is returned, instead of dropping
    // the link. The caller keeps the frame. A non-snapshot frame still drops the link past the cap.
    Status send_frame_ref_unlocked(const std::string& ch, store::Bytes& frame, bool pause_if_full);
    Status admit_snapshot_unlocked();
    void finish_snapshot_unlocked();
    void flush_outbox_unlocked();
    bool outbox_holds_unlocked(const std::string& ch) const;
    Status drop_link_unlocked(std::size_t would_hold);
    Status drop_link_why_unlocked(const std::string& why);
    std::size_t snapshot_reserve_unlocked() const;
    std::size_t snapshot_admit_limit_unlocked() const;
    void restart_snapshot_unlocked();
    // Builds at most one snapshot frame into snap_stage_ from snapshot_. Restart means the
    // pinned seq can no longer be read from history; the caller opens a fresh cursor.
    struct SnapshotCursor;
    enum class SnapBuild : std::uint8_t { Staged, Restart, Failed, Progress };
    SnapBuild build_snap_stage_unlocked(Status& err);
    enum class SnapPull : std::uint8_t { Got, End, Restart, Bad, Yield };
    SnapPull pull_snap_unlocked(SnapshotCursor& c, store::Record& out, Status& err);
    Status stage_snapshot_unlocked();
    Status note_stall_unlocked();
    Status handle_command(store::ByteSpan body, bool* stalled = nullptr);
    Status handle_resync(store::ByteSpan body);
    Status handle_watermark(store::ByteSpan body);
    void apply_watermark_unlocked(ClientSession& client, std::uint64_t watermark);
    Status handle_blob_request(store::ByteSpan body);
    bool visible_kind(std::string_view kind) const;
    Status send_snapshot(ClientSession& client);
    Status send_delta_range(ClientSession& client, std::uint64_t after_seq);
    Status send_blob_payload(const std::string& blob_id, const store::Bytes& data);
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
    std::uint64_t dedup_cap_overflows_ = 0;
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
    // Lazy snapshot. Frames are encoded as the outbox drains, from this cursor plus snap_seq.
    // Nothing here retains the whole state: one staged frame, the key cursor, and erases since
    // snap_seq. Values changed since snap_seq come from store history; if that history is gone,
    // the cursor restarts at the new head.
    struct SnapshotCursor {
        bool open = false;
        std::string client_id;
        std::uint64_t snap_seq = 0;
        enum class Phase : std::uint8_t { Begin = 0, Chunks = 1, End = 2 };
        Phase phase = Phase::Begin;
        bool before_first = true;
        std::string kind;
        std::string key;
        std::uint32_t chunk_idx = 0;
        std::uint32_t total_recs = 0;
        std::uint64_t hist_from = 0;
        std::set<std::pair<std::string, std::string>> pending_erases;
    };
    struct SnapStage {
        store::Bytes frame;
        SnapshotCursor after;
        bool finishes = false;
    };
    SnapshotCursor snapshot_;
    std::optional<SnapStage> snap_stage_;
    std::uint32_t stall_ticks_ = 0;
    bool snap_progress_ = false;
    std::uint64_t links_dropped_ = 0;
    std::uint64_t active_conn_id_ = 0;  // unset: inherit a live handover, otherwise default to 1
    std::uint64_t buffered_conn_id_ = 0;
    std::string stream_client_;
    std::map<std::uint64_t, std::string> conn_to_client_;
    std::map<std::string, std::uint64_t> live_client_to_conn_;
    std::map<std::string, store::Bytes> blobs_;
    std::map<std::string, FrameBuf> rx_frames_;
    std::uint64_t executed_cmds_ = 0;
    std::uint64_t deduped_cmds_ = 0;
    std::uint64_t snapshots_sent_ = 0;
    std::uint64_t deltas_sent_ = 0;
};

struct WindowOptions {
    std::string client_id;          // empty = a unique id for this WindowSync ("window-<epoch hex>")
    std::uint64_t client_epoch = 0; // 0 = auto-generate unique incarnation epoch per WindowSync
    SyncVersion version{kWireMajor, kWireMinor, kWindowMinServerMajor};
    SyncObserver* observer = nullptr;
    TranscriptView view = TranscriptView::Full;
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
    [[nodiscard]] Status tick();
    void on_link_reconnected();

    std::uint64_t applied_seq() const;
    std::uint64_t client_epoch() const;
    std::string client_id() const;
    // Highest seq whose outcome this window has (every seq at or below it is done and never resent).
    std::uint64_t acked_command_watermark() const;
    bool ready() const;
    Status last_error() const;
    std::optional<store::Record> get(const std::string& kind, const std::string& key) const;
    // Zero-allocation read view over a replicated record's raw value bytes.
    bool read_record_span(std::string_view kind, std::string_view key,
                          bool (*fn)(store::ByteSpan, void*), void* ctx) const;
    std::vector<store::Record> list(const std::string& kind, const std::string& key_prefix = {}) const;
    std::map<std::string, store::SchemaVersion> kinds() const;
    std::optional<store::Bytes> get_blob(const std::string& blob_id) const;

    store::WatcherId watch(store::WatchFilter filter, store::WatchCallback cb);
    void unwatch(store::WatcherId id);

    std::optional<CommandResult> take_command_result(std::uint64_t cmd_seq);
    std::vector<CommandResult> take_command_results();
    std::size_t pending_command_count() const;
    CommandCheckpointRange command_checkpoint_range() const;
    void allow_checkpointed_commands(CommandCheckpointRange range);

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
    Status send_resync_unlocked();
    Status flush_pending_commands();
    Status pump_channel(const std::string& ch);
    Status handle_server_hello(store::ByteSpan body);
    Status handle_snapshot_begin(store::ByteSpan body);
    Status handle_snapshot_chunk(store::ByteSpan body);
    Status handle_snapshot_end(store::ByteSpan body);
    Status handle_delta_batch(store::ByteSpan body);
    Status handle_command_ack(store::ByteSpan body);
    Status handle_blob_chunk(store::ByteSpan body);
    Status handle_sync_error(store::ByteSpan body);
    struct PendingWatch { std::uint64_t tx_seq = 0; std::vector<store::WatchEvent> events; };
    std::vector<PendingWatch> queued_watches_;

    ChannelTransport& transport_;
    WindowOptions opts_;
    mutable std::mutex mu_;
    bool needs_hello_ = true;
    bool force_snapshot_on_hello_ = false;
    bool ready_ = false;
    Status last_error_;
    std::uint64_t applied_seq_ = 0;
    std::uint64_t client_epoch_ = 0;
    std::uint64_t next_cmd_seq_ = 0;
    std::uint64_t reported_watermark_ = 0;
    CommandCheckpointRange checkpointed_commands_;
    std::uint16_t server_major_ = 0;  // the server's wire major, from its frames on this link (0 = none yet)
    bool refused_ = false;            // the server is incompatible: nothing is sent until a new link
    bool resync_due_ = false;         // a ResyncRequest the link refused, sent again on the next tick
    std::uint64_t next_watcher_id_ = 1;
    std::map<store::RecordKey, store::Record> records_;
    std::map<std::string, store::SchemaVersion> kinds_;
    std::deque<PendingCmd> pending_cmds_;
    std::vector<CommandResult> completed_cmds_;
    std::map<std::string, store::Bytes> blobs_;
    std::map<std::string, StagingBlob> staging_blobs_;
    StagingSnapshot staging_;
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
