#include "private_link.h"

#include "nexus/vault/crypto.h"

#include <algorithm>
#include <cstring>

namespace nexus::app::signin {

namespace {

namespace vc = nexus::app::vault::crypto;

constexpr std::uint8_t kVersion = 2;
constexpr std::uint8_t kMagic[4] = {'N', 'X', 'P', 'V'};
constexpr std::size_t kHeadBytes = 4 + 1 + 4;
constexpr std::size_t kNonceBytes = 16;
// The longest body each end has to read: the window's is a state, the server's an action or the exchange's ciphertext.
constexpr std::size_t kMaxDown = kPrivateStateBytes + vc::kTagBytes;
constexpr std::size_t kMaxUp = std::max(kPrivateActionBytes, vc::kMlKem768CtBytes) + vc::kTagBytes;
// One write at most: far under what the link takes in one (core/link/link.h tx_queue_limit).
constexpr std::size_t kWriteBytes = 32 * 1024;

void append(std::vector<std::uint8_t>& to, const std::uint8_t* data, std::size_t size) {
    to.insert(to.end(), data, data + size);
}

// The two ways' keys from the shared secret, bound to every byte of the exchange.
bool derive(const vault::SecretBytes& shared, const std::vector<std::uint8_t>& transcript, PrivateSeal& up,
            PrivateSeal& down) {
    const std::array<std::uint8_t, 32> salt = vc::sha256(transcript.data(), transcript.size());
    vault::SecretBytes up_key(vc::kAeadKeyBytes);
    vault::SecretBytes down_key(vc::kAeadKeyBytes);
    constexpr char kUp[] = "nexus sync.private 1 window to server";
    constexpr char kDown[] = "nexus sync.private 1 server to window";
    if (!vc::hkdf_sha256(salt.data(), salt.size(), shared.data(), shared.size(), kUp, sizeof kUp - 1, up_key.data(),
                         up_key.size()) ||
        !vc::hkdf_sha256(salt.data(), salt.size(), shared.data(), shared.size(), kDown, sizeof kDown - 1,
                         down_key.data(), down_key.size())) {
        return false;
    }
    up = PrivateSeal(std::move(up_key));
    down = PrivateSeal(std::move(down_key));
    return true;
}

std::string new_token() {
    static constexpr char kAlphabet[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    std::string token;
    while (token.size() < 32) {
        std::uint8_t b[32];
        if (!vc::random_bytes(b, sizeof b)) return {};
        for (const std::uint8_t v : b) {
            // 248 = 4 * 62: the values past it are dropped, so each letter is as likely as any other.
            if (v < 248 && token.size() < 32) token.push_back(kAlphabet[v % 62]);
        }
    }
    return token;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------
// PrivateSeal

std::array<std::uint8_t, 12> PrivateSeal::next_nonce() {
    std::array<std::uint8_t, 12> n{};
    for (std::size_t i = 0; i < 8; ++i) n[4 + i] = static_cast<std::uint8_t>(count_ >> (8 * i));
    ++count_;
    return n;
}

bool PrivateSeal::seal(PrivateFrame type, const PrivateBytes& plain, std::vector<std::uint8_t>& out) {
    if (!ready()) return false;
    const std::uint8_t aad = static_cast<std::uint8_t>(type);
    const auto nonce = next_nonce();
    return vc::chacha20_poly1305_seal(key_.data(), nonce.data(), &aad, 1, plain.data(), plain.size(), out);
}

bool PrivateSeal::open(PrivateFrame type, const std::uint8_t* data, std::size_t size, vault::SecretBytes& plain) {
    if (!ready() || size < vc::kTagBytes) return false;
    const std::uint8_t aad = static_cast<std::uint8_t>(type);
    const auto nonce = next_nonce();
    return vc::chacha20_poly1305_open(key_.data(), nonce.data(), &aad, 1, data, size, plain);
}

// ---------------------------------------------------------------------------------------------------------------------
// PrivateFrames

void PrivateFrames::send(PrivateFrame type, const std::vector<std::uint8_t>& body) {
    append(out_, kMagic, sizeof kMagic);
    out_.push_back(static_cast<std::uint8_t>(type));
    const std::uint32_t n = static_cast<std::uint32_t>(body.size());
    for (std::size_t i = 0; i < 4; ++i) out_.push_back(static_cast<std::uint8_t>(n >> (8 * i)));
    append(out_, body.data(), body.size());
    flush();
}

void PrivateFrames::flush() {
    while (out_at_ < out_.size()) {
        const std::size_t n = std::min(kWriteBytes, out_.size() - out_at_);
        if (!transport_.send(kPrivateChannel, out_.data() + out_at_, n).is_ok()) return;    // again next tick
        out_at_ += n;
    }
    out_.clear();
    out_at_ = 0;
}

void PrivateFrames::read() {
    std::uint8_t scratch[16 * 1024];
    while (in_.size() - in_at_ <= max_body_ + kHeadBytes) {
        std::size_t got = 0;
        if (!transport_.receive(kPrivateChannel, scratch, sizeof scratch, got).is_ok() || got == 0) return;
        if (in_at_ > 0) {
            in_.erase(in_.begin(), in_.begin() + static_cast<std::ptrdiff_t>(in_at_));
            in_at_ = 0;
        }
        append(in_, scratch, got);
    }
}

bool PrivateFrames::next(PrivateFrame& type, std::vector<std::uint8_t>& body) {
    if (in_.size() - in_at_ < kHeadBytes) return false;
    const std::uint8_t* p = in_.data() + in_at_;
    std::uint32_t n = 0;
    for (std::size_t i = 0; i < 4; ++i) n |= static_cast<std::uint32_t>(p[5 + i]) << (8 * i);
    if (std::memcmp(p, kMagic, sizeof kMagic) != 0 || p[4] < static_cast<std::uint8_t>(PrivateFrame::Hello) ||
        p[4] > static_cast<std::uint8_t>(PrivateFrame::Answer) || n > max_body_) {
        // Not this channel's bytes: where a frame starts is lost, so all that was read goes.
        ++malformed_;
        in_.clear();
        in_at_ = 0;
        return false;
    }
    if (in_.size() - in_at_ < kHeadBytes + n) return false;
    type = static_cast<PrivateFrame>(p[4]);
    body.assign(p + kHeadBytes, p + kHeadBytes + n);
    in_at_ += kHeadBytes + n;
    if (in_at_ == in_.size()) {
        in_.clear();
        in_at_ = 0;
    }
    return true;
}

void PrivateFrames::clear() {
    in_.clear();
    in_at_ = 0;
    out_.clear();
    out_at_ = 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// PrivateServer

PrivateServer::PrivateServer(sync::ChannelTransport& transport, Hooks hooks)
    : frames_(transport, kMaxUp), hooks_(std::move(hooks)) {
    ask_open();
}

PrivateServer::~PrivateServer() { forget(); }

void PrivateServer::ask_open() { frames_.send(PrivateFrame::Hello, {kVersion}); }

void PrivateServer::forget() {
    held_.reset();
    up_ = PrivateSeal();
    down_ = PrivateSeal();
    dk_.clear();
    opened_.clear();
    transcript_.clear();
    last_num_ = 0;
    if (!window_.empty()) {
        const std::string gone = std::move(window_);
        window_.clear();
        if (hooks_.gone) hooks_.gone(gone);
    }
}

void PrivateServer::on_open(const std::vector<std::uint8_t>& body) {
    if (body.size() != 1 + kNonceBytes || body[0] != kVersion) {
        ++refused_;
        return;
    }
    forget();
    opened_ = body;     // its key is made at the end of the tick, for the newest alone
}

void PrivateServer::offer_key() {
    const std::vector<std::uint8_t> body = std::move(opened_);
    opened_.clear();
    std::vector<std::uint8_t> ek;
    ++keys_made_;
    if (!vc::mlkem768_keygen(ek, dk_)) {
        dk_.clear();
        ++refused_;
        return;
    }
    std::vector<std::uint8_t> key = body;   // the version and the window's nonce, so that it knows this answer is its
    append(key, ek.data(), ek.size());
    transcript_ = key;
    frames_.send(PrivateFrame::Key, key);
}

void PrivateServer::on_keyed(const std::vector<std::uint8_t>& body) {
    vault::SecretBytes shared;
    if (dk_.empty() || body.size() != vc::kMlKem768CtBytes ||
        !vc::mlkem768_decaps(dk_.data(), dk_.size(), body.data(), body.size(), shared)) {
        ++refused_;
        return;
    }
    dk_.clear();
    append(transcript_, body.data(), body.size());
    const bool made = derive(shared, transcript_, up_, down_);
    transcript_.clear();
    window_ = made ? new_token() : std::string();
    if (window_.empty()) {
        up_ = PrivateSeal();
        down_ = PrivateSeal();
        ++refused_;
        return;
    }
    dirty_ = true;
    if (hooks_.come) hooks_.come();
}

void PrivateServer::on_action(const std::vector<std::uint8_t>& body) {
    vault::SecretBytes plain;
    PrivateAction action;
    if (!up_.ready() || !up_.open(PrivateFrame::Action, body.data(), body.size(), plain)) {
        // Sealed for an exchange this server did not make (it is a new one), or not sealed by its window: nothing of it
        // is used, and the window is asked to begin again.
        ++refused_;
        forget();
        ask_open();
        return;
    }
    if (!decode_action(plain.data(), plain.size(), action) || action.num <= last_num_) {
        ++refused_;
        return;
    }
    last_num_ = action.num;
    if (asks_vault(action.kind) && !beat_) held_ = std::move(action);
    else answer(action);
}

void PrivateServer::answer(const PrivateAction& action) {
    if (asks_vault(action.kind)) beat_ = false;
    SecretValue reply;
    std::string code;
    if (asks_vault(action.kind)) code = hooks_.vault ? hooks_.vault(window_, action, reply) : std::string(kNoVault);
    else if (hooks_.act) code = hooks_.act(window_, action);
    if (reply.size() > kVaultValueBytes) code = kTooLarge;
    if (!code.empty()) reply.clear();
    PrivateBytes said(8 + 4 + code.size() + 4 + reply.size());
    said.u64(action.num);
    said.text(code);
    said.text(reply.bytes());
    std::vector<std::uint8_t> sealed;
    if (down_.seal(PrivateFrame::Answer, said, sealed)) frames_.send(PrivateFrame::Answer, sealed);
}

void PrivateServer::tick() {
    frames_.flush();
    if (held_ && beat_ && !frames_.sending()) {
        const PrivateAction action = std::move(*held_);
        held_.reset();
        answer(action);
    }
    if (!frames_.sending() && !held_) frames_.read();
    PrivateFrame type = PrivateFrame::Hello;
    std::vector<std::uint8_t> body;
    // Nothing more of the window's is taken while it has not taken what it was sent.
    while (!frames_.sending() && !held_ && frames_.next(type, body)) {
        switch (type) {
            case PrivateFrame::Open: on_open(body); break;
            case PrivateFrame::Keyed: on_keyed(body); break;
            case PrivateFrame::Action: on_action(body); break;
            case PrivateFrame::Hello:
            case PrivateFrame::Key:
            case PrivateFrame::State:
            case PrivateFrame::Answer: ++refused_; break;
        }
    }
    if (!opened_.empty() && !frames_.sending()) offer_key();
    // One state at a time: while the link has not taken the last, a newer one replaces nothing, it waits and is made
    // when there is room, from what is so then.
    if (!dirty_ || !down_.ready() || frames_.sending()) return;
    dirty_ = false;
    const PrivateBytes plain = encode_state(hooks_.state ? hooks_.state(window_) : PrivateState{});
    std::vector<std::uint8_t> sealed;
    if (plain.size() <= kPrivateStateBytes && down_.seal(PrivateFrame::State, plain, sealed)) {
        frames_.send(PrivateFrame::State, sealed);
    } else {
        ++refused_;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// PrivateWindow

PrivateWindow::PrivateWindow(sync::ChannelTransport& transport) : frames_(transport, kMaxDown) { open(); }

void PrivateWindow::open() {
    std::vector<std::uint8_t> body(1 + kNonceBytes, kVersion);
    if (!vc::random_bytes(body.data() + 1, kNonceBytes)) return;    // the server's next Hello tries again
    transcript_ = body;
    frames_.send(PrivateFrame::Open, body);
}

void PrivateWindow::restart() {
    up_ = PrivateSeal();
    down_ = PrivateSeal();
    transcript_.clear();
    state_ = PrivateState{};
    have_state_ = false;
    ++revision_;
    for (auto it = pending_.begin(); it != pending_.end();) {
        const PrivateActionKind kind = it->action.kind;
        if (kind == PrivateActionKind::SecretAnswer || kind == PrivateActionKind::SecretCancel ||
            resend_fault_) {
            it->sent = false;
            ++it;
        } else {
            if (!it->forgotten) answers_[it->action.num].code = kLinkLost;
            it = pending_.erase(it);
        }
    }
}

void PrivateWindow::lost() {
    frames_.clear();
    restart();
    open();
}

void PrivateWindow::on_key(const std::vector<std::uint8_t>& body) {
    // Only the answer to this window's last Open: its nonce says so.
    if (transcript_.size() != 1 + kNonceBytes || body.size() != transcript_.size() + vc::kMlKem768EkBytes ||
        !std::equal(transcript_.begin(), transcript_.end(), body.begin())) {
        return;
    }
    const std::uint8_t* ek = body.data() + transcript_.size();
    std::vector<std::uint8_t> ct;
    vault::SecretBytes shared;
    if (!vc::mlkem768_validate_ek(ek, vc::kMlKem768EkBytes) ||
        !vc::mlkem768_encaps(ek, vc::kMlKem768EkBytes, ct, shared)) {
        return;
    }
    transcript_ = body;
    append(transcript_, ct.data(), ct.size());
    const bool made = derive(shared, transcript_, up_, down_);
    transcript_.clear();
    if (!made) return;
    frames_.send(PrivateFrame::Keyed, ct);
}

void PrivateWindow::on_state(const std::vector<std::uint8_t>& body) {
    vault::SecretBytes plain;
    PrivateState next;
    if (!down_.open(PrivateFrame::State, body.data(), body.size(), plain) ||
        !decode_state(plain.data(), plain.size(), next)) {
        lost();     // the two ends no longer agree: begin again
        return;
    }
    state_ = std::move(next);
    have_state_ = true;
    ++revision_;
}

namespace {

// An answer's three parts, `code` and `value` still in `plain`; false for one that is not whole, or has more.
bool read_answer(const vault::SecretBytes& plain, std::uint64_t& num, std::string_view& code, std::string_view& value) {
    const std::string_view all = plain.view_utf8();
    const auto number = [&](std::size_t at, std::size_t bytes) {
        std::uint64_t v = 0;
        for (std::size_t i = 0; i < bytes; ++i) v |= static_cast<std::uint64_t>(static_cast<unsigned char>(all[at + i])) << (8 * i);
        return v;
    };
    if (all.size() < 16) return false;
    num = number(0, 8);
    const std::uint64_t codes = number(8, 4);
    if (codes > all.size() - 16) return false;
    code = all.substr(12, static_cast<std::size_t>(codes));
    const std::size_t at = 12 + code.size();
    if (number(at, 4) != all.size() - at - 4) return false;
    value = all.substr(at + 4);
    return true;
}

}  // namespace

void PrivateWindow::on_answer(const std::vector<std::uint8_t>& body) {
    vault::SecretBytes plain;
    std::uint64_t num = 0;
    std::string_view code, value;
    if (!down_.open(PrivateFrame::Answer, body.data(), body.size(), plain) || !read_answer(plain, num, code, value)) {
        lost();
        return;
    }
    const auto it = std::find_if(pending_.begin(), pending_.end(),
                                 [&](const Pending& p) { return p.action.num == num; });
    if (it == pending_.end()) return;
    const bool forgotten = it->forgotten;
    pending_.erase(it);     // the value goes with it, wiped
    if (!forgotten) answers_[num] = Said{std::string(code), SecretValue(value)};
}

std::uint64_t PrivateWindow::send(PrivateAction action) {
    action.num = ++next_num_;
    if (action.account.size() > kPrivateNameBytes || action.ai.size() > kPrivateNameBytes || action.name.size() > kPrivateNameBytes ||
        action.secret.size() > kVaultValueBytes) {
        answers_[next_num_].code = kTooLarge;
        return next_num_;
    }
    pending_.push_back(Pending{std::move(action), false, false});
    send_pending();
    return next_num_;
}

void PrivateWindow::send_pending() {
    if (!have_state_) return;   // the server has said who this window is: the exchange is whole
    for (Pending& p : pending_) {
        if (p.sent) continue;
        std::vector<std::uint8_t> sealed;
        if (!up_.seal(PrivateFrame::Action, encode_action(p.action), sealed)) return;
        frames_.send(PrivateFrame::Action, sealed);
        p.sent = true;
    }
}

void PrivateWindow::forget(std::uint64_t num) {
    answers_.erase(num);
    for (Pending& p : pending_) {
        if (p.action.num != num) continue;
        p.forgotten = true;
        p.action.secret.clear();
    }
}

std::optional<std::string> PrivateWindow::take_answer(std::uint64_t num, SecretValue* value) {
    const auto it = answers_.find(num);
    if (it == answers_.end()) return std::nullopt;
    std::string out = std::move(it->second.code);
    if (value != nullptr) *value = std::move(it->second.value);
    answers_.erase(it);
    return out;
}

void PrivateWindow::tick() {
    frames_.flush();
    frames_.read();
    PrivateFrame type = PrivateFrame::Hello;
    std::vector<std::uint8_t> body;
    while (frames_.next(type, body)) {
        switch (type) {
            case PrivateFrame::Hello:
                // The server began anew. An Open already on its way answers it too; a second one is only a new exchange.
                restart();
                open();
                break;
            case PrivateFrame::Key: on_key(body); break;
            case PrivateFrame::State: if (down_.ready()) on_state(body); break;
            case PrivateFrame::Answer: if (down_.ready()) on_answer(body); break;
            case PrivateFrame::Open:
            case PrivateFrame::Keyed:
            case PrivateFrame::Action: break;
        }
    }
    send_pending();
}

}  // namespace nexus::app::signin
