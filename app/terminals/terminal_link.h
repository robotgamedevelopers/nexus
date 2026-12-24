// The server's terminals over a link to a window (roadmap row 4.19): the window's actions up, the screens down, on a
// named channel of their own ("sync.term") beside sync's, over the same transport (app/sync/sync.h ChannelTransport).
//
// Why not sync's own records and commands: a record is written to the store, and a window's unanswered command to its
// checkpoint file, and v1's rule is that nothing a terminal shows or is sent is ever written to a file. So both halves
// here are in memory only.
//
// Exactly once (models/AppTerminals.tla). A window (its token) numbers its actions from 1 within one run of the server
// (its epoch), and holds each until the server says it was applied. The server keeps, for its run, how many of each
// window's it applied: it takes the next one and no other, so an action a window sends again on a new link is not done
// twice. When the server starts again its terminals are gone with their shells, and so is that count; the epoch tells
// both ends. An action sent to the earlier run is never sent to the new one: whether it was done or not, what it was
// for is gone, and the window is told so (kRestarted). v1 kept its count in the store across a restart, to the
// same end.
//
// The screens: after a window's hello the server sends every terminal whole, then only the rows that changed, one state
// at a time, the next when the window has the last: a slow link is sent the newest screen and never a backlog. A state
// of many frames (a long history) goes kFramesAhead at a time, each made only when the window has taken one before it, so
// that no tick makes or sends more than that.
//
// A link that is not the owner's is answered so, and nothing it says is read further or kept.
//
// No frame is larger than one message of the transport between core's children (64 KiB), so a window or a server that
// goes away never leaves half a frame behind. A frame that cannot be read ends the link's state, and the window says
// hello again. A server's end never speaks first: one that is spoken to without a hello (its server took over from
// another) asks for one.
#pragma once

#include "terminal_book.h"
#include "terminal_host.h"
#include "terminal_view.h"

#include "sync.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace nexus::app::terminals {

inline constexpr const char* kChannelTerminals = "sync.term";
inline constexpr std::size_t kMaxTerminalFrame = 64u * 1024u;

// Why the window itself gives up an action, beside the book's codes: its server's run is gone (kRestarted), or the
// server runs no terminals for this link.
inline constexpr const char* kNotServed = "not-served";

// Every terminal of this run of the server, whoever is linked: the book, the host and each window's count.
class TerminalCentre {
public:
    // `make_host` is called at the first create: a server nobody opens a terminal on starts no thread.
    // `now_ms` is a clock that only goes forward, for the kept terminals' time.
    TerminalCentre(std::uint32_t epoch, std::function<std::unique_ptr<TerminalHost>()> make_host,
                   std::function<std::uint64_t()> now_ms);

    std::uint32_t epoch() const { return book_.epoch(); }
    const TerminalBook& book() const { return book_; }

    // Takes in what the host reports, and ends the kept terminals whose time is past.
    void pull();
    // The terminals to show, in id order, and a number that grows whenever they change.
    const std::vector<TerminalRef>& views() const { return views_; }
    std::uint64_t revision() const { return revision_; }
    // Readable while the host has something to pull; -1 for none.
    int ready_fd() const { return host_ ? host_->ready_fd() : -1; }

    struct Client {
        std::uint64_t applied = 0;                      // the number of its last action applied
        std::map<std::uint64_t, std::string> refusals;  // of the applied, why refused, until the window has them
    };
    Client& client(const std::string& token) { return clients_[token]; }
    // Applies action `number` of the window `token`: the next one only. False when it is not the next.
    bool apply(const std::string& token, std::uint64_t number, TerminalAction& action, bool owner);

private:
    void refresh();
    void close(const std::vector<TerminalId>& ids);
    TerminalBook book_;
    std::function<std::uint64_t()> now_ms_;
    std::function<std::unique_ptr<TerminalHost>()> make_host_;
    std::unique_ptr<TerminalHost> host_;
    std::vector<TerminalRef> reported_;
    std::vector<TerminalRef> views_;
    std::vector<std::pair<TerminalRef, std::string>> shown_;    // what views_ was made of: each with its reopener's name
    std::uint64_t revision_ = 1;
    std::map<std::string, Client> clients_;
};

// The server's end of one link. `owner`: the link was made by the server's owner, which the caller knows from the
// transport; any other link is shown no terminal and gets no shell.
class TerminalServerLink {
public:
    TerminalServerLink(TerminalCentre& centre, sync::ChannelTransport& transport, bool owner);
    ~TerminalServerLink();
    static constexpr std::uint64_t kFramesAhead = 4;

    // Reads what came (at most `max_frames` frames), then sends what is due. Never waits.
    void tick(std::size_t max_frames = static_cast<std::size_t>(-1));

