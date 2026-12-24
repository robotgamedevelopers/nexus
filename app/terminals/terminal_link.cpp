#include "terminal_link.h"

#include "codec.h"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <map>
#include <random>
#include <utility>

namespace nexus::app::terminals {
namespace {

using store::Bytes;
using store::ByteSpan;
using store::Reader;
using store::Writer;

constexpr std::uint32_t kMagic = 0x4D54584Eu;   // "NXTM"
constexpr std::uint16_t kVersion = 3;

// Frame types.
constexpr std::uint8_t kGreeting = 1;   // server: epoch. To a window that speaks before a hello on this link: say it.
constexpr std::uint8_t kHello = 2;      // window: token, epoch it knows (0: none), acked
constexpr std::uint8_t kWelcome = 3;    // server: token, epoch, applied, served
constexpr std::uint8_t kAction = 4;     // window: epoch, number, acked, the action
constexpr std::uint8_t kAck = 5;        // server: token, applied, then each refusal not yet acked: number, why
constexpr std::uint8_t kState = 6;      // server: token, number, flags, items
constexpr std::uint8_t kStateAck = 7;   // window: number (0: no state, the refusals alone), its frames taken, acked

constexpr std::uint8_t kFirst = 1, kLast = 2, kWhole = 4;       // of kState
constexpr std::uint8_t kItemKeep = 1, kItemTerminal = 2, kItemRow = 3, kItemHistory = 4, kItemEnd = 0;

constexpr std::size_t kHeader = 4 + 4;                  // magic, length
constexpr std::size_t kOverhead = kHeader + 2 + 1 + 4;  // and version, type, checksum
constexpr std::size_t kMaxBody = kMaxTerminalFrame - kOverhead;
constexpr std::size_t kMaxRow = 48u * 1024u;            // a row longer than this is sent empty
constexpr std::size_t kInputPiece = 32u * 1024u;
constexpr std::size_t kMaxToken = 64, kMaxText = 4096, kMaxWhy = 1024;

Bytes frame(std::uint8_t type, const Bytes& body) {
    Writer w;
    w.u32(kMagic);
    w.u32(static_cast<std::uint32_t>(2 + 1 + body.size()));
    w.u16(kVersion);
    w.u8(type);
    w.raw(body);
    const std::uint32_t crc = store::crc32c(ByteSpan(w.out().data() + kHeader, w.out().size() - kHeader));
    w.u32(crc);
    return w.take();
}

void wipe_bytes(Bytes& b) {
    volatile std::uint8_t* p = b.data();
    for (std::size_t i = 0; i < b.size(); ++i) p[i] = 0;
    b.clear();
}

enum class Popped : std::uint8_t { None, Frame, Bad };

// The next frame of `rx`: its type and body, and its length in `size` (the body is within `rx` until that is erased).
Popped next_frame(const std::vector<std::uint8_t>& rx, std::size_t at, std::uint8_t& type, ByteSpan& body,
                  std::size_t& size) {
    const std::size_t left = rx.size() - at;
    if (left < kHeader) return Popped::None;
    const std::uint8_t* p = rx.data() + at;
    const std::uint32_t length = store::get_u32(p + 4);
    if (store::get_u32(p) != kMagic || length < 3 || length > kMaxBody + 3) return Popped::Bad;
    size = kHeader + length + 4;
    if (left < size) return Popped::None;
    if (store::crc32c(ByteSpan(p + kHeader, length)) != store::get_u32(p + kHeader + length)) return Popped::Bad;
    // A frame of a version this end does not know is passed over, as one of a type it does not know.
    type = store::get_u16(p + kHeader) == kVersion ? p[kHeader + 2] : std::uint8_t{0};
    body = ByteSpan(p + kHeader + 3, length - 3);
    return Popped::Frame;
}

void receive_all(sync::ChannelTransport& transport, std::vector<std::uint8_t>& rx) {
    std::uint8_t chunk[16384];
    for (;;) {
        std::size_t got = 0;
        if (!transport.receive(kChannelTerminals, chunk, sizeof chunk, got).is_ok() || got == 0) break;
        rx.insert(rx.end(), chunk, chunk + got);
    }
    std::fill(std::begin(chunk), std::end(chunk), std::uint8_t{0});
}

void erase_front(std::vector<std::uint8_t>& rx, std::size_t n) {
    volatile std::uint8_t* p = rx.data();
    for (std::size_t i = 0; i < n; ++i) p[i] = 0;
    rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(n));
}

// At most `most` bytes of `s`, cut between characters.
std::string cut(const std::string& s, std::size_t most) {
    if (s.size() <= most) return s;
    std::size_t end = most;
    while (end > 0 && (static_cast<unsigned char>(s[end]) & 0xC0) == 0x80) --end;
    return s.substr(0, end);
}

const TerminalRef* find_view(const std::vector<TerminalRef>& views, TerminalId id) {
    const auto it = std::lower_bound(views.begin(), views.end(), id,
                                     [](const TerminalRef& v, TerminalId x) { return v->id < x; });
    return it != views.end() && (*it)->id == id ? &*it : nullptr;
}

std::string random_token() {
    std::random_device random;
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 4; ++i) {
        const std::uint32_t v = static_cast<std::uint32_t>(random());
        for (int k = 0; k < 8; ++k) out += digits[(v >> (4 * k)) & 15u];
    }
    return out;
}

}  // namespace

