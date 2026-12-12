// nexus core, layer 4: the connection (docs/design/nexus-2.md, "The connection").
// Ssh bootstraps the session, then SSP over UDP with authenticated roaming, RTT-paced retransmissions,
// fragmentation, AEAD framing (matching nexus::core::crypto::OcbSession), and reliable multiplexed named channels
// carries nexus across network roams and Tailscale restarts without redialling ssh or reloading the window.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "crypto/crypto.h"
#include "platform/platform.h"

namespace nexus::core::link {

inline constexpr std::uint32_t kProtocolVersion = 1;
inline constexpr std::size_t kAes256KeyBytes = nexus::core::crypto::kAes256KeySize;
inline constexpr const char* kPqKexAlgorithms = "mlkem768x25519-sha256,sntrup761x25519-sha512,sntrup761x25519-sha512@openssh.com";
inline constexpr const char* kPqSshCiphers = "aes256-gcm@openssh.com,chacha20-poly1305@openssh.com,aes256-ctr";
inline constexpr std::size_t kWireNonceBytes = 8, kWireTagBytes = 16, kTimingBytes = 4, kFragmentHeaderBytes = 10;
inline constexpr std::size_t kDefaultMaxFragmentPayload = 1100, kMaxInstructionBytes = 1024 * 1024, kMaxFragmentsPerMessage = 2048;

enum class Code { ok, invalid, not_found, busy, timeout, closed, protocol, auth_failed, replay, nonce_exhausted, os };

struct [[nodiscard]] Status { Code code = Code::ok; int os_error = 0; std::string what; bool ok() const noexcept { return code == Code::ok; } };

const char* code_name(Code code) noexcept;
void secure_zero(void* data, std::size_t size) noexcept;

class Clock {
public: virtual ~Clock() = default;
    virtual std::int64_t now_ms() = 0;
};
Clock& system_clock();

struct Endpoint {
    std::string host;
    std::uint16_t port = 0;
    bool valid() const noexcept { return !host.empty() && port != 0; }
    bool operator==(const Endpoint& o) const noexcept { return port == o.port && host == o.host; }
    bool operator!=(const Endpoint& o) const noexcept { return !(*this == o); }
    std::string text() const;
};

class PacketCipher {
public: virtual ~PacketCipher() = default;
    virtual std::size_t key_size() const = 0;
    virtual Status seal(std::uint64_t direction_seq, const std::uint8_t* plaintext, std::size_t plaintext_len,
                        std::vector<std::uint8_t>& out_packet) = 0;
    virtual Status open(const std::uint8_t* packet, std::size_t packet_len, std::uint64_t& out_direction_seq,
                        std::vector<std::uint8_t>& out_plaintext) = 0;
};

class Aes256OcbCipher final : public PacketCipher {
public: static Status create(const std::vector<std::uint8_t>& key, Aes256OcbCipher& out);
    std::size_t key_size() const override { return kAes256KeyBytes; }
    Status seal(std::uint64_t direction_seq, const std::uint8_t* pt, std::size_t pt_len, std::vector<std::uint8_t>& out) override;
    Status open(const std::uint8_t* pkt, std::size_t len, std::uint64_t& dseq, std::vector<std::uint8_t>& out) override;
private: nexus::core::crypto::OcbSession session_;
};

class DatagramTransport {
public: virtual ~DatagramTransport() = default;
    virtual Status send(const Endpoint& to, const std::uint8_t* data, std::size_t size) = 0;
    virtual Status receive(Endpoint& from, std::vector<std::uint8_t>& out_packet, bool& got) = 0;
    virtual bool can_send_to(const Endpoint& to) const { return to.valid(); }
};

class UdpSocket final : public DatagramTransport {
public: UdpSocket() = default;
    UdpSocket(UdpSocket&& other) noexcept;
    UdpSocket& operator=(UdpSocket&& other) noexcept;
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;
    ~UdpSocket() override { close(); }

