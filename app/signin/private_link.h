// The channel secrets and sign-ins ride on between one window and the server: "sync.private", beside sync's own
// channels and apart from them. What it carries is private_state.h's: the whole state down whenever it changes, and
// the person's actions up, each answered once.
//
// It is apart for three reasons. Sync keeps what it carries (a command until it is answered, in the window's checkpoint
// and its handover; a record in the store), and nothing here may be kept. A record goes to every window, and a sign-in's
// URL is one window's alone. And the bytes pass through buffers this code does not own (core's relay between the two
// children of a pair, the link's queues), which are freed without being wiped: so everything after the first exchange
// is sealed, and what those buffers held is of no use.
//
//   window                                server
//                         <-- Hello       a server that starts, or was sent something it has no key for
//   Open(nonce)           -->
//                         <-- Key(nonce, ek)      a new ML-KEM-768 key for this link, and a new token for its window
//   Keyed(ct)             -->
//   Action (sealed)       -->
//                         <-- State, Answer (sealed)
//
// The two keys (one each way) are HKDF-SHA256 of the shared secret over the whole exchange; each frame is
// ChaCha20-Poly1305 under its way's key, its nonce the count of frames sealed that way, its type authenticated. The
// exchange does not prove who the other end is: the link under it does that (core/link's keyed session, or core's own
// two children), and a peer that is not the window never reaches this channel.
//
// Who the window is, to the server, is the token the server made for this exchange. A new exchange is a new window: the
// old token's sign-ins are let go of (Hooks::gone), as v1 does when a window's link ends.
//
// A secret's answer or cancel that was not answered goes again after a new exchange: the request it names is taken once
// (SecretDesk), so a second one is dropped there. A sign-in's action does not: its flow was let go of with the link, and
// it is answered here as "link-lost". Nothing of either is ever written down, and a window that ends takes them with it;
// the request is then still open on the server, and is shown again.
//
// What a window can make the server do is bounded by what the window takes: the server reads nothing more from it while
// something for it is still unsent, reads one bounded piece a tick, and makes at most one key a tick, for the newest
// Open. What a window sends past that waits on its own link, which refuses it more (core/link) or, between core's own
// two children, ends that pair.
//
// models/PrivateLink.tla is the model, bound by tests/private_link_walk.cpp.
#pragma once

#include "nexus/vault/types.h"
#include "private_state.h"
#include "sync.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace nexus::app::signin {

inline constexpr const char* kPrivateChannel = "sync.private";
constexpr const char* kTooLarge = "too-large";
constexpr const char* kLinkLost = "link-lost";  // an action's answer when its link ended before the server's

enum class PrivateFrame : std::uint8_t { Hello = 1, Open = 2, Key = 3, Keyed = 4, Action = 5, State = 6, Answer = 7 };

// Seals or opens one way's frames, in order. The key is wiped with it.
class PrivateSeal {
public:
    PrivateSeal() = default;
    explicit PrivateSeal(vault::SecretBytes key) : key_(std::move(key)) {}
    bool ready() const { return !key_.empty(); }
    bool seal(PrivateFrame type, const PrivateBytes& plain, std::vector<std::uint8_t>& out);
    bool open(PrivateFrame type, const std::uint8_t* data, std::size_t size, vault::SecretBytes& plain);

private:
    std::array<std::uint8_t, 12> next_nonce();
    vault::SecretBytes key_;
    std::uint64_t count_ = 0;
};

// Whole frames over a byte channel, and what the channel refused, kept to send again. It holds only sealed bytes and
// the exchange's public ones.
class PrivateFrames {
public:
    // `max_body`: the longest the other end has to say. A frame that names a longer one is no frame of this channel's,
    // and never more than one such frame, its head and a read past it is held.
    PrivateFrames(sync::ChannelTransport& transport, std::size_t max_body) : transport_(transport), max_body_(max_body) {}
    void send(PrivateFrame type, const std::vector<std::uint8_t>& body);
    void flush();
    bool sending() const { return !out_.empty(); }
    // Takes in what has arrived, as far as that bound: once a tick, so that a peer that never stops sending is given a
    // bounded piece of each.
    void read();
    // The next whole frame of what was read. False: none yet. Malformed bytes end what was read and are counted.
    bool next(PrivateFrame& type, std::vector<std::uint8_t>& body);
    void clear();
    std::uint64_t malformed() const { return malformed_; }

private:
    sync::ChannelTransport& transport_;
    std::size_t max_body_;
    std::vector<std::uint8_t> in_;
    std::size_t in_at_ = 0;
    std::vector<std::uint8_t> out_;
    std::size_t out_at_ = 0;
    std::uint64_t malformed_ = 0;
};