// ---- The centre ----

TerminalCentre::TerminalCentre(std::uint32_t epoch, std::function<std::unique_ptr<TerminalHost>()> make_host,
                               std::function<std::uint64_t()> now_ms)
    : book_(epoch), now_ms_(std::move(now_ms)), make_host_(std::move(make_host)) {}

void TerminalCentre::close(const std::vector<TerminalId>& ids) {
    for (const TerminalId id : ids) {
        TerminalEffect e;
        e.kind = TerminalEffect::Kind::Close;
        e.id = id;
        if (host_) host_->post(std::move(e));
    }
}

bool TerminalCentre::apply(const std::string& token, std::uint64_t number, TerminalAction& action, bool owner) {
    Client& c = clients_[token];
    if (number != c.applied + 1) return false;
    c.applied = number;
    const ActionKind kind = action.kind;
    TerminalOutcome out = book_.apply(action, owner, now_ms_());
    close(out.ends);
    if (!out.refused.empty()) {
        c.refusals.emplace(number, std::move(out.refused));
        return true;
    }
    const bool shown_changes = kind == ActionKind::Close || kind == ActionKind::Reopen;
    if (out.effect.kind == TerminalEffect::Kind::None) {
        if (shown_changes) refresh();
        return true;
    }
    if (!host_ && make_host_) {
        try {
            host_ = make_host_();
        } catch (const std::exception& e) {
            // No descriptor or thread to be had: this terminal is refused, and the next create tries again.
            std::fprintf(stderr, "nexus engine: the terminals cannot run: %s\n", e.what());
            TerminalAction undo;
            undo.kind = ActionKind::Close;
            undo.terminal = out.effect.id;
            (void)book_.apply(undo, true, now_ms_());
            c.refusals.emplace(number, kNoHost);
            return true;
        }
    }
    if (host_) host_->post(std::move(out.effect));
    if (shown_changes) refresh();
    return true;
}

void TerminalCentre::pull() {
    if (!host_) return;
    close(book_.expire(now_ms_()));
    TerminalReport report;
    if (!host_->pull(report)) return;
    for (auto& [id, how] : report.ended) {
        if (book_.ended(id, std::move(how))) close({id});
    }
    reported_ = std::move(report.views);
    refresh();
}