    Status open_client(bool ipv6 = false);
    Status open_bound(const std::string& bind_host, std::uint16_t port);
    void close() noexcept;
    bool valid() const noexcept { return fd_ != -1; }
    std::uint16_t local_port() const noexcept { return port_; }
    Status send(const Endpoint& to, const std::uint8_t* data, std::size_t size) override;
    Status receive(Endpoint& from, std::vector<std::uint8_t>& out_packet, bool& got) override;
    bool can_send_to(const Endpoint& to) const override;
private: std::intptr_t fd_ = -1;
    bool ipv6_ = false;
    std::uint16_t port_ = 0;
};

bool udp_address_usable(const std::string& address);
Status resolve_host_address(const std::string& host, std::string& out_ip);

struct ConnectInfo {
    std::uint16_t port = 0;
    std::vector<std::uint8_t> key;
    ConnectInfo() = default;
    ConnectInfo(const ConnectInfo& o) : port(o.port), key(o.key) {}
    ConnectInfo& operator=(const ConnectInfo& o) {  // the old key is zeroed before it is replaced (#1082 M-03)
        if (this != &o) { secure_zero(key.data(), key.size()); port = o.port; key = o.key; }
        return *this;
    }
    ConnectInfo(ConnectInfo&& o) noexcept : port(o.port), key(std::move(o.key)) { o.port = 0; }
    ConnectInfo& operator=(ConnectInfo&& o) noexcept {
        if (this != &o) { secure_zero(key.data(), key.size()); port = o.port; key = std::move(o.key); o.port = 0; }
        return *this;
    }
    ~ConnectInfo() { secure_zero(key.data(), key.size()); }
};

// Runs argv with `input` written on its standard input, then closed (empty: nothing). The bootstrap's nonce goes there,
// where neither ps nor the remote line can show it. `output` is the command's standard output alone: its standard
// error is never in it (process_command_runner gives it this process's own), so what is written there after the
// CONNECT line cannot refuse it.
class CommandRunner {
public: virtual ~CommandRunner() = default;
    virtual Status run(const std::vector<std::string>& argv, const std::string& input, std::int64_t timeout_ms,
                       Clock& clock, int& exit_code, std::string& output) = 0;
};
CommandRunner& process_command_runner();

struct BootstrapOptions {
    std::string target, ssh_program = "ssh";
    int ssh_port = 0;
    std::string bind_address, remote_command = "nexus-server link";
    std::vector<std::string> extra_remote_args;
    std::int64_t timeout_ms = 15000;
    bool resolve_via_ssh = true;
};
struct BootstrapResult { std::string host; ConnectInfo connect; };

bool ssh_host_usable(const std::string& target);
std::string quote_shell_arg(const std::string& arg);
std::string encode_key(const std::vector<std::uint8_t>& key);
Status decode_key(const std::string& text, std::vector<std::uint8_t>& out);
// The bootstrap binds the CONNECT line to its own request with a nonce: 16 random bytes, as 32 lowercase hex digits,
// written with a newline on the remote command's standard input (never in its argv or environment), with
// kConnectNonceVariable=kConnectNonceOnStdin in its environment to say so. The server reads it there and ends its line
// with ` nonce <it>`. A login file's output comes before the server's line and cannot know the nonce.
inline constexpr std::size_t kConnectNonceDigits = 32, kConnectNonceMaxInput = 64;
inline constexpr const char* kConnectNonceVariable = "NEXUS_CONNECT_NONCE";
inline constexpr const char* kConnectNonceOnStdin = "stdin";
bool connect_nonce_usable(std::string_view nonce);
Status make_connect_nonce(std::string& out);                              // platform::random_bytes
Status read_connect_nonce(std::string_view input, std::string& nonce);     // the server's end: one nonce, then \n or end
// `NEXUS CONNECT <port> <key>`, then ` nonce <nonce>` when one is given, then a newline.
std::string format_connect_line(std::uint16_t port, const std::vector<std::uint8_t>& key, std::string_view nonce = {});
// The CONNECT line of `output`: its last non-empty line, whole (a line's start to its end), and the only CONNECT line
// in it. Text glued onto the line, or anything after it, is refused, as is a second line. A nonce on the line is read
// and not checked (the line of a file the server wrote itself).
Status parse_connect(const std::string& output, ConnectInfo& out);
// The same, and the line must carry `expected_nonce` (the bootstrap's): a line without one, or with another, is refused.
Status parse_connect(const std::string& output, std::string_view expected_nonce, ConnectInfo& out);
std::vector<std::string> resolve_host_argv(const BootstrapOptions& opts);
std::vector<std::string> bootstrap_argv(const BootstrapOptions& opts);
Status resolve_host(const BootstrapOptions& opts, Clock& clock, CommandRunner& runner, std::string& out_host);
Status bootstrap(const BootstrapOptions& opts, Clock& clock, CommandRunner& runner, BootstrapResult& out);

struct WireChannelOpen { std::uint32_t id = 0; std::string name; };
struct WireChannelChunk { std::uint32_t id = 0; std::uint64_t offset = 0; std::vector<std::uint8_t> data; };
struct WireChannelClose { std::uint32_t id = 0; std::uint64_t eof_offset = 0; };
struct WireChannelAck { std::uint32_t id = 0; std::uint64_t received = 0; std::uint32_t window = 0; };
struct WireDiff {
    std::vector<WireChannelOpen> opens;
    std::vector<WireChannelChunk> chunks;
    std::vector<WireChannelClose> closes;
    std::vector<WireChannelAck> acks;
    bool empty() const noexcept { return opens.empty() && chunks.empty() && closes.empty() && acks.empty(); }
};
struct WireInstruction {
    std::uint32_t protocol_version = kProtocolVersion;
    std::uint64_t old_num = 0, new_num = 0, ack_num = 0, throwaway_num = 0;
    std::vector<std::uint8_t> diff, chaff;
};

Status encode_diff(const WireDiff& diff, std::vector<std::uint8_t>& out);
Status decode_diff(const std::uint8_t* data, std::size_t size, WireDiff& out);
Status encode_instruction(const WireInstruction& inst, std::vector<std::uint8_t>& out);
Status decode_instruction(const std::uint8_t* data, std::size_t size, WireInstruction& out);

struct DecodedFragment {
    std::uint16_t timestamp_ms = 0, timestamp_reply_ms = 0, fragment_num = 0;
    std::uint64_t fragment_id = 0;
    bool final = false;
    const std::uint8_t* payload = nullptr;
    std::size_t payload_len = 0;
};

Status slice_fragments(std::uint64_t fragment_id, std::uint16_t timestamp_ms, std::uint16_t timestamp_reply_ms,
                       const std::vector<std::uint8_t>& payload, std::size_t max_frag_payload,
                       std::vector<std::vector<std::uint8_t>>& out_frames);
Status parse_fragment_frame(const std::uint8_t* frame, std::size_t size, DecodedFragment& out);

class FragmentAssembly {
public: Status feed(const DecodedFragment& frag, bool& complete, std::vector<std::uint8_t>& out_payload);
    void clear() noexcept { slots_.clear(); }
    std::size_t retained_bytes() const noexcept;
private: struct Slot {
        bool active = false;
        std::uint64_t id = 0, last_seen = 0;
        bool has_total = false;
        std::uint16_t total = 0, got = 0;
        std::size_t total_bytes = 0;
        std::vector<bool> have;
        std::vector<std::vector<std::uint8_t>> parts;
        void release() noexcept;
    };
    std::uint64_t clock_ = 0;
    std::vector<Slot> slots_;
};

enum class Role { client, server };
using ChannelId = std::uint32_t;
enum class Step { tx, rx, roam, replay_drop, auth_drop, open, deliver, close, outage_enter, outage_resume, peer_restart };
const char* step_name(Step step) noexcept;

struct Event { Step step = Step::tx; std::uint64_t seq = 0; ChannelId channel = 0; std::uint64_t num = 0; Endpoint endpoint; std::size_t bytes = 0; };

class Observer {
public: virtual ~Observer() = default;
    virtual void seen(const Event& event) = 0;
};

// The sequence layout (CoreLinkEpoch.tla models it at a small width with the same arithmetic): below the direction bit,
// a packet's sequence is its sender's epoch in the high kEpochBits and a counter from 1 in the low kCounterBits.
// Epochs come from a counter kept on disk that only rises, so no sequence is sent twice under one key, by any
// incarnation of a sender, and a restarted sender's packets are always above everything it sent before (no wrap),
// except when an older copy of a side's own epoch file is restored: it carries this key's check, so it opens, and that
// side mints epochs it used again, and its peer floor goes back too, so the peer's old packets can be replayed
// (CoreLinkEpoch.tla WLinkEpochStale, WLinkEpochStaleFloor; a per-start nonce salt, on the roadmap, answers the first).
inline constexpr unsigned kEpochBits = 22;
inline constexpr unsigned kCounterBits = 40;
inline constexpr std::uint64_t kMaxEpoch = (std::uint64_t{1} << kEpochBits) - 1;
inline constexpr std::uint64_t kMaxCounter = (std::uint64_t{1} << kCounterBits) - 1;

// A sender's epochs and a receiver's floor, kept across restarts for one key.
//   next_epoch: an epoch never returned before under this key, durable before it is returned.
//   peer_floor: the highest peer epoch this side ever took a packet in; raise_peer_floor makes a higher one durable
//               before it returns. A fresh incarnation takes a peer's packets only above the floor, so a packet
//               recorded before a restart is never taken in again after it.
class EpochStore {
public:
    virtual ~EpochStore() = default;
    virtual Status next_epoch(std::uint64_t& out) = 0;
    virtual std::uint64_t peer_floor() const = 0;
    virtual Status raise_peer_floor(std::uint64_t epoch) = 0;
};

// One process's epochs, for tests and for a key that dies with the process; a key kept on disk needs FileEpochStore.
class MemoryEpochStore final : public EpochStore {
public:
    Status next_epoch(std::uint64_t& out) override;
    std::uint64_t peer_floor() const override { return floor_; }
    Status raise_peer_floor(std::uint64_t epoch) override;
private:
    std::uint64_t next_ = 0;
    std::uint64_t floor_ = 0;
};

// The epochs of a key kept on disk: one 0600 file, written whole by durable_replace. It names the key it belongs to
// by a check value (the first 8 bytes of AES-256 of a zero block under the key). The store is never reset under a
// key that may have been used: key_is_new says the caller made the key just now, and only then may the file be
// missing (open creates it at once, so the key and its file exist together); a missing file under an older key, a
// file for another key, or one that does not parse is refused.
class FileEpochStore final : public EpochStore {
public:
    static Status open(const std::string& path, const std::vector<std::uint8_t>& key, bool key_is_new, FileEpochStore& out);
    Status next_epoch(std::uint64_t& out) override;
    std::uint64_t peer_floor() const override { return floor_; }
    Status raise_peer_floor(std::uint64_t epoch) override;
private:
    Status save(std::uint64_t next, std::uint64_t floor);
    std::string path_;
    std::uint64_t check_ = 0;
    std::uint64_t next_ = 0;
    std::uint64_t floor_ = 0;
};

struct SessionOptions {
    Role role = Role::client;
    Endpoint peer;
    std::size_t max_fragment_payload = kDefaultMaxFragmentPayload, max_diff_bytes = 4096;
    std::size_t tx_queue_limit = 262144, rx_window_bytes = 65536;
    std::int64_t initial_rto_ms = 200, max_rto_ms = 3000, pacing_ms = 5, heartbeat_ms = 2500, outage_threshold_ms = 8000;
    EpochStore* epochs = nullptr;  // required: a session without one refuses to run
    unsigned counter_bits = kCounterBits;  // 1..kCounterBits; the walks run small widths, as the model does
    Observer* observer = nullptr;
};

struct ChannelStatus {
    ChannelId id = 0;
    std::string name;
    bool open = false, local_closed = false, remote_eof = false;
    std::size_t readable_bytes = 0, tx_pending_bytes = 0;
};

class Session {
public: Session(SessionOptions options, PacketCipher& cipher, DatagramTransport& transport, Clock& clock);