    // The state in flight, for the model's trace check (models/AppTerminalFrames.tla).
    struct Flow {
        bool heard = false;         // the window said hello on this link
        bool going = false;         // a state is in flight
        std::uint64_t number = 0, sent = 0, taken = 0;
    };
    Flow flow() const { return {!token_.empty(), state_ != nullptr, state_number_, frames_sent_, frames_taken_}; }

private:
    void take(std::uint8_t type, store::ByteSpan body);
    void queue(std::uint8_t type, const store::Bytes& body);
    [[nodiscard]] store::Writer for_window() const;     // a body that names the window it is for
    void start_state();
    void send_state();              // the state's next frames, as far as the window has taken those before
    void flush();                   // sends what waits, as far as the link takes it

    TerminalCentre& centre_;
    sync::ChannelTransport& transport_;
    bool owner_;
    std::string token_;             // empty until the window's hello on this link
    bool ack_due_ = false;
    std::vector<std::uint8_t> rx_;
    std::deque<store::Bytes> out_;  // frames the link has not taken yet, in order
    std::vector<TerminalRef> sent_; // what the window holds once it has the state in flight
    std::uint64_t sent_revision_ = 0;
    std::uint64_t state_number_ = 0;
    std::uint64_t frames_sent_ = 0, frames_taken_ = 0;      // of the state in flight
    class StateWriter;
    std::unique_ptr<StateWriter> state_;                    // the state in flight; null: none
    bool whole_ = true;             // the next state replaces what the window holds
};

struct TerminalRefusal {
    ActionKind kind = ActionKind::Create;
    TerminalId terminal = 0;        // for Input, Resize and Close
    std::string opener;             // for Create and Reopen
    std::string why;                // a code the window words
};

// The window's end.
class TerminalWindowLink {
public:
    // `token` names this window among the server's; empty for one from the system's random source.
    explicit TerminalWindowLink(sync::ChannelTransport& transport, std::string token = {});
    ~TerminalWindowLink();
    TerminalWindowLink(const TerminalWindowLink&) = delete;
    TerminalWindowLink& operator=(const TerminalWindowLink&) = delete;

    // The transport is a new link: everything not known to be applied goes again.
    void link_up();
    // Reads what came and sends what waits. Never waits.
    void tick();

    // Asks for a terminal; its tab knows it by `opener` (TerminalView::opener). Each goes when the link can take it.
    void create(const std::string& opener, const std::string& directory, std::uint32_t columns, std::uint32_t rows);
    void input(TerminalId id, std::string_view bytes);
    void resize(TerminalId id, std::uint32_t columns, std::uint32_t rows);
    // Its shell is kept `keep_seconds` for reopen, with at most `keep_most` kept; 0 of either ends it at once.
    void close(TerminalId id, std::uint32_t keep_seconds = 0, std::uint32_t keep_most = 0);
    // Shows the newest terminal kept again, its id its own and its opener `opener`; refused when none is.
    void reopen(const std::string& opener);

    const std::string& token() const { return token_; }
    // Whether the server answered this link and runs terminals for it.
    bool served() const { return served_; }
    std::uint32_t epoch() const { return epoch_; }
    const std::vector<TerminalRef>& terminals() const { return held_; }
    // Whether the terminals held are this link's (a state came since the last hello).
    bool current() const { return current_; }
    // Grows whenever terminals(), epoch() or served() changes.
    std::uint64_t revision() const { return revision_; }
    std::vector<TerminalRefusal> take_refusals();
    std::size_t unanswered() const { return outbox_.size(); }
    // Whether the server answered this link's hello.
    bool linked() const { return linked_; }
    // The frames of the server's taken in so far.
    std::uint64_t taken() const { return taken_; }

private:
    struct Out {
        std::uint64_t number = 0;
        TerminalAction action;
        bool sent = false;          // on this link
        bool ever_sent = false;     // to this run of the server
    };
    void add(TerminalAction action);
    bool take(std::uint8_t type, store::ByteSpan body);
    bool take_state(store::ByteSpan body);
    void welcome(std::uint32_t epoch, std::uint64_t applied, bool served);
    bool send(std::uint8_t type, const store::Bytes& body);
    void say_hello();

    sync::ChannelTransport& transport_;
    std::string token_;
    std::uint32_t epoch_ = 0;
    bool hello_due_ = true;
    bool linked_ = false;           // the server answered this link's hello
    bool served_ = false;
    bool current_ = false;
    bool broken_ = false;           // a frame could not be read since the last good state
    bool mute_ = false;             // and again after a new hello: nothing more until a new link, or something to say
    std::uint64_t next_ = 1;
    std::uint64_t acked_ = 0;
    bool ack_due_ = false;          // the server is to be told that its refusals came
    std::deque<Out> outbox_;
    std::vector<TerminalRefusal> refusals_;
    std::vector<std::uint8_t> rx_;
    std::vector<TerminalRef> held_;
    struct Staging;
    std::unique_ptr<Staging> staging_;
    std::uint64_t state_ack_due_ = 0;       // the state whose frames are to be told as taken, 0 for none
    std::uint64_t state_frames_ = 0;        // how many of it came
    std::uint64_t revision_ = 1;
    std::uint64_t taken_ = 0;
};

}  // namespace nexus::app::terminals