// A terminal closed since the host's report, or kept, is the book's word: it is not shown. One reopened is shown under
// the name the window that did it gave.
void TerminalCentre::refresh() {
    // What a kept terminal does is shown to nobody: no window is told of it.
    std::vector<std::pair<TerminalRef, std::string>> shown;
    for (const TerminalRef& v : reported_) {
        const TerminalBook::Entry* e = book_.find(v->id);
        if (e != nullptr && !e->kept) shown.emplace_back(v, e->reopened_as);
    }
    if (shown == shown_) return;
    shown_ = std::move(shown);
    views_.clear();
    for (const auto& [v, reopened_as] : shown_) {
        if (reopened_as.empty() || reopened_as == v->opener) {
            views_.push_back(v);
            continue;
        }
        auto named = std::make_shared<TerminalView>(*v);
        named->opener = reopened_as;
        views_.push_back(std::move(named));
    }
    ++revision_;
}

// ---- The server's end ----

// The frames of one state: every terminal in id order, kept as it was or its header, the lines its history gained and the
// rows that changed; what is not named is gone. Made a frame at a time, from screens that no longer change.
class TerminalServerLink::StateWriter {
public:
    StateWriter(std::vector<TerminalRef> before, std::vector<TerminalRef> now, std::uint64_t number, bool whole)
        : before_(std::move(before)), now_(std::move(now)), number_(number),
          flags_(static_cast<std::uint8_t>(kFirst | (whole ? kWhole : 0))) {}

    bool done() const { return done_; }

    // The next frame's body, onto `w`, which names the window it is for.
    Bytes next(Writer w) {
        w.u64(number_);
        const std::size_t flags_at = w.out().size();
        w.u8(flags_);
        flags_ = 0;
        while (view_ < now_.size() && put(w)) {}
        w.u8(kItemEnd);
        if (view_ == now_.size()) {
            done_ = true;
            w.out()[flags_at] = static_cast<std::uint8_t>(w.out()[flags_at] | kLast);
        }
        return w.take();
    }

private:
    static bool room(const Writer& w, std::size_t need) { return w.out().size() + need + 1 <= kMaxBody; }

    // Puts what is next of the view at hand; false when the frame has no room for it.
    bool put(Writer& w) {
        const TerminalView& v = *now_[view_];
        if (!opened_) return open(w, v);
        while (line_ < v.history_end()) {
            const LineRef& line = (*v.history)[line_ - v.history_first];
            const bool fits = line->size() <= kMaxRow;
            if (!room(w, 1 + 4 + (fits ? line->size() : 0))) return false;
            w.u8(kItemHistory);
            w.str(fits ? std::string_view(*line) : std::string_view());
            ++line_;
        }
        for (; row_ < v.lines.size(); ++row_) {
            const LineRef& line = v.lines[row_];
            if (all_rows_ ? line->empty() : (*had_)->lines[row_] == line || *(*had_)->lines[row_] == *line) continue;
            const bool fits = line->size() <= kMaxRow;
            if (!room(w, 1 + 4 + 4 + (fits ? line->size() : 0))) return false;
            w.u8(kItemRow);
            w.u32(static_cast<std::uint32_t>(row_));
            w.str(fits ? std::string_view(*line) : std::string_view());
        }
        opened_ = false;
        ++view_;
        return true;
    }

    bool open(Writer& w, const TerminalView& v) {
        had_ = find_view(before_, v.id);
        if (had_ != nullptr && (*had_ == now_[view_] || **had_ == v)) {
            if (!room(w, 1 + 8)) return false;
            w.u8(kItemKeep);
            w.u64(v.id);
            ++view_;
            return true;
        }
        const std::string title = cut(v.title, kMaxText), ended = cut(v.ended, kMaxText);
        // One cut short would be another directory.
        const std::string directory = v.directory.size() <= kMaxText ? v.directory : std::string();
        if (!room(w, 1 + 8 + 1 + 8 + 8 + 4 * 5 + v.opener.size() + title.size() + v.modes.size() + ended.size() + directory.size() + 4 * 5 +
                         2)) {
            return false;
        }
        all_rows_ = had_ == nullptr || (*had_)->lines.size() != v.lines.size();
        w.u8(kItemTerminal);
        w.u64(v.id);
        w.str(v.opener);
        w.str(title);
        w.str(directory);
        w.u32(v.columns);
        w.u32(v.rows);
        w.u32(v.cursor_column);
        w.u32(v.cursor_row);
        w.u8(v.cursor_hidden ? 1 : 0);
        w.str(v.modes);
        w.str(ended);
        w.u8(all_rows_ ? 1 : 0);
        w.u8(v.alternate ? 1 : 0);
        // The history: its first line's number, up to which number the window has it, and then the lines after that.
        line_ = had_ == nullptr ? v.history_first : common_history(**had_, v);
        w.u64(v.history_first);
        w.u64(line_);
        row_ = 0;
        opened_ = true;
        return true;
    }