    Status open_channel(const std::string& name, ChannelId& out_id);
    Status write_channel(ChannelId id, const void* data, std::size_t size);
    Status read_channel(ChannelId id, void* data, std::size_t capacity, std::size_t& out_got);
    Status read_channel_string(ChannelId id, std::size_t max_bytes, std::string& out);
    Status close_channel(ChannelId id);
    std::vector<ChannelId> channels() const;
    bool channel_status(ChannelId id, ChannelStatus& out) const;
    Status tick();

    bool connected() const noexcept { return has_rx_ && peer_.valid(); }
    bool in_outage() const noexcept { return in_outage_; }
    Endpoint peer() const noexcept { return peer_; }
    std::uint64_t tx_seq() const noexcept { return tx_seq_; }
    std::uint64_t rx_highest_seq() const noexcept { return rx_highest_seq_; }
    std::uint64_t tx_state_num() const noexcept { return tx_state_num_; }
    std::uint64_t rx_state_num() const noexcept { return rx_state_num_; }
    std::uint64_t peer_acked_state() const noexcept { return peer_acked_state_; }
    std::uint64_t roams() const noexcept { return roams_; }
    std::uint64_t replay_drops() const noexcept { return replay_drops_; }
    std::uint64_t auth_drops() const noexcept { return auth_drops_; }
    std::uint64_t tx_epoch() const noexcept { return tx_seq_ >> counter_bits_; }
    std::uint64_t boot_epoch() const noexcept { return boot_epoch_; }
    std::uint64_t rx_epoch() const noexcept { return has_rx_ ? (rx_highest_seq_ >> counter_bits_) : 0; }
    std::uint64_t peer_restarts() const noexcept { return peer_restarts_; }
    std::uint64_t peer_boot_epoch() const noexcept { return peer_boot_epoch_; }
    std::int64_t rto_ms() const noexcept { return rto_ms_; }
    std::int64_t srtt_ms() const noexcept { return srtt_ms_; }

private: struct Channel {
        ChannelId id = 0;
        std::string name;
        bool open_local = false, open_sent = false, open_acked = false;
        std::uint64_t open_state = 0, tx_base_offset = 0, tx_send_cursor = 0;
        std::vector<std::uint8_t> tx_buf, rx_ready;
        std::size_t tx_buf_head = 0, rx_ready_head = 0;
        std::uint32_t peer_window = 65536;
        std::uint64_t peer_window_state = 0;  // the instruction whose ack set peer_window (#1082: never a stale one)
        bool local_closed = false, close_sent = false, close_acked = false, rx_eof_seen = false, eof_read = false;
        std::uint64_t close_state = 0, rx_contiguous = 0, rx_eof_offset = 0, ack_state = 0, ack_sent_offset = 0;
        std::map<std::uint64_t, std::vector<std::uint8_t>> rx_ooo;
        std::uint64_t dup_ack_base = 0;
        std::int64_t ack_tx_ms = -1, rto_deadline_ms = -1;
        std::uint32_t dup_ack_count = 0, ack_sent_window = 0;
        bool ack_sent_eof = false, ack_sent = false, ack_dirty = false, ack_ooo = false, fast_retransmit = false;
    };