// The server's end of one window's link.
class PrivateServer {
public:
    struct Hooks {
        std::function<PrivateState(const std::string& window)> state;
        // A window's action; empty, or the code its answer carries.
        std::function<std::string(const std::string& window, const PrivateAction& action)> act;
        // A vault's action (asks_vault): the same, and with an empty code what its answer carries, at most kVaultValueBytes.
        std::function<std::string(const std::string& window, const PrivateAction& action, SecretValue& reply)> vault;
        std::function<void(const std::string& window)> gone;
        std::function<void()> come;     // a window can now be given requests and offers
    };
    PrivateServer(sync::ChannelTransport& transport, Hooks hooks);
    ~PrivateServer();
    PrivateServer(const PrivateServer&) = delete;
    PrivateServer& operator=(const PrivateServer&) = delete;

    void tick();
    // Once a pass of the engine's loop: one vault action (asks_vault) may run, for each reads and opens the vault's file. A
    // second one waits, and all the window sent after it, so that a window that floods has no other's time.
    void beat() { beat_ = true; }
    bool waits_for_beat() const { return held_.has_value(); }
    void changed() { dirty_ = true; }
    // Whether a window has made its exchange: it can show a secret's card and take a sign-in.
    bool linked() const { return up_.ready(); }
    const std::string& window() const { return window_; }
    std::uint64_t refused_frames() const { return refused_ + frames_.malformed(); }
    std::uint64_t keys_made() const { return keys_made_; }

private:
    void on_open(const std::vector<std::uint8_t>& body);
    void on_keyed(const std::vector<std::uint8_t>& body);
    void on_action(const std::vector<std::uint8_t>& body);
    void answer(const PrivateAction& action);
    void offer_key();
    void forget();
    void ask_open();

    PrivateFrames frames_;
    Hooks hooks_;
    std::vector<std::uint8_t> opened_;      // the newest Open, until its Key is made
    std::uint64_t keys_made_ = 0;
    std::vector<std::uint8_t> transcript_;  // the exchange's public bytes so far
    vault::SecretBytes dk_;                 // from Key to Keyed alone
    PrivateSeal up_, down_;
    std::string window_;
    std::uint64_t last_num_ = 0;
    std::optional<PrivateAction> held_;     // the vault action that waits for the next beat
    bool beat_ = true;
    bool dirty_ = false;
    std::uint64_t refused_ = 0;
};

// The window's end.
class PrivateWindow {
public:
    explicit PrivateWindow(sync::ChannelTransport& transport);
    PrivateWindow(const PrivateWindow&) = delete;
    PrivateWindow& operator=(const PrivateWindow&) = delete;

    void tick();
    // The link ended: what the window was shown is gone, and the exchange is made again on the new one.
    void lost();
    bool linked() const { return have_state_; }
    const PrivateState& state() const { return state_; }
    // Counts each state received and each loss: a caller looks only when it moved.
    std::uint64_t revision() const { return revision_; }

    // Sends an action (its num is set here) and gives its number. It is sent now or when the exchange is made. One the
    // server could not read (a name or a value past its bound) is not sent: its answer is kTooLarge at once.
    std::uint64_t send(PrivateAction action);
    // The server's answer to it, once: empty when it was taken, else a code; and in `value` what it carried.
    std::optional<std::string> take_answer(std::uint64_t num, SecretValue* value = nullptr);
    // Nobody asks for this answer any longer: what it carries, now or when it comes, is wiped.
    void forget(std::uint64_t num);
    std::size_t unanswered() const { return pending_.size(); }
    // The trace walk's faulty run alone (tests/private_link_walk): a sign-in's action is sent again after a new exchange.
    void inject_resend_fault() { resend_fault_ = true; }

private:
    struct Pending {
        PrivateAction action;
        bool sent = false;
        bool forgotten = false;
    };
    void open();
    void on_key(const std::vector<std::uint8_t>& body);
    void on_state(const std::vector<std::uint8_t>& body);
    void on_answer(const std::vector<std::uint8_t>& body);
    void send_pending();
    void restart();

    PrivateFrames frames_;
    std::vector<std::uint8_t> transcript_;
    PrivateSeal up_, down_;
    PrivateState state_;
    bool have_state_ = false;
    std::uint64_t revision_ = 0;
    std::uint64_t next_num_ = 0;
    std::deque<Pending> pending_;
    struct Said {
        std::string code;
        SecretValue value;
    };
    std::map<std::uint64_t, Said> answers_;
    bool resend_fault_ = false;
};

}  // namespace nexus::app::signin