    const std::vector<TerminalRef> before_, now_;
    const std::uint64_t number_;
    std::uint8_t flags_;
    bool done_ = false;
    std::size_t view_ = 0;              // the view at hand
    bool opened_ = false;               // its header is out
    bool all_rows_ = false;
    const TerminalRef* had_ = nullptr;  // in before_
    std::uint64_t line_ = 0;
    std::size_t row_ = 0;
};

TerminalServerLink::TerminalServerLink(TerminalCentre& centre, sync::ChannelTransport& transport, bool owner)
    : centre_(centre), transport_(transport), owner_(owner) {}

void TerminalServerLink::queue(std::uint8_t type, const Bytes& body) { out_.push_back(frame(type, body)); }

Writer TerminalServerLink::for_window() const {
    Writer w;
    w.str(token_);
    return w;
}

void TerminalServerLink::tick(std::size_t max_frames) {
    // What the shells did first: a reopen must not bring back one that has just ended.
    centre_.pull();
    receive_all(transport_, rx_);
    std::size_t at = 0;
    for (std::size_t n = 0; n < max_frames; ++n) {
        std::uint8_t type = 0;
        ByteSpan body;
        std::size_t size = 0;
        const Popped got = next_frame(rx_, at, type, body, size);
        if (got == Popped::None) break;
        if (got == Popped::Bad) {
            // What the window meant is lost: it must say hello again, which a greeting asks for.
            at = rx_.size();
            token_.clear();
            break;
        }
        take(type, body);
        at += size;
    }
    if (at != 0) erase_front(rx_, at);
    if (at != 0 && token_.empty()) {
        // A window that speaks without a hello was linked to a server before this one, or said what could not be read.
        Writer w;
        w.u32(centre_.epoch());
        queue(kGreeting, w.out());
    }

    flush();
    if (!token_.empty() && owner_) {
        // One at a time: what waits for the link is not made longer by the same words again.
        if (ack_due_ && out_.empty()) {
            const TerminalCentre::Client& c = centre_.client(token_);
            Writer w = for_window();
            const std::size_t applied_at = w.out().size();
            w.u64(c.applied);
            ack_due_ = false;
            for (const auto& [number, why] : c.refusals) {
                if (w.out().size() + 8 + 4 + kMaxWhy > kMaxBody) {
                    // The rest go once the window says it has these; until then it is not told those were applied.
                    store::put_u64(w.out().data() + applied_at, number - 1);
                    break;
                }
                w.u64(number);
                w.str(cut(why, kMaxWhy));
            }
            queue(kAck, w.out());
            flush();        // a state goes only when nothing waits: an action every tick must not hold the screens back
        }
        if (!state_ && (whole_ || sent_revision_ != centre_.revision())) start_state();
        send_state();
    }
    flush();
}

void TerminalServerLink::flush() {
    while (!out_.empty()) {
        if (!transport_.send(kChannelTerminals, out_.front().data(), out_.front().size()).is_ok()) break;
        out_.pop_front();
    }
}