    bool accept_replay(std::uint64_t seq) noexcept;
    bool is_retired(ChannelId id) const noexcept;
    void prune_retired();
    Status mint_epoch();
    void peer_restarted();
    Status process_packet(const Endpoint& from, const std::vector<std::uint8_t>& raw);
    Status apply_instruction(const WireInstruction& inst);
    Status apply_diff(const WireDiff& diff, std::uint64_t pkt_state);
    bool has_pending_tx() const noexcept;
    Status transmit(std::int64_t now, bool heartbeat_only, const Endpoint& to);
    std::int64_t monotonic_now_ms();
    void notify(Step step, std::uint64_t seq, ChannelId ch, std::uint64_t num, const Endpoint& ep, std::size_t bytes);

    SessionOptions opts_;
    PacketCipher& cipher_;
    DatagramTransport& transport_;
    Clock& clock_;
    Endpoint peer_;
    bool has_rx_ = false, has_peer_timestamp_ = false, in_outage_ = false, rx_needs_ack_ = false;
    std::uint16_t peer_timestamp_ms_ = 0;
    std::uint64_t rx_highest_seq_ = 0, rx_replay_mask_ = 0, last_roam_seq_ = 0, tx_seq_ = 0;
    std::uint64_t next_fragment_id_ = 1, tx_state_num_ = 0, rx_state_num_ = 0, peer_acked_state_ = 0;
    std::uint32_t next_channel_num_ = 0;
    std::size_t tx_rr_cursor_ = 0, ctl_rr_cursor_ = 0;
    bool has_clock_ms_ = false;
    std::int64_t last_clock_ms_ = 0, srtt_ms_ = 0, rto_ms_ = 200, last_tx_ms_ = -1, last_rx_ms_ = -1, next_tx_ms_ = 0, ack_progress_ms_ = 0, rto_deadline_ms_ = 0;
    std::uint64_t roams_ = 0, replay_drops_ = 0, auth_drops_ = 0, boot_epoch_ = 0, peer_boot_epoch_ = 0, peer_restarts_ = 0;
    unsigned counter_bits_ = kCounterBits;
    Status fatal_;
    Endpoint nudge_to_;
    std::int64_t last_nudge_ms_ = -1;
    FragmentAssembly assembly_;
    std::map<ChannelId, Channel> channels_;
    std::deque<ChannelId> retired_;  // the last 512 channels ended both ways: a late open of one is refused (#1082 H-05)
    std::vector<ChannelId> tx_ids_;
    WireDiff rx_diff_, tx_diff_;
    WireInstruction rx_inst_, tx_inst_;
    std::vector<std::vector<std::uint8_t>> chunk_stash_, tx_frame_pool_, tx_frames_;
    std::vector<std::uint8_t> rx_pkt_, rx_plain_, rx_msg_, tx_payload_, tx_pkt_;
};

namespace detail {
Status decode_diff_cached(const std::uint8_t* data, std::size_t size, WireDiff& out, std::vector<std::vector<std::uint8_t>>& stash);
Status slice_fragments_cached(std::uint64_t fragment_id, std::uint16_t timestamp_ms, std::uint16_t timestamp_reply_ms,
                              const std::vector<std::uint8_t>& payload, std::size_t max_frag_payload,
                              std::vector<std::vector<std::uint8_t>>& out_frames, std::vector<std::vector<std::uint8_t>>& pool);
}  // namespace detail

Status resolve_executable(const std::string& program, std::string& out_path);
Status read_pipe_deadline(const platform::Handle& read_end, platform::Process& child, Clock& clock,
                          std::int64_t timeout_ms, std::size_t max_bytes, std::string& out_output, int& out_exit_code);

}  // namespace nexus::core::link