void TerminalServerLink::take(std::uint8_t type, ByteSpan body) {
    Reader r(body);
    if (type == kHello) {
        std::string token = r.str_at_most(kMaxToken);
        const std::uint32_t knows = r.u32();
        const std::uint64_t acked = r.u64();
        if (!r.ok() || token.empty()) return;
        // The states and answers queued for what was said before are not this hello's.
        out_.clear();
        token_ = std::move(token);
        Writer w = for_window();
        w.u32(centre_.epoch());
        if (!owner_) {
            w.u64(0);
            w.u8(0);
            queue(kWelcome, w.out());
            return;
        }
        TerminalCentre::Client& c = centre_.client(token_);
        if (knows == centre_.epoch()) c.refusals.erase(c.refusals.begin(), c.refusals.upper_bound(acked));
        sent_.clear();
        whole_ = true;
        state_.reset();
        ack_due_ = true;
        w.u64(c.applied);
        w.u8(1);
        queue(kWelcome, w.out());
        return;
    }
    if (token_.empty() || !owner_) return;      // before this link's hello, or not the owner's
    if (type == kStateAck) {
        const std::uint64_t number = r.u64();
        const std::uint64_t frames = r.u64();
        const std::uint64_t acked = r.u64();
        if (!r.ok()) return;
        if (state_ && number == state_number_) {
            frames_taken_ = std::min(std::max(frames_taken_, frames), frames_sent_);
            if (state_->done() && frames_taken_ == frames_sent_) state_.reset();
        }
        TerminalCentre::Client& c = centre_.client(token_);
        c.refusals.erase(c.refusals.begin(), c.refusals.upper_bound(acked));
        if (!c.refusals.empty()) ack_due_ = true;       // those one frame could not hold
        return;
    }
    if (type != kAction) return;    // a newer window's
    const std::uint32_t epoch = r.u32();
    const std::uint64_t number = r.u64();
    const std::uint64_t acked = r.u64();
    TerminalAction a;
    const std::uint8_t kind = r.u8();
    a.terminal = r.u64();
    a.columns = r.u32();
    a.rows = r.u32();
    a.opener = r.str_at_most(kMaxToken);
    a.directory = r.str_at_most(kMaxText);
    a.input = r.bytes_at_most(kMaxTerminalInput);
    a.keep_seconds = r.u32();
    a.keep_most = r.u32();
    if (!r.ok() || epoch != centre_.epoch() || kind < 1 || kind > 5) {
        wipe(a.input);
        return;                     // another run's: the window learns of this run from its welcome
    }
    a.kind = static_cast<ActionKind>(kind);
    TerminalCentre::Client& c = centre_.client(token_);
    c.refusals.erase(c.refusals.begin(), c.refusals.upper_bound(acked));
    (void)centre_.apply(token_, number, a, owner_);
    wipe(a.input);
    ack_due_ = true;
}

TerminalServerLink::~TerminalServerLink() = default;

void TerminalServerLink::start_state() {
    ++state_number_;
    frames_sent_ = frames_taken_ = 0;
    state_ = std::make_unique<StateWriter>(whole_ ? std::vector<TerminalRef>() : std::move(sent_), centre_.views(),
                                           state_number_, whole_);
    sent_ = centre_.views();
    sent_revision_ = centre_.revision();
    whole_ = false;
}

void TerminalServerLink::send_state() {
    while (state_ && !state_->done() && out_.empty() && frames_sent_ < frames_taken_ + kFramesAhead) {
        queue(kState, state_->next(for_window()));
        ++frames_sent_;
        flush();
    }
}

// ---- The window's end ----

struct TerminalWindowLink::Staging {
    std::uint64_t number = 0;
    bool whole = false;
    std::vector<TerminalRef> done;
    std::shared_ptr<TerminalView> open;     // the terminal whose rows are coming
    std::shared_ptr<std::vector<LineRef>> history;  // and its history so far
};

TerminalWindowLink::TerminalWindowLink(sync::ChannelTransport& transport, std::string token)
    : transport_(transport), token_(token.empty() ? random_token() : std::move(token)) {}

TerminalWindowLink::~TerminalWindowLink() {
    for (Out& o : outbox_) wipe(o.action.input);
}

void TerminalWindowLink::link_up() {
    hello_due_ = true;
    linked_ = false;
    current_ = false;
    broken_ = mute_ = false;
    rx_.clear();
    staging_.reset();
    state_ack_due_ = state_frames_ = 0;
}

bool TerminalWindowLink::send(std::uint8_t type, const Bytes& body) {
    Bytes f = frame(type, body);
    const bool ok = transport_.send(kChannelTerminals, f.data(), f.size()).is_ok();
    wipe_bytes(f);
    return ok;
}

void TerminalWindowLink::say_hello() {
    Writer w;
    w.str(token_);
    w.u32(epoch_);
    w.u64(acked_);
    if (send(kHello, w.out())) hello_due_ = false;
}

void TerminalWindowLink::tick() {
    receive_all(transport_, rx_);
    if (mute_) {
        rx_.clear();
        return;
    }
    std::size_t at = 0;
    for (;;) {
        std::uint8_t type = 0;
        ByteSpan body;
        std::size_t size = 0;
        const Popped got = next_frame(rx_, at, type, body, size);
        if (got == Popped::None) break;
        if (got == Popped::Bad || !take(type, body)) {
            const bool again = broken_;
            link_up();
            broken_ = true;
            mute_ = again;
            at = 0;
            break;
        }
        ++taken_;
        at += size;
    }
    if (at != 0) erase_front(rx_, at);
    if (mute_) return;
    if (hello_due_) say_hello();
    if (!linked_) return;
    if (!served_) {
        for (Out& o : outbox_) {
            wipe(o.action.input);
            refusals_.push_back({o.action.kind, o.action.terminal, o.action.opener, kNotServed});
        }
        outbox_.clear();
        return;
    }
    if (state_ack_due_ != 0 || ack_due_) {
        Writer w;
        w.u64(state_ack_due_);
        w.u64(state_ack_due_ != 0 ? state_frames_ : 0);
        w.u64(acked_);
        if (send(kStateAck, w.out())) {
            state_ack_due_ = 0;
            ack_due_ = false;
        }
    }
    for (Out& o : outbox_) {
        if (o.sent) continue;
        Writer w;
        w.u32(epoch_);
        w.u64(o.number);
        w.u64(acked_);
        w.u8(static_cast<std::uint8_t>(o.action.kind));
        w.u64(o.action.terminal);
        w.u32(o.action.columns);
        w.u32(o.action.rows);
        w.str(o.action.opener);
        w.str(o.action.directory);
        w.bytes(o.action.input);
        w.u32(o.action.keep_seconds);
        w.u32(o.action.keep_most);
        const bool ok = send(kAction, w.out());
        wipe_bytes(w.out());
        if (!ok) break;             // the link is full: the rest goes later, in order
        o.sent = o.ever_sent = true;
    }
}

void TerminalWindowLink::add(TerminalAction action) {
    if (mute_) link_up();       // the person asks again: so does the window
    Out o;
    o.number = next_++;
    o.action = std::move(action);
    outbox_.push_back(std::move(o));
}

void TerminalWindowLink::create(const std::string& opener, const std::string& directory, std::uint32_t columns,
                                std::uint32_t rows) {
    TerminalAction a;
    a.kind = ActionKind::Create;
    a.opener = cut(opener, kMaxToken);
    a.directory = directory.size() <= kMaxText ? directory : std::string();
    a.columns = columns;
    a.rows = rows;
    add(std::move(a));
}

void TerminalWindowLink::input(TerminalId id, std::string_view bytes) {
    for (std::size_t at = 0; at < bytes.size(); at += kInputPiece) {
        TerminalAction a;
        a.kind = ActionKind::Input;
        a.terminal = id;
        const std::string_view piece = bytes.substr(at, kInputPiece);
        a.input.assign(piece.begin(), piece.end());
        add(std::move(a));
    }
}

void TerminalWindowLink::resize(TerminalId id, std::uint32_t columns, std::uint32_t rows) {
    TerminalAction a;
    a.kind = ActionKind::Resize;
    a.terminal = id;
    a.columns = columns;
    a.rows = rows;
    add(std::move(a));
}

void TerminalWindowLink::reopen(const std::string& opener) {
    TerminalAction a;
    a.kind = ActionKind::Reopen;
    a.opener = cut(opener, kMaxToken);
    add(std::move(a));
}

void TerminalWindowLink::close(TerminalId id, std::uint32_t keep_seconds, std::uint32_t keep_most) {
    TerminalAction a;
    a.kind = ActionKind::Close;
    a.terminal = id;
    a.keep_seconds = keep_seconds;
    a.keep_most = keep_most;
    add(std::move(a));
}

std::vector<TerminalRefusal> TerminalWindowLink::take_refusals() { return std::exchange(refusals_, {}); }

void TerminalWindowLink::welcome(std::uint32_t epoch, std::uint64_t applied, bool served) {
    if (epoch != epoch_) {
        // Another run of the server than the actions were sent to: those are never sent again. A create this window
        // had not sent yet is for whichever run it reaches; anything else names a terminal of the earlier one.
        std::deque<Out> kept;
        next_ = 1;
        for (Out& o : outbox_) {
            if (!o.ever_sent && o.action.kind == ActionKind::Create) {
                o.number = next_++;
                kept.push_back(std::move(o));
                continue;
            }
            wipe(o.action.input);
            refusals_.push_back({o.action.kind, o.action.terminal, o.action.opener, kRestarted});
        }
        outbox_ = std::move(kept);
        acked_ = 0;
        applied = 0;
        epoch_ = epoch;
    }
    if (served) {
        // Those the server has not applied are its next ones: that is what they are numbered already, unless this
        // window gave some up on a link that served it nothing.
        std::uint64_t next = applied;
        for (Out& o : outbox_) {
            if (o.number > applied) o.number = ++next;
        }
        next_ = next + 1;
    }
    for (Out& o : outbox_) o.sent = o.number <= applied;
    served_ = served;
    linked_ = true;
    current_ = false;
    staging_.reset();
    state_ack_due_ = state_frames_ = 0;     // what was to be said of a state was for the link before this hello
    ++revision_;
}

bool TerminalWindowLink::take(std::uint8_t type, ByteSpan body) {
    Reader r(body);
    if (type == kWelcome || type == kAck || type == kState) {
        // Meant for a window that was here before: not this one's.
        if (r.str_at_most(kMaxToken) != token_) return r.ok();
        body = body.subspan(body.size() - r.remaining(), r.remaining());
    }
    switch (type) {
        case kGreeting:
            // The server's link is a new one, whatever this window thought it was linked to.
            linked_ = false;
            hello_due_ = true;
            return true;
        case kWelcome: {
            const std::uint32_t epoch = r.u32();
            const std::uint64_t applied = r.u64();
            const bool served = r.u8() != 0;
            if (!r.ok() || epoch == 0) return false;
            welcome(epoch, applied, served);
            return true;
        }
        case kAck: {
            if (!linked_) return true;
            const std::uint64_t applied = r.u64();
            std::map<std::uint64_t, std::string> why;
            while (r.ok() && r.remaining() != 0) {
                const std::uint64_t number = r.u64();
                why[number] = r.str_at_most(kMaxWhy);
            }
            if (!r.ok()) return false;
            ack_due_ = ack_due_ || !why.empty();
            while (!outbox_.empty() && outbox_.front().number <= applied) {
                Out& o = outbox_.front();
                if (const auto it = why.find(o.number); it != why.end()) {
                    refusals_.push_back({o.action.kind, o.action.terminal, o.action.opener, it->second});
                }
                wipe(o.action.input);
                outbox_.pop_front();
            }
            acked_ = std::max(acked_, applied);
            return true;
        }
        case kState:
            return !linked_ || take_state(body);
        default:
            return true;    // a newer server's
    }
}

bool TerminalWindowLink::take_state(ByteSpan body) {
    Reader r(body);
    const std::uint64_t number = r.u64();
    const std::uint8_t flags = r.u8();
    if (!r.ok()) return false;
    if ((flags & kFirst) != 0) {
        staging_ = std::make_unique<Staging>();
        staging_->number = number;
        staging_->whole = (flags & kWhole) != 0;
        if (!staging_->whole && !current_) return false;
    }
    if (!staging_ || staging_->number != number) return false;
    if ((flags & kFirst) != 0) state_frames_ = 0;
    ++state_frames_;
    state_ack_due_ = number;
    Staging& s = *staging_;
    const auto close_open = [&] {
        if (!s.open) return;
        // A history nothing was added to or taken from stays the same one, so that the next compare is quick.
        if (!s.open->history || s.history->size() != s.open->history->size()) s.open->history = std::move(s.history);
        s.history.reset();
        s.done.push_back(std::move(s.open));
        s.open.reset();
    };
    const auto rises = [&](TerminalId id) { return s.done.empty() ? id != 0 : s.done.back()->id < id; };
    static const LineRef empty = std::make_shared<const std::string>();
    for (;;) {
        const std::uint8_t item = r.u8();
        if (!r.ok()) return false;
        if (item == kItemEnd) break;
        if (item == kItemRow) {
            const std::uint32_t row = r.u32();
            std::string text = r.str_at_most(kMaxRow);
            if (!r.ok() || !s.open || row >= s.open->rows) return false;
            s.open->lines[row] = std::make_shared<const std::string>(std::move(text));
            continue;
        }
        if (item == kItemHistory) {
            std::string text = r.str_at_most(kMaxRow);
            if (!r.ok() || !s.open || s.history->size() >= kMaxTerminalHistory) return false;
            s.history->push_back(std::make_shared<const std::string>(std::move(text)));
            continue;
        }
        close_open();
        const TerminalId id = r.u64();
        if (!r.ok() || !rises(id) || epoch_of(id) != epoch_) return false;
        const TerminalRef* had = s.whole ? nullptr : find_view(held_, id);
        if (item == kItemKeep) {
            if (had == nullptr) return false;
            s.done.push_back(*had);
            continue;
        }
        if (item != kItemTerminal) return false;
        auto v = std::make_shared<TerminalView>();
        v->id = id;
        v->opener = r.str_at_most(kMaxToken);
        v->title = r.str_at_most(kMaxText);
        v->directory = r.str_at_most(kMaxText);
        v->columns = r.u32();
        v->rows = r.u32();
        v->cursor_column = r.u32();
        v->cursor_row = r.u32();
        v->cursor_hidden = r.u8() != 0;
        v->modes = r.str_at_most(kMaxText);
        v->ended = r.str_at_most(kMaxText);
        const bool rows_too = r.u8() != 0;
        v->alternate = r.u8() != 0;
        v->history_first = r.u64();
        const std::uint64_t common = r.u64();
        std::vector<std::uint32_t> modes;
        if (!r.ok() || v->columns == 0 || v->columns > kMaxTerminalColumns || v->rows == 0 ||
            v->rows > kMaxTerminalRows || !parse_modes(v->modes, modes)) {
            return false;
        }
        if (rows_too) {
            v->lines.assign(v->rows, empty);
        } else {
            if (had == nullptr || (*had)->lines.size() != v->rows) return false;
            v->lines = (*had)->lines;
        }
        if (common < v->history_first ||
            (common > v->history_first &&
             (had == nullptr || (*had)->history_first > v->history_first || common > (*had)->history_end()))) {
            return false;
        }
        s.history = std::make_shared<std::vector<LineRef>>();
        if (common > v->history_first) {
            const auto begin = (*had)->history->begin();
            s.history->assign(begin + static_cast<std::ptrdiff_t>(v->history_first - (*had)->history_first),
                              begin + static_cast<std::ptrdiff_t>(common - (*had)->history_first));
            if ((*had)->history_first == v->history_first && common == (*had)->history_end()) v->history = (*had)->history;
        }
        s.open = std::move(v);
    }
    if (r.remaining() != 0) return false;
    if ((flags & kLast) == 0) return true;
    close_open();
    held_ = std::move(s.done);
    staging_.reset();
    current_ = true;
    broken_ = false;
    ++revision_;
    return true;
}

}  // namespace nexus::app::terminals
