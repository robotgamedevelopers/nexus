#include "v1_parsers.h"
#include "v1_json.h"

#include "../store/codec.h"
#include "../store/fs.h"
#include "../vault/include/nexus/vault/compat.h"
#include "../../core/crypto/pq_sign.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>

#if !defined(_WIN32)
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace nexus::app::migration {

namespace fs = std::filesystem;

std::string sha256_hex_of(const void* data, std::size_t len) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    static const std::uint8_t kEmpty = 0;
    const auto digest = nexus::core::crypto::sha256(len == 0 ? &kEmpty : bytes, len);
    return nexus::core::crypto::bytes_to_hex(digest.data(), digest.size());
}

namespace {

constexpr std::uint32_t kNxsnMagic = 0x4E53584Eu; // "NXSN"
constexpr std::uint32_t kNxsnFileFormat = 1u;
constexpr std::size_t kV1RecordHdr = 16u;
constexpr std::size_t kV1SnapHdr = 24u;
constexpr std::uint8_t kV1RecFormat = 3u;
constexpr std::uint8_t kV1RecReader = 3u;
constexpr std::uint8_t kV1SnapFormat = 4u;
constexpr std::uint8_t kV1SnapReader = 4u;

constexpr std::uint8_t kTagSessionAccount = 0xA1u;
constexpr std::uint8_t kTagAutoAccount = 0xA2u;
constexpr std::uint8_t kTagContinuation = 0xA3u;
constexpr std::uint8_t kTagSessionGoal = 0xA4u;
constexpr std::uint8_t kTagSessionClosed = 0xA5u;
constexpr std::uint8_t kTagWorking = 0xA6u;
constexpr std::uint8_t kTagGoalCommands = 0xA7u;
constexpr std::uint8_t kTagQueuedGoals = 0xA8u;
constexpr std::uint8_t kTagSessionNames = 0xA9u;
constexpr std::uint8_t kTagTurnMail = 0xAAu;
constexpr std::uint8_t kTagSessionClean = 0xABu;
constexpr std::uint8_t kTagSessionArchived = 0xACu;
constexpr std::uint8_t kTagEndedWork = 0xAEu;

void put_u32_le(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

void put_u64_le(std::uint8_t* p, std::uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu);
    }
}

std::uint32_t get_u32_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t get_u64_le(const std::uint8_t* p) noexcept {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    }
    return v;
}

std::uint32_t v1_crc(const std::uint8_t* data, std::size_t len, std::uint32_t seed = 0) noexcept {
    return nexus::app::store::crc32c(nexus::app::store::ByteSpan(data, len), seed);
}

bool no_nul_valid_utf8(std::string_view s) noexcept {
    return s.find('\0') == std::string_view::npos && is_valid_utf8(s);
}

bool no_ctrl_valid_utf8(std::string_view s) noexcept {
    for (unsigned char c : s) {
        if (c < 0x20u || c == 0x7fu) return false;
    }
    return is_valid_utf8(s);
}

bool valid_session_info_strings(const V1SessionInfo& info) noexcept {
    return no_ctrl_valid_utf8(info.ai_name) && no_ctrl_valid_utf8(info.harness) &&
           no_ctrl_valid_utf8(info.account) && no_ctrl_valid_utf8(info.model) &&
           no_ctrl_valid_utf8(info.effort) && no_ctrl_valid_utf8(info.instance) &&
           no_nul_valid_utf8(info.name) && no_nul_valid_utf8(info.goal);
}

class V1BinWriter {
public:
    void u8(std::uint8_t v) { out_.push_back(v); }
    void u32(std::uint32_t v) {
        std::uint8_t b[4];
        put_u32_le(b, v);
        out_.insert(out_.end(), b, b + 4);
    }
    void u64(std::uint64_t v) {
        std::uint8_t b[8];
        put_u64_le(b, v);
        out_.insert(out_.end(), b, b + 8);
    }
    void bytes(const std::vector<std::uint8_t>& v) {
        u32(static_cast<std::uint32_t>(v.size()));
        out_.insert(out_.end(), v.begin(), v.end());
    }
    void str(std::string_view s) {
        u32(static_cast<std::uint32_t>(s.size()));
        out_.insert(out_.end(),
                    reinterpret_cast<const std::uint8_t*>(s.data()),
                    reinterpret_cast<const std::uint8_t*>(s.data()) + s.size());
    }
    std::vector<std::uint8_t>& out() noexcept { return out_; }

private:
    std::vector<std::uint8_t> out_;
};

class V1BinReader {
public:
    V1BinReader(const std::uint8_t* data, std::size_t len) noexcept : data_(data), len_(len) {}

    std::size_t remaining() const noexcept { return ok_ && pos_ <= len_ ? (len_ - pos_) : 0; }
    bool ok() const noexcept { return ok_; }
    bool done() const noexcept { return pos_ == len_; }

    std::uint8_t u8() noexcept {
        if (!take(1)) return 0;
        return data_[pos_ - 1];
    }
    std::uint32_t u32() noexcept {
        if (!take(4)) return 0;
        return get_u32_le(data_ + pos_ - 4);
    }
    std::uint64_t u64() noexcept {
        if (!take(8)) return 0;
        return get_u64_le(data_ + pos_ - 8);
    }
    std::vector<std::uint8_t> bytes() {
        const std::uint32_t n = u32();
        if (!take(n)) return {};
        return std::vector<std::uint8_t>(data_ + pos_ - n, data_ + pos_);
    }
    std::string str() {
        const std::uint32_t n = u32();
        if (!take(n)) return {};
        return std::string(reinterpret_cast<const char*>(data_ + pos_ - n), n);
    }

private:
    bool take(std::size_t n) noexcept {
        if (!ok_ || n > len_ - pos_) {
            ok_ = false;
            pos_ = len_;
            return false;
        }
        pos_ += n;
        return true;
    }

    const std::uint8_t* data_ = nullptr;
    std::size_t len_ = 0;
    std::size_t pos_ = 0;
    bool ok_ = true;
};

void put_v1_entry(V1BinWriter& w, const V1Entry& e) {
    V1BinWriter frame;
    frame.u8(e.kind);
    frame.u8(e.closed ? 1u : 0u);
    frame.str(e.text);
    if (e.kind == 2 && (e.account_email_end != 0 || e.detail_start != 0 || e.answer || e.compaction)) {
        frame.u32(e.account_email_end);
        if (e.detail_start != 0 || e.answer || e.compaction) frame.u32(e.detail_start);
        if (e.answer || e.compaction) frame.u8(e.answer ? 1u : 0u);
        if (e.compaction) frame.u8(1u);
    } else if (e.kind == 5 && (!e.bus_prompt.empty() || e.peer)) {
        frame.str(e.bus_prompt);
        if (e.peer) frame.u8(1u);
    } else if (e.kind == 1 && (e.continues || e.peer)) {
        frame.u8(e.continues ? 1u : 0u);
        if (e.peer) frame.u8(1u);
    } else if (e.kind == 3 && e.peer) {
        frame.u8(1u);
    }
    w.bytes(frame.out());
}

bool get_v1_entry(V1BinReader& r, bool framed, V1Entry& e) {
    if (!framed) {
        e.kind = r.u8();
        const std::uint8_t cl = r.u8();
        e.text = r.str();
        e.closed = (cl == 1u);
        return r.ok() && cl <= 1u && e.kind < 3u;
    }
    const auto buf = r.bytes();
    if (!r.ok()) return false;
    V1BinReader in(buf.data(), buf.size());
    e.kind = in.u8();
    const std::uint8_t cl = in.u8();
    e.text = in.str();
    e.closed = (cl == 1u);
    if (e.kind == 2 && in.ok() && !in.done()) {
        e.account_email_end = in.u32();
        if (in.ok() && !in.done()) e.detail_start = in.u32();
        if (in.ok() && !in.done()) e.answer = (in.u8() == 1u);
        if (in.ok() && !in.done()) e.compaction = (in.u8() == 1u);
    } else if (e.kind == 5 && in.ok() && !in.done()) {
        e.bus_prompt = in.str();
        if (in.ok() && !in.done()) e.peer = (in.u8() == 1u);
    } else if (e.kind == 1 && in.ok() && !in.done()) {
        e.continues = (in.u8() == 1u);
        if (in.ok() && !in.done()) e.peer = (in.u8() == 1u);
    } else if (e.kind == 3 && in.ok() && !in.done()) {
        e.peer = (in.u8() == 1u);
    }
    return in.ok() && cl <= 1u;
}

void put_v1_driver_base(V1BinWriter& w, const V1DriverState& d) {
    w.u64(d.next_turn);
    w.u64(d.open_turn);
    w.str(d.session);
    w.u32(static_cast<std::uint32_t>(d.waiting.size()));
    for (const std::string& p : d.waiting) w.str(p);
}

bool get_v1_driver_base(V1BinReader& r, V1DriverState& d) {
    d.next_turn = r.u64();
    d.open_turn = r.u64();
    d.session = r.str();
    d.waiting.clear();
    const std::uint32_t n = r.u32();
    if (!r.ok() || n > r.remaining() / 4u) return false;
    for (std::uint32_t i = 0; i < n && r.ok(); ++i) d.waiting.push_back(r.str());
    return r.ok();
}

void put_v1_info_base(V1BinWriter& w, const V1SessionInfo& i) {
    w.str(i.ai_name);
    w.str(i.harness);
    w.str(i.account);
    w.str(i.model);
    w.str(i.effort);
}

void get_v1_info_base(V1BinReader& r, V1SessionInfo& i) {
    i.ai_name = r.str();
    i.harness = r.str();
    i.account = r.str();
    i.model = r.str();
    i.effort = r.str();
}

void put_v1_driver_tail(V1BinWriter& w, const V1DriverState& d) {
    w.u8(d.summary ? 1u : 0u);
    w.str(d.session_dir);
}

bool get_v1_driver_tail(V1BinReader& r, V1DriverState& d) {
    d.summary = false;
    d.session_dir.clear();
    if (r.done()) return true;
    const std::uint8_t s = r.u8();
    d.summary = (s == 1u);
    d.session_dir = r.str();
    return r.ok() && s <= 1u;
}

void put_v1_session_account(V1BinWriter& w, const V1DriverState& d) {
    if (d.session_account.has_value()) {
        w.u8(kTagSessionAccount);
        w.str(*d.session_account);
    }
}

void get_v1_session_account(V1BinReader& r, V1DriverState& d) {
    if (!r.done()) {
        V1BinReader ext = r;
        if (ext.u8() == kTagSessionAccount) {
            d.session_account = ext.str();
            r = ext;
        }
    }
}

void put_v1_continuation(V1BinWriter& w, const V1DriverState& d) {
    if (d.continuation_prompt.empty()) return;
    w.u8(kTagContinuation);
    w.str(d.continuation_prompt);
    w.u32(static_cast<std::uint32_t>(d.exhausted_accounts.size()));
    for (const auto& a : d.exhausted_accounts) w.str(a);
    w.u8(d.model_limit_pending ? 1u : 0u);
}

bool get_v1_continuation(V1BinReader& r, V1DriverState& d) {
    V1BinReader ext = r;
    if (r.done() || ext.u8() != kTagContinuation) return true;
    d.continuation_prompt = ext.str();
    const std::uint32_t n = ext.u32();
    if (!ext.ok() || n > ext.remaining() / 4u) return false;
    for (std::uint32_t i = 0; i < n && ext.ok(); ++i) d.exhausted_accounts.push_back(ext.str());
    d.model_limit_pending = (ext.u8() != 0u);
    r = ext;
    return r.ok();
}

void put_v1_working(V1BinWriter& w, const V1DriverState& d) {
    if (d.working) w.u8(kTagWorking);
}

void get_v1_working(V1BinReader& r, V1DriverState& d) {
    V1BinReader ext = r;
    if (!r.done() && ext.u8() == kTagWorking) {
        d.working = true;
        r = ext;
    }
}

void put_v1_goals(V1BinWriter& w, const V1DriverState& d) {
    if (d.waiting_goals.empty() && !d.goal_turn && d.queued_goals.empty()) return;
    w.u8(kTagGoalCommands);
    w.u8(d.goal_turn ? 1u : 0u);
    w.u32(static_cast<std::uint32_t>(d.waiting_goals.size()));
    for (auto pos : d.waiting_goals) w.u32(static_cast<std::uint32_t>(pos));
    if (!d.queued_goals.empty()) {
        w.u8(kTagQueuedGoals);
        w.u32(static_cast<std::uint32_t>(d.queued_goals.size()));
        for (auto pos : d.queued_goals) w.u32(static_cast<std::uint32_t>(pos));
    }
}

bool get_v1_goals(V1BinReader& r, V1DriverState& d) {
    V1BinReader ext = r;
    if (r.done() || ext.u8() != kTagGoalCommands) return true;
    const std::uint8_t turn = ext.u8();
    const std::uint32_t cnt = ext.u32();
    if (!ext.ok() || turn > 1u || cnt > d.waiting.size() || cnt > ext.remaining() / 4u) return false;
    d.goal_turn = (turn != 0u);
    for (std::uint32_t i = 0; i < cnt; ++i) {
        const std::uint32_t pos = ext.u32();
        if (pos >= d.waiting.size() || (i > 0 && pos <= d.waiting_goals.back())) return false;
        d.waiting_goals.push_back(pos);
    }
    r = ext;
    if (!r.ok() || ext.done() || ext.u8() != kTagQueuedGoals) return r.ok();
    const std::uint32_t qcnt = ext.u32();
    if (!ext.ok() || qcnt > ext.remaining() / 4u) return false;
    for (std::uint32_t i = 0; i < qcnt && ext.ok(); ++i) {
        const std::uint32_t pos = ext.u32();
        if (i > 0 && pos <= d.queued_goals.back()) return false;
        d.queued_goals.push_back(pos);
    }
    r = ext;
    return r.ok();
}

void put_v1_turn_mail(V1BinWriter& w, const V1DriverState& d) {
    if (d.turn_mail.empty()) return;
    w.u8(kTagTurnMail);
    w.u32(static_cast<std::uint32_t>(d.turn_mail.size()));
    for (const auto& id : d.turn_mail) w.str(id);
}

bool get_v1_turn_mail(V1BinReader& r, V1DriverState& d) {
    V1BinReader ext = r;
    if (r.done() || ext.u8() != kTagTurnMail) return true;
    const std::uint32_t cnt = ext.u32();
    if (!ext.ok() || cnt > ext.remaining() / 4u) return false;
    for (std::uint32_t i = 0; i < cnt && ext.ok(); ++i) d.turn_mail.push_back(ext.str());
    r = ext;
    return r.ok();
}

void put_v1_ended_work(V1BinWriter& w, const V1DriverState& d) {
    if (!d.driver_live && d.ended_work.empty() && d.ended_work_id == 0 &&
        d.ended_work_turn == 0 && d.ended_work_repeat == 0 && d.ended_work_later.empty()) {
        return;
    }
    w.u8(kTagEndedWork);
    w.u8(d.driver_live ? 1u : 0u);
    w.u32(static_cast<std::uint32_t>(d.ended_work.size()));
    for (const auto& l : d.ended_work) w.str(l);
    w.u64(d.ended_work_id);
    w.u64(d.ended_work_turn);
    w.u8(d.ended_work_repeat);
    w.u32(static_cast<std::uint32_t>(d.ended_work_later.size()));
    for (const auto& l : d.ended_work_later) w.str(l);
}

bool get_v1_ended_work(V1BinReader& r, V1DriverState& d) {
    V1BinReader ext = r;
    if (r.done() || ext.u8() != kTagEndedWork) return true;
    const std::uint8_t live = ext.u8();
    if (live > 1u) return false;
    d.driver_live = (live != 0u);
    const std::uint32_t cnt = ext.u32();
    if (!ext.ok() || cnt > ext.remaining() / 4u) return false;
    for (std::uint32_t i = 0; i < cnt && ext.ok(); ++i) d.ended_work.push_back(ext.str());
    d.ended_work_id = ext.u64();
    d.ended_work_turn = ext.u64();
    d.ended_work_repeat = ext.u8();
    if (d.ended_work_repeat > 2u) return false;
    const std::uint32_t later = ext.u32();
    if (!ext.ok() || later > ext.remaining() / 4u) return false;
    for (std::uint32_t i = 0; i < later && ext.ok(); ++i) d.ended_work_later.push_back(ext.str());
    r = ext;
    return r.ok();
}

void put_v1_auto_account(V1BinWriter& w, const V1SessionInfo& i) {
    if (i.auto_account) w.u8(kTagAutoAccount);
}

void get_v1_auto_account(V1BinReader& r, V1SessionInfo& i) {
    V1BinReader ext = r;
    if (!r.done() && ext.u8() == kTagAutoAccount) {
        i.auto_account = true;
        r = ext;
    }
}

void put_v1_goal(V1BinWriter& w, const V1SessionInfo& i) {
    if (i.goal.empty()) return;
    w.u8(kTagSessionGoal);
    w.str(i.goal);
    w.u64(i.goal_next_ms);
}

void get_v1_goal(V1BinReader& r, V1SessionInfo& i) {
    V1BinReader ext = r;
    if (!r.done() && ext.u8() == kTagSessionGoal) {
        i.goal = ext.str();
        i.goal_next_ms = ext.u64();
        r = ext;
    }
}

void put_v1_closed(V1BinWriter& w, const V1SessionInfo& i) {
    if (i.closed) w.u8(kTagSessionClosed);
}

void get_v1_closed(V1BinReader& r, V1SessionInfo& i) {
    V1BinReader ext = r;
    if (!r.done() && ext.u8() == kTagSessionClosed) {
        i.closed = true;
        r = ext;
    }
}

void put_v1_names(V1BinWriter& w, const V1SessionInfo& i) {
    if (i.name.empty() && i.harness_name.empty() && i.prompt_name.empty()) return;
    w.u8(kTagSessionNames);
    w.str(i.name);
    w.str(i.harness_name);
    w.str(i.prompt_name);
}

void get_v1_names(V1BinReader& r, V1SessionInfo& i) {
    V1BinReader ext = r;
    if (!r.done() && ext.u8() == kTagSessionNames) {
        i.name = ext.str();
        i.harness_name = ext.str();
        i.prompt_name = ext.str();
        r = ext;
    }
}

void put_v1_clean(V1BinWriter& w, const V1SessionInfo& i) {
    if (i.clean) w.u8(kTagSessionClean);
}

void get_v1_clean(V1BinReader& r, V1SessionInfo& i) {
    V1BinReader ext = r;
    if (!r.done() && ext.u8() == kTagSessionClean) {
        i.clean = true;
        r = ext;
    }
}

void put_v1_archived(V1BinWriter& w, const V1SessionInfo& i) {
    if (!i.closed || !i.archived) return;
    w.u8(kTagSessionArchived);
    w.u64(i.archived_ms);
}

void get_v1_archived(V1BinReader& r, V1SessionInfo& i) {
    V1BinReader ext = r;
    if (!r.done() && ext.u8() == kTagSessionArchived) {
        i.archived_ms = ext.u64();
        i.archived = i.closed;
        if (!i.archived) i.archived_ms = 0;
        r = ext;
    }
}

constexpr bool keeps_clean(std::uint8_t kind) noexcept {
    return kind == 1u || kind == 2u || kind == 3u;
}

std::string hex_encode(std::string_view s) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        out.push_back(kHex[c >> 4]);
        out.push_back(kHex[c & 0x0Fu]);
    }
    return out;
}

std::optional<std::string> hex_decode(std::string_view s) {
    if (s.size() % 2 != 0) return std::nullopt;
    std::string out;
    out.reserve(s.size() / 2);
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < s.size(); i += 2) {
        const int hi = nib(s[i]);
        const int lo = nib(s[i + 1]);
        if (hi < 0 || lo < 0) return std::nullopt;
        out.push_back(static_cast<char>((hi << 4) | lo));
    }
    return out;
}

std::optional<std::uint64_t> parse_u64_strict(std::string_view s) noexcept {
    if (s.empty()) return std::nullopt;
    std::uint64_t v = 0;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size()) return std::nullopt;
    return v;
}

std::vector<std::string> split_sep(std::string_view s, char sep) {
    std::vector<std::string> out;
    std::size_t at = 0;
    for (;;) {
        const auto p = s.find(sep, at);
        if (p == std::string_view::npos) {
            out.emplace_back(s.substr(at));
            return out;
        }
        out.emplace_back(s.substr(at, p - at));
        at = p + 1;
    }
}

void demux_applied_map(V1StoreState& st) {
    st.ownerships.clear();
    st.latest_presence.clear();
    st.bus_receipts.clear();
    st.client_counters.clear();

    for (const auto& [key, count] : st.raw_applied) {
        if (key.rfind("nexus:own:", 0) == 0) {
            std::string_view rest(key.data() + 10, key.size() - 10);
            const auto c1 = rest.find(':');
            if (c1 == std::string_view::npos || c1 == 0) continue;
            const std::string ai(rest.substr(0, c1));
            rest.remove_prefix(c1 + 1);
            const auto c2 = rest.find(':');
            if (c2 == std::string_view::npos || c2 == 0) continue;
            const std::string id(rest.substr(0, c2));
            const auto decoded = hex_decode(rest.substr(c2 + 1));
            if (!decoded) continue;
            const auto f = split_sep(*decoded, '\x1f');
            if (f.size() != 5) continue;
            const auto sess = parse_u64_strict(f[0]);
            const auto since = parse_u64_strict(f[1]);
            const auto until = parse_u64_strict(f[2]);
            if (!sess || !since || !until) continue;
            st.ownerships.push_back(V1Ownership{
                ai, id, f[3], f[4], *since, *until, *sess, (count == 1u)
            });
        } else if (key.rfind("nexus:duty:", 0) == 0) {
            std::string_view rest(key.data() + 11, key.size() - 11);
            const auto c1 = rest.find(':');
            if (c1 == std::string_view::npos || c1 == 0) continue;
            const std::string ai(rest.substr(0, c1));
            rest.remove_prefix(c1 + 1);
            const auto c2 = rest.find(':');
            if (c2 == std::string_view::npos || c2 == 0) continue;
            const auto seq = parse_u64_strict(rest.substr(0, c2));
            const auto decoded = hex_decode(rest.substr(c2 + 1));
            if (!seq || !decoded) continue;
            const auto f = split_sep(*decoded, '\x1f');
            if (f.size() != 4) continue;
            const auto duty = parse_u64_strict(f[0]);
            const auto since = parse_u64_strict(f[1]);
            const auto until = parse_u64_strict(f[2]);
            if (!duty || *duty > 2u || !since || !until) continue;
            auto it = st.latest_presence.find(ai);
            if (it == st.latest_presence.end() || *seq >= it->second.seq) {
                st.latest_presence[ai] = V1Presence{
                    ai, *seq, static_cast<std::uint8_t>(*duty), *since, *until, f[3]
                };
            }
        } else if (key.rfind("nexus:", 0) == 0) {
            std::string rkind = "other";
            if (key.rfind("nexus:held:", 0) == 0) rkind = "held";
            else if (key.rfind("nexus:mail-again:", 0) == 0) rkind = "mail-again";
            else if (key.rfind("nexus:mail-returned:", 0) == 0) rkind = "mail-returned";
            else if (key.rfind("nexus:mail:", 0) == 0) rkind = "mail";
            else if (key.rfind("nexus:delivered:", 0) == 0) rkind = "delivered";
            else if (key.rfind("nexus:bus:in:", 0) == 0) rkind = "bus-in";
            else if (key.rfind("nexus:wake-failed:", 0) == 0) rkind = "wake-failed";
            st.bus_receipts.push_back(V1BusReceipt{std::move(rkind), key, count});
        } else {
            st.client_counters[key] = count;
        }
    }
}

} // namespace

std::vector<std::uint8_t> encode_v1_snapshot_payload(const V1StoreState& st) {
    V1BinWriter w;
    w.u8(kV1SnapFormat);
    w.u8(kV1SnapReader);
    w.u64(st.next_session == 0 ? 1u : st.next_session);
    w.u32(static_cast<std::uint32_t>(st.sessions.size()));
    for (const auto& [id, t] : st.sessions) {
        V1BinWriter frame;
        frame.u64(id);
        put_v1_info_base(frame, t.info);
        frame.u32(static_cast<std::uint32_t>(t.transcript.size()));
        for (const V1Entry& e : t.transcript) put_v1_entry(frame, e);
        frame.u32(static_cast<std::uint32_t>(t.queue.size()));
        for (const std::string& q : t.queue) frame.str(q);
        put_v1_driver_base(frame, t.driver);
        put_v1_driver_tail(frame, t.driver);
        frame.str(t.info.instance);
        put_v1_session_account(frame, t.driver);
        put_v1_continuation(frame, t.driver);
        put_v1_auto_account(frame, t.info);
        put_v1_goal(frame, t.info);
        put_v1_closed(frame, t.info);
        put_v1_working(frame, t.driver);
        put_v1_goals(frame, t.driver);
        put_v1_names(frame, t.info);
        put_v1_clean(frame, t.info);
        put_v1_turn_mail(frame, t.driver);
        put_v1_ended_work(frame, t.driver);
        put_v1_archived(frame, t.info);
        w.bytes(frame.out());
    }
    w.u32(static_cast<std::uint32_t>(st.raw_applied.size()));
    for (const auto& [client, num] : st.raw_applied) {
        w.str(client);
        w.u64(num);
    }
    return std::move(w.out());
}

std::vector<std::uint8_t> encode_v1_snapshot_file(std::uint64_t seq, const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> out(kV1SnapHdr + payload.size());
    put_u32_le(out.data(), kNxsnMagic);
    put_u32_le(out.data() + 4, kNxsnFileFormat);
    put_u64_le(out.data() + 8, seq);
    put_u32_le(out.data() + 16, static_cast<std::uint32_t>(payload.size()));
    if (!payload.empty()) {
        std::memcpy(out.data() + kV1SnapHdr, payload.data(), payload.size());
    }
    std::uint32_t crc = v1_crc(out.data(), 20);
    crc = v1_crc(out.data() + kV1SnapHdr, payload.size(), crc);
    put_u32_le(out.data() + 20, crc);
    return out;
}

std::vector<std::uint8_t> encode_v1_record_payload(std::uint64_t session_id,
                                                   const std::vector<V1Change>& changes,
                                                   std::string_view client,
                                                   std::uint64_t client_num) {
    V1BinWriter w;
    w.u8(kV1RecFormat);
    w.u8(kV1RecReader);
    w.u64(session_id);
    w.u32(static_cast<std::uint32_t>(changes.size()));
    for (const V1Change& c : changes) {
        w.u8(static_cast<std::uint8_t>(c.kind));
        V1BinWriter frame;
        switch (c.kind) {
            case V1Change::Kind::Append:
                put_v1_entry(frame, c.entry);
                break;
            case V1Change::Kind::Enqueue:
                frame.str(c.prompt);
                break;
            case V1Change::Kind::Dequeue:
                break;
            case V1Change::Kind::SetDriver:
                put_v1_driver_base(frame, c.driver);
                put_v1_driver_tail(frame, c.driver);
                put_v1_session_account(frame, c.driver);
                put_v1_continuation(frame, c.driver);
                put_v1_working(frame, c.driver);
                put_v1_goals(frame, c.driver);
                put_v1_turn_mail(frame, c.driver);
                put_v1_ended_work(frame, c.driver);
                break;
            case V1Change::Kind::SetInfo:
                put_v1_info_base(frame, c.info);
                frame.str(c.info.instance);
                put_v1_auto_account(frame, c.info);
                put_v1_goal(frame, c.info);
                put_v1_closed(frame, c.info);
                put_v1_names(frame, c.info);
                put_v1_clean(frame, c.info);
                put_v1_archived(frame, c.info);
                break;
        }
        w.bytes(frame.out());
    }
    w.str(client);
    w.u64(client_num);
    return std::move(w.out());
}

std::vector<std::uint8_t> encode_v1_log_record(std::uint64_t seq, const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> out(kV1RecordHdr + payload.size());
    put_u32_le(out.data(), static_cast<std::uint32_t>(payload.size()));
    put_u64_le(out.data() + 8, seq);
    if (!payload.empty()) {
        std::memcpy(out.data() + kV1RecordHdr, payload.data(), payload.size());
    }
    std::uint32_t crc = v1_crc(out.data(), 4);
    crc = v1_crc(out.data() + 8, out.size() - 8, crc);
    put_u32_le(out.data() + 4, crc);
    return out;
}

std::string encode_v1_own_key(std::string_view ai, const V1Ownership& own) {
    const std::string body = std::to_string(own.session) + '\x1f' +
                             std::to_string(own.since_ms) + '\x1f' +
                             std::to_string(own.until_ms) + '\x1f' +
                             own.what + '\x1f' + own.how_to_stop;
    return "nexus:own:" + std::string(ai) + ":" + own.id + ":" + hex_encode(body);
}

std::string encode_v1_duty_key(std::string_view ai, std::uint64_t seq, const V1Presence& pres) {
    char seq_buf[24];
    std::snprintf(seq_buf, sizeof(seq_buf), "%012llu", static_cast<unsigned long long>(seq));
    const std::string body = std::to_string(static_cast<unsigned>(pres.duty)) + '\x1f' +
                             std::to_string(pres.since_ms) + '\x1f' +
                             std::to_string(pres.until_ms) + '\x1f' +
                             pres.note;
    return "nexus:duty:" + std::string(ai) + ":" + seq_buf + ":" + hex_encode(body);
}

namespace {

bool replay_v1_snapshot_payload(const std::vector<std::uint8_t>& snap, V1StoreState& out, std::string& why) {
    V1BinReader r(snap.data(), snap.size());
    const std::uint8_t fmt = r.u8();
    if (!r.ok() || fmt == 0 || fmt > kV1SnapFormat) {
        why = "unsupported or zero snapshot format";
        return false;
    }
    const bool framed = (fmt >= 4u);
    if (framed) {
        const std::uint8_t reader = r.u8();
        if (!r.ok() || reader == 0 || reader > kV1SnapReader) {
            why = "snapshot requires newer reader format";
            return false;
        }
    }
    const bool by_session = (fmt >= 3u);
    if (by_session) {
        out.next_session = r.u64();
        if (!r.ok() || out.next_session == 0) {
            why = "snapshot has zero next_session";
            return false;
        }
    } else {
        out.next_session = 1;
    }

    const std::uint32_t count = r.u32();
    if (!r.ok() || count > r.remaining() / 4u) {
        why = "snapshot session count truncated";
        return false;
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        std::vector<std::uint8_t> frame_buf;
        if (framed) {
            frame_buf = r.bytes();
            if (!r.ok()) {
                why = "snapshot session frame truncated";
                return false;
            }
        }
        V1BinReader framed_in(frame_buf.data(), frame_buf.size());
        V1BinReader& in = framed ? framed_in : r;

        V1Session sess;
        if (by_session) {
            sess.id = in.u64();
            get_v1_info_base(in, sess.info);
            if (!in.ok() || sess.id == 0 || sess.id >= out.next_session ||
                out.sessions.find(sess.id) != out.sessions.end()) {
                why = "snapshot session id invalid or duplicate";
                return false;
            }
        } else {
            const std::string tab = in.str();
            if (!in.ok() || tab.empty()) {
                why = "legacy snapshot tab empty";
                return false;
            }
            if (!no_ctrl_valid_utf8(tab) || out.next_session == std::numeric_limits<std::uint64_t>::max()) {
                why = "legacy snapshot tab invalid or next_session overflow";
                return false;
            }
            sess.id = out.next_session++;
            sess.info.ai_name = tab;
            sess.info.harness = "claude";
        }

        const std::uint32_t entries = in.u32();
        if (!in.ok() || entries > in.remaining() / 4u) {
            why = "snapshot transcript count truncated";
            return false;
        }
        for (std::uint32_t k = 0; k < entries; ++k) {
            V1Entry e;
            if (!get_v1_entry(in, framed, e) || !no_nul_valid_utf8(e.text) ||
                !no_nul_valid_utf8(e.bus_prompt)) {
                why = "snapshot transcript entry corrupt";
                return false;
            }
            sess.transcript.push_back(std::move(e));
        }

        const std::uint32_t prompts = in.u32();
        if (!in.ok() || prompts > in.remaining() / 4u) {
            why = "snapshot prompt queue count truncated";
            return false;
        }
        for (std::uint32_t k = 0; k < prompts && in.ok(); ++k) {
            std::string qp = in.str();
            if (!no_nul_valid_utf8(qp)) {
                why = "snapshot queued prompt invalid UTF-8 or NUL";
                return false;
            }
            sess.queue.push_back(std::move(qp));
        }

        if (fmt != 1u && !get_v1_driver_base(in, sess.driver)) {
            why = "snapshot driver state corrupt";
            return false;
        }
        if (framed) {
            if (!get_v1_driver_tail(in, sess.driver)) {
                why = "snapshot driver tail corrupt";
                return false;
            }
            sess.info.instance = in.done() ? std::string() : in.str();
            get_v1_session_account(in, sess.driver);
            if (!get_v1_continuation(in, sess.driver)) { why = "corrupt 0xA3"; return false; }
            get_v1_auto_account(in, sess.info);
            get_v1_goal(in, sess.info);
            get_v1_closed(in, sess.info);
            get_v1_working(in, sess.driver);
            if (!get_v1_goals(in, sess.driver)) { why = "corrupt 0xA7/0xA8"; return false; }
            get_v1_names(in, sess.info);
            get_v1_clean(in, sess.info);
            if (!get_v1_turn_mail(in, sess.driver)) { why = "corrupt 0xAA"; return false; }
            if (!get_v1_ended_work(in, sess.driver)) { why = "corrupt 0xAE"; return false; }
            get_v1_archived(in, sess.info);
        }
        if (!in.ok() || !valid_session_info_strings(sess.info)) {
            why = "snapshot session frame truncated or invalid UTF-8/NUL";
            return false;
        }
        out.sessions.emplace(sess.id, std::move(sess));
    }

    const std::uint32_t clients = r.u32();
    if (!r.ok() || clients > r.remaining() / 12u) {
        why = "snapshot applied counter count truncated";
        return false;
    }
    for (std::uint32_t i = 0; i < clients; ++i) {
        std::string c = r.str();
        const std::uint64_t num = r.u64();
        if (!r.ok() || c.empty() || !no_ctrl_valid_utf8(c)) {
            why = "snapshot applied counter corrupt";
            return false;
        }
        out.raw_applied[std::move(c)] = num;
    }
    if (!r.ok() || (!framed && !r.done())) {
        why = "snapshot trailing bytes or truncated read";
        return false;
    }
    return true;
}

bool replay_v1_record_payload(const std::vector<std::uint8_t>& rec, V1StoreState& out, std::string& why) {
    V1BinReader r(rec.data(), rec.size());
    const std::uint8_t fmt = r.u8();
    if (!r.ok() || fmt == 0 || fmt > kV1RecFormat) {
        why = "unsupported record format";
        return false;
    }
    const bool framed = (fmt >= 3u);
    if (framed) {
        const std::uint8_t reader = r.u8();
        if (!r.ok() || reader == 0 || reader > kV1RecReader) {
            why = "record requires newer reader format";
            return false;
        }
    }
    std::uint64_t session_id = 0;
    std::string legacy_tab;
    if (fmt >= 2u) {
        session_id = r.u64();
    } else {
        legacy_tab = r.str();
    }
    const std::uint32_t n = r.u32();
    if (!r.ok() || n > r.remaining() / 2u) {
        why = "record change count truncated";
        return false;
    }

    std::vector<V1Change> changes;
    std::uint32_t skipped_changes = 0;
    for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
        const std::uint8_t kind = r.u8();
        std::vector<std::uint8_t> frame_buf;
        if (framed) {
            frame_buf = r.bytes();
            if (!r.ok()) { why = "record change frame truncated"; return false; }
        }
        V1BinReader framed_in(frame_buf.data(), frame_buf.size());
        V1BinReader& in = framed ? framed_in : r;

        V1Change c;
        if (kind == 1u) {
            c.kind = V1Change::Kind::Append;
            if (!get_v1_entry(in, framed, c.entry) || !no_nul_valid_utf8(c.entry.text) ||
                !no_nul_valid_utf8(c.entry.bus_prompt)) {
                why = "record entry corrupt";
                return false;
            }
        } else if (kind == 2u) {
            c.kind = V1Change::Kind::Enqueue;
            c.prompt = in.str();
            if (!no_nul_valid_utf8(c.prompt)) { why = "record prompt invalid UTF-8 or NUL"; return false; }
        } else if (kind == 4u) {
            c.kind = V1Change::Kind::Dequeue;
        } else if (kind == 3u) {
            c.kind = V1Change::Kind::SetDriver;
            if (!get_v1_driver_base(in, c.driver)) { why = "record driver corrupt"; return false; }
            if (framed) {
                if (!get_v1_driver_tail(in, c.driver)) { why = "record driver tail corrupt"; return false; }
                get_v1_session_account(in, c.driver);
                if (!get_v1_continuation(in, c.driver)) { why = "record 0xA3 corrupt"; return false; }
                get_v1_working(in, c.driver);
                if (!get_v1_goals(in, c.driver)) { why = "record 0xA7/0xA8 corrupt"; return false; }
                if (!get_v1_turn_mail(in, c.driver)) { why = "record 0xAA corrupt"; return false; }
                if (!get_v1_ended_work(in, c.driver)) { why = "record 0xAE corrupt"; return false; }
            }
        } else if (kind == 5u) {
            c.kind = V1Change::Kind::SetInfo;
            get_v1_info_base(in, c.info);
            if (framed) {
                c.info.instance = in.done() ? std::string() : in.str();
                get_v1_auto_account(in, c.info);
                get_v1_goal(in, c.info);
                get_v1_closed(in, c.info);
                get_v1_names(in, c.info);
                get_v1_clean(in, c.info);
                get_v1_archived(in, c.info);
            }
        } else if (framed) {
            ++skipped_changes;
            continue;
        } else {
            why = "unknown unframed change kind";
            return false;
        }
        if (!in.ok() || (c.kind == V1Change::Kind::SetInfo && !valid_session_info_strings(c.info))) {
            why = "record change truncated or invalid UTF-8/NUL";
            return false;
        }
        changes.push_back(std::move(c));
    }

    const std::string client = r.str();
    const std::uint64_t num = r.u64();
    if (!r.ok() || (!framed && !r.done()) || (!client.empty() && !no_ctrl_valid_utf8(client))) {
        why = "record footer corrupt";
        return false;
    }

    if (fmt == 1u && !changes.empty()) {
        if (legacy_tab.empty() || !no_ctrl_valid_utf8(legacy_tab)) { why = "invalid legacy tab"; return false; }
        for (const auto& [id, s] : out.sessions) {
            if (s.info.ai_name == legacy_tab) { session_id = id; break; }
        }
        if (session_id == 0) {
            if (out.next_session == 0 || out.next_session == std::numeric_limits<std::uint64_t>::max()) {
                why = "record next_session overflow";
                return false;
            }
            session_id = out.next_session++;
            out.sessions[session_id].id = session_id;
            out.sessions[session_id].info.ai_name = legacy_tab;
            out.sessions[session_id].info.harness = "claude";
        }
    }

    if (framed && n > 0 && skipped_changes == n) {
        if (session_id == 0 || out.sessions.find(session_id) == out.sessions.end()) {
            why = "skipped-only record names unknown session";
            return false;
        }
        if (!client.empty()) out.raw_applied[client] = num;
        return true;
    }

    if (!changes.empty()) {
        if (session_id == 0) { why = "changes target session 0"; return false; }
        const bool made = (out.sessions.find(session_id) == out.sessions.end());
        if (made) {
            if (session_id != out.next_session || changes.front().kind != V1Change::Kind::SetInfo ||
                session_id == std::numeric_limits<std::uint64_t>::max()) {
                why = "new session must equal next_session (below overflow) and start with SetInfo";
                return false;
            }
            out.next_session = session_id + 1;
            out.sessions[session_id].id = session_id;
        }
        V1Session& s = out.sessions[session_id];
        bool dirtied = false;
        for (std::size_t i = 0; i < changes.size(); ++i) {
            const V1Change& c = changes[i];
            switch (c.kind) {
                case V1Change::Kind::Append:
                    s.transcript.push_back(c.entry);
                    dirtied = dirtied || !keeps_clean(c.entry.kind);
                    break;
                case V1Change::Kind::Enqueue:
                    s.queue.push_back(c.prompt);
                    dirtied = true;
                    break;
                case V1Change::Kind::Dequeue:
                    if (s.queue.empty()) { why = "dequeue from empty queue"; return false; }
                    s.queue.erase(s.queue.begin());
                    break;
                case V1Change::Kind::SetInfo: {
                    const bool clean = (made && i == 0) ? c.info.clean : s.info.clean;
                    s.info = c.info;
                    s.info.clean = clean;
                    break;
                }
                case V1Change::Kind::SetDriver:
                    if (!c.driver.queued_goals.empty() && c.driver.queued_goals.back() >= s.queue.size()) {
                        why = "queued_goals out of bounds";
                        return false;
                    }
                    s.driver = c.driver;
                    break;
            }
        }
        if (dirtied || s.info.closed) s.info.clean = false;
    } else if (session_id != 0) {
        why = "empty change list with non-zero session";
        return false;
    }

    if (!client.empty()) {
        out.raw_applied[client] = num;
    }
    return true;
}

bool whole_record_past_cut(const std::vector<std::uint8_t>& log, std::size_t cut_pos,
                           std::uint64_t last_seq, std::uint64_t& max_seq_out) {
    max_seq_out = 0;
    bool found = false;
    for (std::size_t at = cut_pos; log.size() - at >= kV1RecordHdr; ++at) {
        const std::uint8_t* p = log.data() + at;
        const std::uint32_t n = get_u32_le(p);
        if (n == 0 || n > log.size() - at - kV1RecordHdr) continue;
        const std::uint64_t seq = get_u64_le(p + 8);
        if (seq <= last_seq || seq - last_seq > log.size()) continue;
        std::uint32_t crc = v1_crc(p, 4);
        crc = v1_crc(p + 8, 8 + static_cast<std::size_t>(n), crc);
        if (crc != get_u32_le(p + 4)) continue;
        found = true;
        if (seq > max_seq_out) max_seq_out = seq;
        at += kV1RecordHdr + n - 1;
    }
    return found;
}

} // namespace

Status parse_v1_store_bytes(const std::vector<std::uint8_t>& snapshot_bytes,
                            bool has_snapshot,
                            const std::vector<std::uint8_t>& log_bytes,
                            bool has_log,
                            V1StoreState& out) {
    out = V1StoreState{};
    if (!has_snapshot && !has_log) {
        return Status::Ok();
    }
    out.present = true;

    std::uint64_t snap_seq = 0;
    if (has_snapshot) {
        if (snapshot_bytes.size() < kV1SnapHdr) {
            return Status::Corrupt("v1 store/snapshot truncated (< 24 bytes)");
        }
        const std::uint8_t* p = snapshot_bytes.data();
        if (get_u32_le(p) != kNxsnMagic || get_u32_le(p + 4) != kNxsnFileFormat) {
            return Status::Corrupt("v1 store/snapshot magic or header format mismatch");
        }
        snap_seq = get_u64_le(p + 8);
        const std::uint32_t plen = get_u32_le(p + 16);
        if (snap_seq == 0 || snapshot_bytes.size() != kV1SnapHdr + static_cast<std::size_t>(plen)) {
            return Status::Corrupt("v1 store/snapshot length mismatch or seq 0");
        }
        std::uint32_t crc = v1_crc(p, 20);
        crc = v1_crc(p + kV1SnapHdr, plen, crc);
        if (crc != get_u32_le(p + 20)) {
            return Status::Corrupt("v1 store/snapshot CRC-32C mismatch");
        }
        const std::vector<std::uint8_t> payload(p + kV1SnapHdr, p + kV1SnapHdr + plen);
        std::string why;
        if (!replay_v1_snapshot_payload(payload, out, why)) {
            return Status::Corrupt("v1 store/snapshot payload: " + why);
        }
        out.snapshot_seq = snap_seq;
    }

    if (has_log && !log_bytes.empty()) {
        std::size_t pos = 0;
        std::uint64_t expected_seq = 0;
        std::uint64_t last_good_seq = 0;
        std::vector<std::pair<std::uint64_t, std::vector<std::uint8_t>>> recs;

        while (log_bytes.size() - pos >= kV1RecordHdr) {
            const std::uint8_t* p = log_bytes.data() + pos;
            const std::uint32_t n = get_u32_le(p);
            if (n == 0 || n > log_bytes.size() - pos - kV1RecordHdr) {
                break; // torn tail
            }
            std::uint32_t crc = v1_crc(p, 4);
            crc = v1_crc(p + 8, 8 + static_cast<std::size_t>(n), crc);
            if (crc != get_u32_le(p + 4)) {
                break; // torn tail or mid-log damage
            }
            const std::uint64_t seq = get_u64_le(p + 8);
            if (seq == 0) {
                return Status::Corrupt("v1 store/log has record with sequence 0");
            }
            if (expected_seq == 0) {
                if (snap_seq == 0 && seq != 1u) {
                    return Status::Corrupt("v1 store/log without snapshot does not start at seq 1");
                }
                if (snap_seq > 0 && seq > snap_seq + 1u) {
                    return Status::Corrupt("v1 store/log has sequence gap after snapshot");
                }
                expected_seq = seq;
            } else if (seq != expected_seq) {
                return Status::Corrupt("v1 store/log has internal sequence gap");
            }
            recs.emplace_back(seq, std::vector<std::uint8_t>(p + kV1RecordHdr, p + kV1RecordHdr + n));
            last_good_seq = seq;
            expected_seq = seq + 1;
            pos += kV1RecordHdr + n;
        }

        if (pos < log_bytes.size()) {
            std::uint64_t max_past = 0;
            if (whole_record_past_cut(log_bytes, pos, last_good_seq, max_past)) {
                if (snap_seq == 0 || max_past > snap_seq) {
                    return Status::Corrupt("v1 store/log has mid-log corruption before whole uncovered records");
                }
            }
            out.cut_tail_bytes = log_bytes.size() - pos;
        }

        if (!recs.empty() && snap_seq > 0 && last_good_seq < snap_seq && out.cut_tail_bytes == 0) {
            return Status::Corrupt("v1 store/log ends before snapshot sequence");
        }

        for (const auto& [seq, payload] : recs) {
            if (seq <= snap_seq) continue;
            std::string why;
            if (!replay_v1_record_payload(payload, out, why)) {
                return Status::Corrupt("v1 store/log record " + std::to_string(seq) + ": " + why);
            }
            ++out.replayed_records;
        }
    }

    demux_applied_map(out);
    return Status::Ok();
}

// ---- Notes ("nexus-notes 1\n" / "nexus-notes 2\n") ----

namespace {
void notes_field_s(std::string& out, std::string_view v) {
    out += std::to_string(v.size());
    out.push_back(':');
    out.append(v);
}
void notes_field_u(std::string& out, std::uint64_t v) {
    notes_field_s(out, std::to_string(v));
}

bool plain_note_name(std::string_view n) noexcept {
    return !n.empty() && n != "." && n != ".." && n.size() <= 255 &&
           n.find('/') == std::string_view::npos && n.find('\\') == std::string_view::npos &&
           no_ctrl_valid_utf8(n);
}
} // namespace

std::string encode_v1_notes(const V1NotesState& notes) {
    const bool has_timers = std::any_of(notes.wakes.begin(), notes.wakes.end(),
                                        [](const V1Wake& w) { return w.every_ms != 0; });
    std::string out = has_timers ? "nexus-notes 2\n" : "nexus-notes 1\n";
    notes_field_s(out, "next");
    notes_field_u(out, notes.next_id);
    notes_field_s(out, "epoch");
    notes_field_s(out, notes.epoch);
    for (const V1Wake& w : notes.wakes) {
        notes_field_s(out, "wake");
        notes_field_s(out, w.id);
        notes_field_s(out, w.author);
        notes_field_s(out, w.to);
        notes_field_u(out, w.posted_ms);
        notes_field_u(out, w.due_ms);
        notes_field_s(out, w.subject);
        notes_field_s(out, w.body);
        notes_field_s(out, w.key);
        if (w.session != 0) {
            notes_field_s(out, "wake-session");
            notes_field_s(out, w.id);
            notes_field_u(out, w.session);
        }
        if (w.every_ms != 0) {
            notes_field_s(out, "wake-every");
            notes_field_s(out, w.id);
            notes_field_u(out, w.every_ms);
            notes_field_u(out, w.start_ms);
        }
    }
    for (const V1BoardNote& b : notes.board) {
        notes_field_s(out, "note");
        notes_field_s(out, b.id);
        notes_field_s(out, b.author);
        notes_field_s(out, b.to);
        notes_field_u(out, b.posted_ms);
        notes_field_s(out, b.text);
        notes_field_s(out, b.taken_by);
        if (b.taken_at_ms == 0 && b.taken_by.empty()) {
            notes_field_s(out, "");
        } else {
            notes_field_u(out, b.taken_at_ms);
        }
        notes_field_u(out, b.files.size());
        for (const V1NoteFile& f : b.files) {
            notes_field_s(out, f.name);
            notes_field_u(out, f.size);
        }
    }
    return out;
}

Status parse_v1_notes_text(std::string_view text, V1NotesState& out) {
    out = V1NotesState{};
    const bool v2 = (text.rfind("nexus-notes 2\n", 0) == 0);
    const bool v1 = (text.rfind("nexus-notes 1\n", 0) == 0);
    if (!v1 && !v2) {
        return Status::Corrupt("notes/notes: invalid header (expected nexus-notes 1 or 2)");
    }
    out.present = true;

    std::size_t at = 14;
    bool ok = true;
    auto read_str = [&]() -> std::string {
        const auto col = text.find(':', at);
        if (!ok || col == std::string_view::npos || col == at) {
            ok = false;
            return {};
        }
        std::size_t len = 0;
        const auto r = std::from_chars(text.data() + at, text.data() + col, len);
        if (r.ec != std::errc{} || r.ptr != text.data() + col || len > text.size() - col - 1) {
            ok = false;
            return {};
        }
        std::string v(text.substr(col + 1, len));
        at = col + 1 + len;
        return v;
    };
    auto read_u64 = [&]() -> std::uint64_t {
        const std::string s = read_str();
        if (!ok || s.empty()) { ok = false; return 0; }
        const auto v = parse_u64_strict(s);
        if (!v) { ok = false; return 0; }
        return *v;
    };

    constexpr std::uint64_t kMinEveryMs = 5ull * 60 * 1000;
    constexpr std::uint64_t kMaxEveryMs = 30ull * 24 * 60 * 60 * 1000;

    while (ok && at < text.size()) {
        const std::string kind = read_str();
        if (!ok) break;
        if (kind == "next") {
            out.next_id = read_u64();
        } else if (kind == "epoch") {
            out.epoch = read_str();
            if (!ok || !no_ctrl_valid_utf8(out.epoch)) return Status::Corrupt("notes/notes: invalid epoch");
        } else if (kind == "wake") {
            V1Wake w;
            w.id = read_str();
            w.author = read_str();
            w.to = read_str();
            w.posted_ms = read_u64();
            w.due_ms = read_u64();
            w.subject = read_str();
            w.body = read_str();
            w.key = read_str();
            if (!ok || !plain_note_name(w.id) ||
                !no_ctrl_valid_utf8(w.author) || !no_ctrl_valid_utf8(w.to) || !no_ctrl_valid_utf8(w.key) ||
                !no_nul_valid_utf8(w.subject) || !no_nul_valid_utf8(w.body)) {
                return Status::Corrupt("notes/notes: corrupt wake record");
            }
            out.wakes.push_back(std::move(w));
        } else if (kind == "wake-session") {
            const std::string id = read_str();
            const std::uint64_t sess = read_u64();
            if (!ok || out.wakes.empty() || out.wakes.back().id != id) {
                return Status::Corrupt("notes/notes: wake-session does not match preceding wake");
            }
            out.wakes.back().session = sess;
        } else if (kind == "wake-every" && v2) {
            const std::string id = read_str();
            const std::uint64_t every = read_u64();
            const std::uint64_t start = read_u64();
            if (!ok || out.wakes.empty() || out.wakes.back().id != id ||
                every < kMinEveryMs || every > kMaxEveryMs ||
                start > out.wakes.back().due_ms ||
                ((out.wakes.back().due_ms - start) % every) != 0) {
                return Status::Corrupt("notes/notes: invalid wake-every cadence");
            }
            out.wakes.back().every_ms = every;
            out.wakes.back().start_ms = start;
        } else if (kind == "note") {
            V1BoardNote b;
            b.id = read_str();
            if (!ok || !plain_note_name(b.id)) return Status::Corrupt("notes/notes: invalid note id");
            b.author = read_str();
            b.to = read_str();
            b.posted_ms = read_u64();
            b.text = read_str();
            b.taken_by = read_str();
            if (!ok || !no_ctrl_valid_utf8(b.author) || !no_ctrl_valid_utf8(b.to) ||
                !no_ctrl_valid_utf8(b.taken_by) || !no_nul_valid_utf8(b.text)) {
                return Status::Corrupt("notes/notes: corrupt board note UTF-8 or control chars");
            }
            const std::string taken_at = read_str();
            if (!taken_at.empty()) {
                const auto tv = parse_u64_strict(taken_at);
                if (!tv) return Status::Corrupt("notes/notes: invalid takenAt timestamp");
                b.taken_at_ms = *tv;
            }
            const std::uint64_t fcnt = read_u64();
            if (!ok || fcnt > 20u) return Status::Corrupt("notes/notes: note attachment count > 20");
            for (std::uint64_t i = 0; i < fcnt; ++i) {
                V1NoteFile nf;
                nf.name = read_str();
                nf.size = read_u64();
                if (!ok || !plain_note_name(nf.name)) return Status::Corrupt("notes/notes: invalid attachment filename");
                b.files.push_back(std::move(nf));
            }
            out.board.push_back(std::move(b));
        } else {
            return Status::Corrupt("notes/notes: unknown record kind \"" + kind + "\"");
        }
    }
    if (!ok) return Status::Corrupt("notes/notes: truncated field");
    return Status::Ok();
}

// ---- Server text configs ----

namespace {
std::string_view trim_ws(std::string_view s) noexcept {
    const auto a = s.find_first_not_of(" \t\r");
    if (a == std::string_view::npos) return {};
    const auto b = s.find_last_not_of(" \t\r");
    return s.substr(a, b - a + 1);
}
} // namespace

Status parse_v1_server_config(std::string_view text, V1ServerSettings& out) {
    out = V1ServerSettings{};
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto nl = text.find('\n', pos);
        const std::string_view raw = (nl == std::string_view::npos)
            ? text.substr(pos)
            : text.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;
        const std::string_view line = trim_ws(raw);
        if (line.empty() || line.front() == '#') continue;

        const auto sp = line.find_first_of(" \t");
        if (sp == std::string_view::npos) {
            return Status::Corrupt("server/config: missing value on line \"" + std::string(line) + "\"");
        }
        const std::string_view key = line.substr(0, sp);
        const std::string_view val = trim_ws(line.substr(sp + 1));
        if (val.empty()) {
            return Status::Corrupt("server/config: empty value for key \"" + std::string(key) + "\"");
        }

        if (key == "machine") {
            if (!is_v1_machine(val)) return Status::Corrupt("server/config: invalid machine \"" + std::string(val) + "\"");
            out.machine = std::string(val);
        } else if (key == "claude") {
            if (!is_v1_abs_dir(val)) return Status::Corrupt("server/config: invalid claude path");
            out.claude_path = std::string(val);
        } else if (key == "bus-launcher") {
            if (!is_v1_abs_dir(val)) return Status::Corrupt("server/config: invalid bus-launcher path");
            out.bus_launcher = std::string(val);
        } else if (key == "bus-names") {
            if (val == "prefixed") out.prefixed_bus_names = true;
            else if (val == "bare") out.prefixed_bus_names = false;
            else return Status::Corrupt("server/config: bus-names must be bare or prefixed");
        } else if (key == "retire-at-idle") {
            std::vector<std::string> hs;
            if (val != "none") {
                std::size_t wpos = 0;
                while (wpos < val.size()) {
                    const auto wsp = val.find_first_of(" \t", wpos);
                    const auto w = (wsp == std::string_view::npos) ? val.substr(wpos) : val.substr(wpos, wsp - wpos);
                    if (!w.empty()) {
                        if (!no_ctrl_valid_utf8(w)) {
                            return Status::Corrupt("server/config: invalid UTF-8 or control char in retire-at-idle");
                        }
                        hs.emplace_back(w);
                    }
                    if (wsp == std::string_view::npos) break;
                    wpos = val.find_first_not_of(" \t", wsp);
                    if (wpos == std::string_view::npos) break;
                }
            }
            out.retire_at_idle = std::move(hs);
        } else if (key == "asked-every") {
            const auto d = parse_u64_strict(val);
            if (!d) return Status::Corrupt("server/config: invalid asked-every");
            out.asked_every_days = *d;
        } else if (key == "mock-provider") {
            if (val == "on") out.mock_provider = true;
            else if (val == "off") out.mock_provider = false;
            else return Status::Corrupt("server/config: mock-provider must be on or off");
        } else if (key == "dashboard") {
            const auto dsp = val.find_first_of(" \t");
            if (dsp == std::string_view::npos) return Status::Corrupt("server/config: dashboard needs <url> <name>");
            const std::string_view url = val.substr(0, dsp);
            const std::string_view name = trim_ws(val.substr(dsp + 1));
            if (url.empty() || name.empty() || !no_ctrl_valid_utf8(url) || !no_ctrl_valid_utf8(name)) {
                return Status::Corrupt("server/config: invalid dashboard entry");
            }
            out.dashboards.push_back({std::string(url), std::string(name)});
        } else {
            return Status::Corrupt("server/config: unknown key \"" + std::string(key) + "\"");
        }
    }
    return Status::Ok();
}

Status parse_v1_drivers(std::string_view text, V1DriverTable& out) {
    out.entries.clear();
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto nl = text.find('\n', pos);
        const std::string_view raw = (nl == std::string_view::npos)
            ? text.substr(pos)
            : text.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;
        const std::string_view line = trim_ws(raw);
        if (line.empty() || line.front() == '#') continue;

        std::vector<std::string> words;
        std::size_t w = 0;
        while (w < line.size()) {
            const auto sp = line.find_first_of(" \t", w);
            const auto tok = (sp == std::string_view::npos) ? line.substr(w) : line.substr(w, sp - w);
            if (!tok.empty()) words.emplace_back(tok);
            if (sp == std::string_view::npos) break;
            w = line.find_first_not_of(" \t", sp);
            if (w == std::string_view::npos) break;
        }
        if (words.size() < 2) {
            return Status::Corrupt("server/drivers: malformed line");
        }
        V1DriverEntry e;
        if (words[0] == "friend") {
            e.kind = "ai";
            e.used_legacy_friend_word = true;
        } else {
            e.kind = words[0];
        }
        if (e.kind != "driver" && e.kind != "signin" && e.kind != "ai" &&
            e.kind != "primary" && e.kind != "primary-driver" && e.kind != "primary-resume") {
            return Status::Corrupt("server/drivers: unknown directive \"" + words[0] + "\"");
        }
        if (!no_ctrl_valid_utf8(words[1])) {
            return Status::Corrupt("server/drivers: invalid UTF-8 or control char in key");
        }
        e.key = words[1];
        for (std::size_t i = 2; i < words.size(); ++i) {
            std::string arg = words[i];
            if (!no_ctrl_valid_utf8(arg)) {
                return Status::Corrupt("server/drivers: invalid UTF-8 or control char in arg");
            }
            const auto fp = arg.find("{friend}");
            if (fp != std::string::npos) {
                arg.replace(fp, 8, "{ai}");
                e.used_legacy_friend_word = true;
            }
            e.words.push_back(std::move(arg));
        }
        out.entries.push_back(std::move(e));
    }
    return Status::Ok();
}

Status parse_v1_credits(std::string_view text, std::uint64_t now_s,
                        std::vector<V1CreditEntry>& out) {
    out.clear();
    constexpr std::uint64_t kMaxResetAt = std::uint64_t{1} << 53;
    std::map<std::string, std::uint64_t> dedup;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto nl = text.find('\n', pos);
        const std::string_view line = (nl == std::string_view::npos)
            ? text.substr(pos)
            : text.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;
        if (line.empty()) continue;
        const auto tab = line.find('\t');
        if (tab == std::string_view::npos) continue;
        const std::string_view acc = line.substr(0, tab);
        const std::string_view digits = line.substr(tab + 1);
        if (!is_v1_name(acc) || digits.size() > 16) continue;
        const auto at = parse_u64_strict(digits);
        if (!at || *at <= now_s || *at > kMaxResetAt) continue;
        dedup[std::string(acc)] = *at;
    }
    for (const auto& [acc, at] : dedup) {
        out.push_back({acc, at});
    }
    return Status::Ok();
}

Status parse_v1_house(std::string_view text, std::vector<V1HouseRecord>& out) {
    out.clear();
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto nl = text.find('\n', pos);
        if (nl == std::string_view::npos) {
            break; // completeLines(): trailing line without '\n' is a torn crash write, dropped cleanly
        }
        const std::string_view line = text.substr(pos, nl - pos);
        pos = nl + 1;
        if (line.empty()) continue;
        V1HouseRecord rec;
        std::size_t fpos = 0;
        while (fpos <= line.size()) {
            const auto tab = line.find('\t', fpos);
            const std::string_view kv = (tab == std::string_view::npos)
                ? line.substr(fpos)
                : line.substr(fpos, tab - fpos);
            const auto eq = kv.find('=');
            if (eq != std::string_view::npos && eq > 0) {
                const std::string_view fk = kv.substr(0, eq);
                const std::string_view fv = kv.substr(eq + 1);
                if (!no_ctrl_valid_utf8(fk) || !no_ctrl_valid_utf8(fv)) {
                    return Status::Corrupt("server/house: invalid UTF-8 or control char");
                }
                rec.fields[std::string(fk)] = std::string(fv);
            }
            if (tab == std::string_view::npos) break;
            fpos = tab + 1;
        }
        if (!rec.fields.empty()) out.push_back(std::move(rec));
    }
    return Status::Ok();
}

// ---- macOS Client (~/.nexus/client) text codecs ----

namespace {
bool valid_kept_server(std::string_view s) noexcept {
    if (s.empty() || s.size() > 255) return false;
    for (unsigned char c : s) {
        if (c <= 0x20u || c == 0x7fu) return false;
    }
    return is_valid_utf8(s);
}
} // namespace

std::string encode_v1_kept_drafts(const std::vector<V1KeptDraft>& drafts) {
    std::string out = "nexus kept drafts 2\n";
    for (const V1KeptDraft& d : drafts) {
        out += "draft " + d.server + " " + d.ai + " " + std::to_string(d.draft.size()) + "\n";
        out += d.draft;
        out += "\n";
    }
    return out;
}

std::string encode_v1_composers(const std::vector<V1ComposerEntry>& composers) {
    std::string out = "nexus composers 1\n";
    for (const V1ComposerEntry& c : composers) {
        out += "composer " + c.server + " " + c.ai + " " +
               std::to_string(c.held.size()) + " " + std::to_string(c.draft.size()) + "\n";
        out += c.held;
        out += "\n";
        out += c.draft;
        out += "\n";
    }
    return out;
}

Status parse_v1_client_config(std::string_view text, V1ClientConfig& out) {
    out = V1ClientConfig{};
    out.present = true;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto nl = text.find('\n', pos);
        const std::string_view raw = (nl == std::string_view::npos)
            ? text.substr(pos)
            : text.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;
        const std::string_view line = trim_ws(raw);
        if (line.empty() || line.front() == '#') continue;
        const auto sp = line.find_first_of(" \t");
        if (sp == std::string_view::npos) {
            return Status::Corrupt("client/config: missing value on \"" + std::string(line) + "\"");
        }
        const std::string_view key = line.substr(0, sp);
        const std::string_view val = trim_ws(line.substr(sp + 1));
        if (val.empty()) return Status::Corrupt("client/config: empty value");
        if (key == "server") {
            if (!valid_kept_server(val)) return Status::Corrupt("client/config: invalid server host");
            out.server_host = std::string(val);
            out.server_set = true;
        } else if (key == "nova-config") {
            if (!is_v1_abs_dir(val)) return Status::Corrupt("client/config: invalid nova-config path");
            out.nova_config = std::string(val);
        } else if (key == "server-command") {
            if (!no_ctrl_valid_utf8(val)) return Status::Corrupt("client/config: invalid server-command");
            out.server_command = std::string(val);
        } else {
            return Status::Corrupt("client/config: unknown key \"" + std::string(key) + "\"");
        }
    }
    return Status::Ok();
}

Status parse_v1_kept_drafts(std::string_view text, std::vector<V1KeptDraft>& out) {
    out.clear();
    const auto hdr_end = text.find('\n');
    if (hdr_end == std::string_view::npos || text.substr(0, hdr_end) != "nexus kept drafts 2") {
        return Status::Corrupt("kept-drafts.txt: invalid header");
    }
    std::set<std::pair<std::string, std::string>> seen;
    std::size_t at = hdr_end + 1;
    while (at < text.size()) {
        const auto end = text.find('\n', at);
        if (end == std::string_view::npos) return Status::Corrupt("kept-drafts.txt: missing newline");
        std::string_view line = text.substr(at, end - at);
        if (line.rfind("draft ", 0) != 0) return Status::Corrupt("kept-drafts.txt: expected draft line");
        line.remove_prefix(6);
        const auto s1 = line.find(' ');
        if (s1 == std::string_view::npos) return Status::Corrupt("kept-drafts.txt: malformed draft header");
        const std::string_view srv = line.substr(0, s1);
        line.remove_prefix(s1 + 1);
        const auto s2 = line.find(' ');
        if (s2 == std::string_view::npos || line.find(' ', s2 + 1) != std::string_view::npos) {
            return Status::Corrupt("kept-drafts.txt: malformed draft header fields");
        }
        const std::string_view ai = line.substr(0, s2);
        const auto len_opt = parse_u64_strict(line.substr(s2 + 1));
        if (!valid_kept_server(srv) || !is_v1_name(ai) || !len_opt) {
            return Status::Corrupt("kept-drafts.txt: invalid server, ai, or length");
        }
        const std::size_t len = static_cast<std::size_t>(*len_opt);
        const std::size_t from = end + 1;
        if (from > text.size() || len >= text.size() - from || text[from + len] != '\n') {
            return Status::Corrupt("kept-drafts.txt: draft payload cut short");
        }
        const std::string_view body = text.substr(from, len);
        if (!no_nul_valid_utf8(body)) {
            return Status::Corrupt("kept-drafts.txt: draft payload contains NUL or invalid UTF-8");
        }
        if (!seen.emplace(std::string(srv), std::string(ai)).second) {
            return Status::Corrupt("kept-drafts.txt: duplicate server/AI entry");
        }
        out.push_back({std::string(srv), std::string(ai), std::string(body)});
        at = from + len + 1;
    }
    return Status::Ok();
}

Status parse_v1_composers(std::string_view text, std::vector<V1ComposerEntry>& out) {
    out.clear();
    const auto hdr_end = text.find('\n');
    if (hdr_end == std::string_view::npos || text.substr(0, hdr_end) != "nexus composers 1") {
        return Status::Corrupt("composers.txt: invalid header");
    }
    std::set<std::pair<std::string, std::string>> seen;
    std::size_t at = hdr_end + 1;
    while (at < text.size()) {
        const auto end = text.find('\n', at);
        if (end == std::string_view::npos) return Status::Corrupt("composers.txt: missing newline");
        std::string_view line = text.substr(at, end - at);
        if (line.rfind("composer ", 0) != 0) return Status::Corrupt("composers.txt: expected composer line");
        line.remove_prefix(9);

        std::string_view words[4];
        for (int i = 0; i < 4; ++i) {
            const auto sp = line.find(' ');
            if ((sp == std::string_view::npos) != (i == 3)) {
                return Status::Corrupt("composers.txt: malformed composer header");
            }
            words[i] = line.substr(0, sp);
            if (sp != std::string_view::npos) line.remove_prefix(sp + 1);
        }
        const bool valid_ai = is_v1_name(words[1]) || words[1] == "@primary";
        const auto hlen_opt = parse_u64_strict(words[2]);
        const auto dlen_opt = parse_u64_strict(words[3]);
        if (!valid_kept_server(words[0]) || !valid_ai || !hlen_opt || !dlen_opt) {
            return Status::Corrupt("composers.txt: invalid server, ai, or lengths");
        }
        const std::size_t hlen = static_cast<std::size_t>(*hlen_opt);
        const std::size_t dlen = static_cast<std::size_t>(*dlen_opt);
        std::size_t from = end + 1;
        if (from > text.size() || hlen >= text.size() - from || text[from + hlen] != '\n') {
            return Status::Corrupt("composers.txt: held message cut short");
        }
        std::string held(text.substr(from, hlen));
        from += hlen + 1;
        if (from >= text.size() || dlen >= text.size() - from || text[from + dlen] != '\n') {
            return Status::Corrupt("composers.txt: draft cut short");
        }
        std::string draft(text.substr(from, dlen));
        if (!no_nul_valid_utf8(held) || !no_nul_valid_utf8(draft)) {
            return Status::Corrupt("composers.txt: payload contains NUL or invalid UTF-8");
        }
        if (!seen.emplace(std::string(words[0]), std::string(words[1])).second) {
            return Status::Corrupt("composers.txt: duplicate server/AI entry");
        }
        out.push_back({std::string(words[0]), std::string(words[1]), std::move(held), std::move(draft)});
        at = from + dlen + 1;
    }
    return Status::Ok();
}

Status parse_v1_tab_order(std::string_view text, std::vector<std::string>& out) {
    out.clear();
    const auto nl = text.find('\n');
    if (nl == std::string_view::npos || text.substr(0, nl) != "nexus tab order 1") {
        return Status::Corrupt("tab-order.txt: invalid header");
    }
    std::set<std::string> seen;
    std::size_t pos = nl + 1;
    while (pos < text.size()) {
        const auto e = text.find('\n', pos);
        if (e == std::string_view::npos) return Status::Corrupt("tab-order.txt: missing trailing newline");
        const std::string_view name = text.substr(pos, e - pos);
        pos = e + 1;
        if (!is_v1_name(name)) return Status::Corrupt("tab-order.txt: invalid AI name");
        if (seen.insert(std::string(name)).second) out.emplace_back(name);
    }
    return Status::Ok();
}

Status parse_v1_selected_tab(std::string_view text, std::string& out) {
    const auto nl = text.find('\n');
    if (nl == std::string_view::npos) return Status::Corrupt("selected-tab.txt: missing header");
    const std::string_view hdr = text.substr(0, nl);
    if (hdr != "nexus selected tab 2" && hdr != "nexus selected tab 1") {
        return Status::Corrupt("selected-tab.txt: invalid header");
    }
    std::string_view body = text.substr(nl + 1);
    while (!body.empty() && (body.back() == '\n' || body.back() == '\r' || body.back() == ' ' || body.back() == '\t')) body.remove_suffix(1);
    body = trim_ws(body);
    if (body.empty() || !no_ctrl_valid_utf8(body)) {
        return Status::Corrupt("selected-tab.txt: invalid selection");
    }
    out = std::string(body);
    return Status::Ok();
}

Status parse_v1_text_scale(std::string_view text, std::string& out) {
    const auto nl = text.find('\n');
    if (nl == std::string_view::npos || text.substr(0, nl) != "nexus text scale 1") {
        return Status::Corrupt("text-scale.txt: invalid header");
    }
    std::string_view body = text.substr(nl + 1);
    while (!body.empty() && (body.back() == '\n' || body.back() == '\r' || body.back() == ' ' || body.back() == '\t')) body.remove_suffix(1);
    body = trim_ws(body);
    if (body.empty() || !no_ctrl_valid_utf8(body)) {
        return Status::Corrupt("text-scale.txt: invalid scale");
    }
    out = std::string(body);
    return Status::Ok();
}

Status parse_v1_hide_mode(std::string_view text, bool& hide_out) {
    const auto nl = text.find('\n');
    if (nl == std::string_view::npos || text.substr(0, nl) != "nexus hide mode 1") {
        return Status::Corrupt("hide-mode.txt: invalid header");
    }
    std::string_view body = text.substr(nl + 1);
    while (!body.empty() && (body.back() == '\n' || body.back() == '\r' || body.back() == ' ' || body.back() == '\t')) body.remove_suffix(1);
    body = trim_ws(body);
    if (body == "hide") hide_out = true;
    else if (body == "show") hide_out = false;
    else return Status::Corrupt("hide-mode.txt: expected hide or show");
    return Status::Ok();
}

Status parse_v1_terminals(std::string_view text, std::vector<std::string>& out) {
    out.clear();
    const auto nl = text.find('\n');
    if (nl == std::string_view::npos || text.substr(0, nl) != "nexus terminals 1") {
        return Status::Corrupt("terminals.txt: invalid header");
    }
    std::size_t pos = nl + 1;
    while (pos < text.size()) {
        const auto e = text.find('\n', pos);
        if (e == std::string_view::npos) return Status::Corrupt("terminals.txt: missing trailing newline");
        const std::string_view line = text.substr(pos, e - pos);
        pos = e + 1;
        if (line == "terminal") {
            out.emplace_back("");
        } else if (line.rfind("terminal ", 0) == 0) {
            const std::string_view dir = line.substr(9);
            if (!is_v1_abs_dir(dir)) {
                return Status::Corrupt("terminals.txt: invalid directory path");
            }
            out.emplace_back(dir);
        } else {
            return Status::Corrupt("terminals.txt: expected terminal line");
        }
    }
    return Status::Ok();
}

// ---- Non-destructive O_NOFOLLOW filesystem & world loader ----

namespace {

Status read_regular_nofollow_stat(const std::string& path, std::vector<std::uint8_t>& out,
                                  bool& exists, std::int64_t& mtime_ns, std::uint64_t& ino,
                                  std::size_t max_bytes = 64u * 1024u * 1024u) {
    out.clear();
    exists = false;
    mtime_ns = 0;
    ino = 0;
    if (path.empty() || path.find('\0') != std::string::npos) {
        return Status::Refused("invalid file path");
    }
    [[maybe_unused]] auto safe_timespec_ns = [](std::int64_t sec, std::int64_t nsec) noexcept -> std::int64_t {
        constexpr std::int64_t kNsPerSec = 1'000'000'000LL;
        constexpr std::int64_t kMaxSec = std::numeric_limits<std::int64_t>::max() / kNsPerSec;
        constexpr std::int64_t kMinSec = std::numeric_limits<std::int64_t>::min() / kNsPerSec;
        if (sec >= kMaxSec) return std::numeric_limits<std::int64_t>::max();
        if (sec <= kMinSec) return std::numeric_limits<std::int64_t>::min();
        const std::int64_t base = sec * kNsPerSec;
        const std::int64_t clamped_nsec = std::clamp<std::int64_t>(nsec, 0, kNsPerSec - 1);
        if (base > std::numeric_limits<std::int64_t>::max() - clamped_nsec) {
            return std::numeric_limits<std::int64_t>::max();
        }
        return base + clamped_nsec;
    };
#if !defined(_WIN32)
    int flags = O_RDONLY | O_CLOEXEC;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int fd = ::open(path.c_str(), flags);
    if (fd < 0) {
        if (errno == ENOENT || errno == ENOTDIR) return Status::Ok();
#ifdef ELOOP
        if (errno == ELOOP) {
            return Status::Refused("refusing symbolic link at " + path,
                                   "replace symlink with a regular file owned by you");
        }
#endif
        return Status::IoError("open failed for " + path);
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0) {
        ::close(fd);
        return Status::IoError("fstat failed for " + path);
    }
    if (!S_ISREG(st.st_mode)) {
        ::close(fd);
        return Status::Refused("not a regular file: " + path);
    }
    if (st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) > max_bytes) {
        ::close(fd);
        return Status::Refused("file exceeds safety size cap: " + path);
    }
    exists = true;
    out.reserve(static_cast<std::size_t>(st.st_size));
    std::uint8_t chunk[16384];
    for (;;) {
        const ssize_t got = ::read(fd, chunk, sizeof(chunk));
        if (got < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            return Status::IoError("read failed for " + path);
        }
        if (got == 0) break;
        if (static_cast<std::size_t>(got) > max_bytes - out.size()) {
            ::close(fd);
            return Status::Refused("file grew beyond safety size cap: " + path);
        }
        out.insert(out.end(), chunk, chunk + got);
    }
    if (::fstat(fd, &st) != 0) {
        ::close(fd);
        return Status::IoError("post-read fstat failed for " + path);
    }
#if defined(__APPLE__)
    mtime_ns = safe_timespec_ns(static_cast<std::int64_t>(st.st_mtimespec.tv_sec),
                                static_cast<std::int64_t>(st.st_mtimespec.tv_nsec));
#else
    mtime_ns = safe_timespec_ns(static_cast<std::int64_t>(st.st_mtim.tv_sec),
                                static_cast<std::int64_t>(st.st_mtim.tv_nsec));
#endif
    ino = static_cast<std::uint64_t>(st.st_ino);
    ::close(fd);
    return Status::Ok();
#else
    std::error_code ec;
    const auto st = fs::symlink_status(path, ec);
    if (ec || !fs::exists(st)) return Status::Ok();
    if (fs::is_symlink(st) || !fs::is_regular_file(st)) {
        return Status::Refused("refusing non-regular or symlink file: " + path);
    }
    const std::wstring wpath = fs::path(path).wstring();
    HANDLE h = ::CreateFileW(wpath.c_str(), GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (::GetLastError() == ERROR_FILE_NOT_FOUND || ::GetLastError() == ERROR_PATH_NOT_FOUND)
            return Status::Ok();
        return Status::IoError("CreateFileW failed for " + path);
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!::GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        ::CloseHandle(h);
        return Status::Refused("refusing reparse point or directory at " + path);
    }
    exists = true;
    ino = (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) |
          static_cast<std::uint64_t>(info.nFileIndexLow);
    const std::uint64_t ticks =
        (static_cast<std::uint64_t>(info.ftLastWriteTime.dwHighDateTime) << 32) |
        static_cast<std::uint64_t>(info.ftLastWriteTime.dwLowDateTime);
    mtime_ns = static_cast<std::int64_t>(ticks * 100ULL);
    std::uint8_t chunk[16384];
    for (;;) {
        DWORD got = 0;
        if (!::ReadFile(h, chunk, sizeof(chunk), &got, nullptr)) {
            ::CloseHandle(h);
            return Status::IoError("ReadFile failed for " + path);
        }
        if (got == 0) break;
        if (static_cast<std::size_t>(got) > max_bytes - out.size()) {
            ::CloseHandle(h);
            return Status::Refused("file exceeds safety size cap: " + path);
        }
        out.insert(out.end(), chunk, chunk + got);
    }
    ::CloseHandle(h);
    return Status::Ok();
#endif
}

Status read_regular_nofollow(const std::string& path, std::vector<std::uint8_t>& out,
                             bool& exists, std::size_t max_bytes = 64u * 1024u * 1024u) {
    std::int64_t mtime_ns = 0;
    std::uint64_t ino = 0;
    return read_regular_nofollow_stat(path, out, exists, mtime_ns, ino, max_bytes);
}

Status read_text_nofollow(const std::string& path, std::string& out, bool& exists,
                          std::size_t max_bytes = 16u * 1024u * 1024u) {
    std::vector<std::uint8_t> buf;
    Status st = read_regular_nofollow(path, buf, exists, max_bytes);
    if (!st.ok()) return st;
    if (exists) out.assign(reinterpret_cast<const char*>(buf.data()), buf.size());
    else out.clear();
    return Status::Ok();
}

Status check_flock_not_busy(const std::string& lock_target) {
    if (lock_target.empty() || lock_target.find('\0') != std::string::npos) {
        return Status::Refused("invalid lock target path");
    }
#if !defined(_WIN32)
    std::error_code ec;
    const auto st = fs::symlink_status(lock_target, ec);
    if (ec || !fs::exists(st)) return Status::Ok();
    if (fs::is_symlink(st)) {
        return Status::Refused("refusing symlink lock target: " + lock_target);
    }
    int flags = O_RDONLY | O_CLOEXEC;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int fd = ::open(lock_target.c_str(), flags);
    if (fd < 0) {
        if (errno == ENOENT || errno == ENOTDIR) return Status::Ok();
#ifdef ELOOP
        if (errno == ELOOP) {
            return Status::Refused("refusing symlink lock target: " + lock_target);
        }
#endif
        return Status::IoError("could not open lock target " + lock_target);
    }
    if (::flock(fd, LOCK_SH | LOCK_NB) != 0) {
        const int e = errno;
        ::close(fd);
        if (e == EWOULDBLOCK || e == EAGAIN) {
            return Status::Busy("v1 lock is currently held exclusively at " + lock_target,
                                "quiesce v1 nexus-server / window before running cutover");
        }
        return Status::IoError("flock probe failed at " + lock_target);
    }
    (void)::flock(fd, LOCK_UN);
    ::close(fd);
#else
    (void)lock_target;
#endif
    return Status::Ok();
}

Status verify_dir_nofollow(const std::string& dir, bool* exists_out = nullptr) {
    if (exists_out) *exists_out = false;
    if (dir.empty() || dir.find('\0') != std::string::npos) {
        return Status::Refused("invalid directory path");
    }
    std::error_code ec;
    const auto st = fs::symlink_status(dir, ec);
    if (ec || !fs::exists(st)) return Status::Ok();
    if (fs::is_symlink(st)) {
        return Status::Refused("refusing symlink directory at " + dir);
    }
    if (!fs::is_directory(st)) {
        return Status::Refused("expected directory at " + dir);
    }
#if !defined(_WIN32)
    int dflags = O_RDONLY | O_CLOEXEC;
#ifdef O_DIRECTORY
    dflags |= O_DIRECTORY;
#endif
#ifdef O_NOFOLLOW
    dflags |= O_NOFOLLOW;
#endif
    const int dfd = ::open(dir.c_str(), dflags);
    if (dfd < 0) {
        if (errno == ENOENT) return Status::Ok();
#ifdef ELOOP
        if (errno == ELOOP) return Status::Refused("refusing symlink directory at " + dir);
#endif
        if (errno == ENOTDIR) return Status::Refused("expected directory at " + dir);
        return Status::IoError("directory open failed at " + dir);
    }
    struct stat fst{};
    const bool ok_dir = (::fstat(dfd, &fst) == 0 && S_ISDIR(fst.st_mode));
    ::close(dfd);
    if (!ok_dir) return Status::Refused("expected directory at " + dir);
#endif
    if (exists_out) *exists_out = true;
    return Status::Ok();
}

Status verify_dir_chain_nofollow(const std::string& base, std::initializer_list<std::string_view> rel_parts) {
    Status st = verify_dir_nofollow(base);
    if (!st.ok()) return st;
    std::string cur = base;
    for (std::string_view part : rel_parts) {
        if (part.empty() || part == "." || part == ".." ||
            part.find('/') != std::string_view::npos || part.find('\\') != std::string_view::npos ||
            part.find('\0') != std::string_view::npos) {
            return Status::Refused("invalid path component");
        }
        cur.push_back('/');
        cur.append(part);
        st = verify_dir_nofollow(cur);
        if (!st.ok()) return st;
    }
    return Status::Ok();
}

Status walk_dir_digests(const std::string& root, const std::string& scope,
                        const std::string& rel_prefix, std::vector<V1FileDigest>& out,
                        std::size_t depth = 0) {
    constexpr std::size_t kMaxWalkDepth = 64u;
    if (depth > kMaxWalkDepth) {
        return Status::Refused("directory nesting exceeds safety limit: " + root);
    }
    if (root.empty() || root.find('\0') != std::string::npos) {
        return Status::Refused("invalid directory path");
    }
#if !defined(_WIN32)
    int dflags = O_RDONLY | O_CLOEXEC;
#ifdef O_DIRECTORY
    dflags |= O_DIRECTORY;
#endif
#ifdef O_NOFOLLOW
    dflags |= O_NOFOLLOW;
#endif
    const int dfd = ::open(root.c_str(), dflags);
    if (dfd < 0) {
        if (errno == ENOENT) return Status::Ok();
#ifdef ELOOP
        if (errno == ELOOP) {
            return Status::Refused("refusing symlink directory at " + root);
        }
#endif
        if (errno == ENOTDIR) {
            return Status::Refused("expected directory at " + root);
        }
        return Status::IoError("directory open failed at " + root);
    }
    struct stat root_st{};
    if (::fstat(dfd, &root_st) != 0 || !S_ISDIR(root_st.st_mode)) {
        ::close(dfd);
        return Status::Refused("expected directory at " + root);
    }
    DIR* dir = ::fdopendir(dfd);
    if (!dir) {
        ::close(dfd);
        return Status::IoError("fdopendir failed at " + root);
    }
    struct WalkEntry {
        std::string name;
        bool is_dir = false;
        bool is_reg = false;
    };
    std::vector<WalkEntry> entries;
    for (;;) {
        errno = 0;
        const struct dirent* de = ::readdir(dir);
        if (!de) break;
        const std::string name(de->d_name);
        if (name == "." || name == ".." || name == ".git") continue;
        struct stat est{};
        if (::fstatat(dfd, name.c_str(), &est, AT_SYMLINK_NOFOLLOW) != 0) {
            ::closedir(dir);
            return Status::IoError("stat failed at " + root + "/" + name);
        }
        if (S_ISLNK(est.st_mode)) {
            ::closedir(dir);
            return Status::Refused("refusing symlink inside persistent tree: " + root + "/" + name);
        }
        entries.push_back(WalkEntry{name, S_ISDIR(est.st_mode), S_ISREG(est.st_mode)});
    }
    if (errno != 0) {
        ::closedir(dir);
        return Status::IoError("directory listing failed at " + root);
    }
    ::closedir(dir);
    std::sort(entries.begin(), entries.end(), [](const WalkEntry& a, const WalkEntry& b) {
        return a.name < b.name;
    });
    for (const WalkEntry& e : entries) {
        const std::string full = root + "/" + e.name;
        const std::string rel = rel_prefix.empty() ? e.name : (rel_prefix + "/" + e.name);
        if (scope == "server" && rel == ".cutover.lock") continue;
        if (e.is_dir) {
            Status dst = walk_dir_digests(full, scope, rel, out, depth + 1);
            if (!dst.ok()) return dst;
        } else if (e.is_reg) {
            std::vector<std::uint8_t> bytes;
            bool exists = false;
            std::int64_t mtime_ns = 0;
            std::uint64_t ino = 0;
            Status rst = read_regular_nofollow_stat(full, bytes, exists, mtime_ns, ino);
            if (!rst.ok()) return rst;
            if (exists) {
                if (scope == "client" && (rel == "kept-drafts.lock" || rel == "composers.lock") && bytes.empty()) {
                    continue;
                }
                out.push_back(V1FileDigest{
                    scope, rel, static_cast<std::uint64_t>(bytes.size()), mtime_ns, ino,
                    sha256_hex_of(bytes.data(), bytes.size())
                });
            }
        }
    }
    return Status::Ok();
#else
    std::error_code ec;
    const auto root_st = fs::symlink_status(root, ec);
    if (ec || !fs::exists(root_st)) return Status::Ok();
    if (fs::is_symlink(root_st)) {
        return Status::Refused("refusing symlink directory at " + root);
    }
    if (!fs::is_directory(root_st)) {
        return Status::Refused("expected directory at " + root);
    }

    std::vector<fs::path> entries;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        entries.push_back(it->path());
    }
    if (ec) return Status::IoError("directory listing failed at " + root);
    std::sort(entries.begin(), entries.end());

    for (const fs::path& p : entries) {
        const std::string name = p.filename().string();
        if (name == ".git") continue;
        const auto pst = fs::symlink_status(p, ec);
        if (ec) return Status::IoError("stat failed at " + p.string());
        if (fs::is_symlink(pst)) {
            return Status::Refused("refusing symlink inside persistent tree: " + p.string());
        }
        const std::string rel = rel_prefix.empty() ? name : (rel_prefix + "/" + name);
        if (scope == "server" && rel == ".cutover.lock") continue;
        if (fs::is_directory(pst)) {
            Status dst = walk_dir_digests(p.string(), scope, rel, out, depth + 1);
            if (!dst.ok()) return dst;
        } else if (fs::is_regular_file(pst)) {
            std::vector<std::uint8_t> bytes;
            bool exists = false;
            std::int64_t mtime_ns = 0;
            std::uint64_t ino = 0;
            Status rst = read_regular_nofollow_stat(p.string(), bytes, exists, mtime_ns, ino);
            if (!rst.ok()) return rst;
            if (exists) {
                if (scope == "client" && (rel == "kept-drafts.lock" || rel == "composers.lock") && bytes.empty()) {
                    continue;
                }
                out.push_back(V1FileDigest{
                    scope, rel, static_cast<std::uint64_t>(bytes.size()), mtime_ns, ino,
                    sha256_hex_of(bytes.data(), bytes.size())
                });
            }
        }
    }
    return Status::Ok();
#endif
}

std::string resolve_ai_home_root(const V1LoadPaths& paths, const V1Registry& reg) {
    if (!reg.home_root.empty()) return reg.home_root;
    if (!paths.home_dir.empty()) return paths.home_dir + "/nexus";
    return {};
}

std::string resolve_ai_memory_dir(const V1LoadPaths& paths, const V1Registry& reg, const V1Ai& ai) {
    const bool mem_on = !ai.memory_dir.empty() ||
                        (ai.memory_on.has_value() ? *ai.memory_on : reg.memory_default);
    if (!mem_on) return {};
    if (!ai.memory_dir.empty()) return ai.memory_dir;
    if (!paths.v1_server_dir.empty()) return paths.v1_server_dir + "/ais/" + ai.name + "/memory";
    return {};
}

std::vector<std::string> filter_old_homes(const std::vector<std::string>& old_homes,
                                          std::string_view done_text) {
    std::set<std::string> done;
    std::size_t pos = 0;
    while (pos < done_text.size()) {
        const auto nl = done_text.find('\n', pos);
        const std::string_view raw = (nl == std::string_view::npos)
            ? done_text.substr(pos)
            : done_text.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? done_text.size() : nl + 1;
        const std::string_view t = trim_ws(raw);
        if (!t.empty()) done.insert(std::string(t));
    }
    std::vector<std::string> out;
    for (const std::string& h : old_homes) {
        if (done.find(h) == done.end()) out.push_back(h);
    }
    return out;
}

} // namespace

Status capture_v1_manifest(const V1LoadPaths& paths,
                           const V1Registry* known_registry,
                           V1ChecksumManifest& out) {
    out = V1ChecksumManifest{};
    Status st;
    if (!paths.v1_server_dir.empty()) {
        st = walk_dir_digests(paths.v1_server_dir, "server", "", out.files);
        if (!st.ok()) return st;
    }
    if (!paths.v1_client_dir.empty()) {
        st = walk_dir_digests(paths.v1_client_dir, "client", "", out.files);
        if (!st.ok()) return st;
    }

    V1Registry local_reg;
    const V1Registry* reg = known_registry;
    if (reg == nullptr && !paths.v1_server_dir.empty()) {
        std::string acc_txt, ais_txt;
        bool has_acc = false, has_ais = false;
        if (read_text_nofollow(paths.v1_server_dir + "/nexus-config/accounts.json", acc_txt, has_acc).ok() && has_acc &&
            read_text_nofollow(paths.v1_server_dir + "/nexus-config/ais.json", ais_txt, has_ais).ok() && has_ais) {
            Status ast = parse_v1_accounts_json(acc_txt, local_reg);
            if (!ast.ok()) return ast;
            Status ist = parse_v1_ais_json(ais_txt, local_reg);
            if (!ist.ok()) return ist;
            Status vst = validate_v1_registry(local_reg, paths.home_dir);
            if (!vst.ok()) return vst;
            reg = &local_reg;
        }
    }

    if (reg != nullptr) {
        const std::string home_root = resolve_ai_home_root(paths, *reg);
        for (const V1Ai& ai : reg->ais) {
            const std::string mem_dir = resolve_ai_memory_dir(paths, *reg, ai);
            if (!mem_dir.empty() && (paths.v1_server_dir.empty() ||
                                     mem_dir.rfind(paths.v1_server_dir + "/", 0) != 0)) {
                st = walk_dir_digests(mem_dir, "ai_memory:" + ai.name, "", out.files);
                if (!st.ok()) return st;
            }
            std::string cairns = ai.cairns_dir;
            if (cairns.empty() && !home_root.empty()) cairns = home_root + "/" + ai.name + "/cairns";
            if (!cairns.empty()) {
                st = walk_dir_digests(cairns, "ai_cairn:" + ai.name, "", out.files);
                if (!st.ok()) return st;
            }
        }
    }

    for (const auto& [svc_scope, svc_path] : {
             std::pair{std::string("service:server"), paths.server_service_unit_path},
             std::pair{std::string("service:macos_client"), paths.macos_client_plist_path}}) {
        if (svc_path.empty()) continue;
        std::vector<std::uint8_t> bytes;
        bool exists = false;
        st = read_regular_nofollow(svc_path, bytes, exists);
        if (!st.ok()) return st;
        if (exists) {
            out.files.push_back(V1FileDigest{
                svc_scope, fs::path(svc_path).filename().string(),
                static_cast<std::uint64_t>(bytes.size()), 0, 0,
                sha256_hex_of(bytes.data(), bytes.size())
            });
        }
    }

    std::sort(out.files.begin(), out.files.end(), [](const V1FileDigest& a, const V1FileDigest& b) {
        return a.scope != b.scope ? a.scope < b.scope : a.rel_path < b.rel_path;
    });

    std::string concat;
    for (const V1FileDigest& d : out.files) {
        concat += d.scope + "|" + d.rel_path + "|" + std::to_string(d.size) + "|" +
                  std::to_string(d.mtime_ns) + "|" + std::to_string(d.ino) + "|" + d.sha256_hex + "\n";
    }
    out.combined_sha256 = sha256_hex_str(concat);
    return Status::Ok();
}

Status verify_v1_manifest(const V1LoadPaths& paths,
                          const V1Registry* known_registry,
                          const V1ChecksumManifest& expected) {
    V1ChecksumManifest current;
    Status st = capture_v1_manifest(paths, known_registry, current);
    if (!st.ok()) return st;
    if (current != expected) {
        return Status::Corrupt("v1 baseline SHA-256 manifest mismatch (expected " +
                               expected.combined_sha256 + ", got " + current.combined_sha256 + ")");
    }
    return Status::Ok();
}

Status stat_v1_regular_nofollow(const std::string& path,
                                bool& exists,
                                std::uint64_t& size_out,
                                std::int64_t& mtime_ns_out,
                                std::uint64_t& ino_out,
                                std::string& sha256_hex_out) {
    std::vector<std::uint8_t> bytes;
    Status st = read_regular_nofollow_stat(path, bytes, exists, mtime_ns_out, ino_out);
    if (!st.ok()) return st;
    size_out = static_cast<std::uint64_t>(bytes.size());
    sha256_hex_out = exists ? sha256_hex_of(bytes.data(), bytes.size()) : std::string{};
    return Status::Ok();
}

Status check_v1_flock_not_busy(const std::string& lock_target) {
    return check_flock_not_busy(lock_target);
}

Status load_v1_world(const V1LoadPaths& paths, V1World& out) {
    return load_v1_world_quiesced(paths, out, /*quiesce_locks_held=*/false);
}

Status load_v1_world_quiesced(const V1LoadPaths& paths, V1World& out, bool quiesce_locks_held) {
    out = V1World{};
    out.host = paths.host;
    out.home_dir = paths.home_dir;
    out.v1_server_dir = paths.v1_server_dir;
    out.v1_client_dir = paths.v1_client_dir;
    out.now_ms = paths.now_ms;

    // 1. Verify root directories are not symlinks and check quiescence locks.
    Status st;
    if (!paths.v1_server_dir.empty()) {
        st = verify_dir_nofollow(paths.v1_server_dir);
        if (!st.ok()) return st;
        st = verify_dir_chain_nofollow(paths.v1_server_dir, {"nexus-config"});
        if (!st.ok()) return st;
        st = verify_dir_chain_nofollow(paths.v1_server_dir, {"store"});
        if (!st.ok()) return st;
        st = verify_dir_chain_nofollow(paths.v1_server_dir, {"notes", "files"});
        if (!st.ok()) return st;
        st = verify_dir_chain_nofollow(paths.v1_server_dir, {"sprint"});
        if (!st.ok()) return st;
        st = check_flock_not_busy(paths.v1_server_dir + "/store");
        if (!st.ok()) return st;
        st = check_flock_not_busy(paths.v1_server_dir + "/supervise");
        if (!st.ok()) return st;
        if (!quiesce_locks_held) {
            st = check_flock_not_busy(paths.v1_server_dir + "/.cutover.lock");
            if (!st.ok()) return st;
        }
    }
    if (!paths.v1_client_dir.empty()) {
        st = verify_dir_nofollow(paths.v1_client_dir);
        if (!st.ok()) return st;
        if (!quiesce_locks_held) {
            st = check_flock_not_busy(paths.v1_client_dir + "/kept-drafts.lock");
            if (!st.ok()) return st;
            st = check_flock_not_busy(paths.v1_client_dir + "/composers.lock");
            if (!st.ok()) return st;
        }
    }

    // 2. Server configuration & roster (~/.nexus/server)
    if (!paths.v1_server_dir.empty()) {
        std::string txt;
        bool exists = false;

        st = read_text_nofollow(paths.v1_server_dir + "/nexus-config/accounts.json", txt, exists);
        if (!st.ok()) return st;
        if (exists) {
            st = parse_v1_accounts_json(txt, out.registry);
            if (!st.ok()) return st;
        }

        st = read_text_nofollow(paths.v1_server_dir + "/nexus-config/ais.json", txt, exists);
        if (!st.ok()) return st;
        if (exists) {
            st = parse_v1_ais_json(txt, out.registry);
            if (!st.ok()) return st;
        }

        st = validate_v1_registry(out.registry, paths.home_dir);
        if (!st.ok()) return st;

        st = read_text_nofollow(paths.v1_server_dir + "/nexus-config/credentials.json", txt, exists, 1024u * 1024u);
        if (!st.ok()) return st;
        if (exists) {
#if !defined(_WIN32)
            struct stat cst{};
            if (::lstat((paths.v1_server_dir + "/nexus-config/credentials.json").c_str(), &cst) == 0) {
                if ((cst.st_mode & 0022) != 0) {
                    return Status::Refused("credentials.json is writable by group/others");
                }
            }
#endif
            out.registry.credentials_present = true;
            st = parse_v1_credentials_json(txt, out.registry.credentials_canonical_json);
            if (!st.ok()) return st;
        }

        st = read_text_nofollow(paths.v1_server_dir + "/config", txt, exists);
        if (!st.ok()) return st;
        if (exists && !(st = parse_v1_server_config(txt, out.server_settings)).ok()) return st;

        st = read_text_nofollow(paths.v1_server_dir + "/drivers", txt, exists);
        if (!st.ok()) return st;
        if (exists && !(st = parse_v1_drivers(txt, out.driver_table)).ok()) return st;

        st = read_text_nofollow(paths.v1_server_dir + "/credits", txt, exists);
        if (!st.ok()) return st;
        if (exists && !(st = parse_v1_credits(txt, paths.now_ms / 1000ull, out.credits)).ok()) return st;

        st = read_text_nofollow(paths.v1_server_dir + "/house", txt, exists);
        if (!st.ok()) return st;
        if (exists && !(st = parse_v1_house(txt, out.house_records)).ok()) return st;

        // Session store (snapshot + log)
        std::vector<std::uint8_t> snap_bytes, log_bytes;
        bool has_snap = false, has_log = false;
        st = read_regular_nofollow(paths.v1_server_dir + "/store/snapshot", snap_bytes, has_snap);
        if (!st.ok()) return st;
        st = read_regular_nofollow(paths.v1_server_dir + "/store/log", log_bytes, has_log);
        if (!st.ok()) return st;
        st = parse_v1_store_bytes(snap_bytes, has_snap, log_bytes, has_log, out.store);
        if (!st.ok()) return st;

        // Notes (wakes, timers, board + attached files)
        st = read_text_nofollow(paths.v1_server_dir + "/notes/notes", txt, exists);
        if (!st.ok()) return st;
        if (exists) {
            st = parse_v1_notes_text(txt, out.notes);
            if (!st.ok()) return st;
            for (V1BoardNote& b : out.notes.board) {
                if (!b.files.empty()) {
                    st = verify_dir_chain_nofollow(paths.v1_server_dir, {"notes", "files", b.id});
                    if (!st.ok()) return st;
                }
                for (V1NoteFile& nf : b.files) {
                    const std::string fpath = paths.v1_server_dir + "/notes/files/" + b.id + "/" + nf.name;
                    bool fexists = false;
                    st = read_regular_nofollow(fpath, nf.bytes, fexists, 10u * 1024u * 1024u);
                    if (!st.ok()) return st;
                    if (!fexists || nf.bytes.size() != nf.size) {
                        return Status::Corrupt("notes/files/" + b.id + "/" + nf.name +
                                               " missing or size mismatch");
                    }
                    nf.sha256_hex = sha256_hex_of(nf.bytes.data(), nf.bytes.size());
                }
            }
        }

        // Legacy 0600 account secrets (accounts/<acct>/<what>)
        const std::string acc_root = paths.v1_server_dir + "/accounts";
        bool acc_exists = false;
        st = verify_dir_nofollow(acc_root, &acc_exists);
        if (!st.ok()) return st;
        if (acc_exists) {
            std::error_code ec;
            std::vector<fs::path> acct_dirs;
            for (fs::directory_iterator it(acc_root, ec), end; !ec && it != end; it.increment(ec)) {
                acct_dirs.push_back(it->path());
            }
            if (ec) return Status::IoError("failed listing accounts/ dir");
            std::sort(acct_dirs.begin(), acct_dirs.end());
            for (const fs::path& adir : acct_dirs) {
                const auto ast = fs::symlink_status(adir, ec);
                if (ec || fs::is_symlink(ast)) return Status::Refused("refusing symlink account dir: " + adir.string());
                if (!fs::is_directory(ast)) continue;
#if !defined(_WIN32)
                int dflags = O_RDONLY | O_CLOEXEC;
#ifdef O_DIRECTORY
                dflags |= O_DIRECTORY;
#endif
#ifdef O_NOFOLLOW
                dflags |= O_NOFOLLOW;
#endif
                const int afd = ::open(adir.c_str(), dflags);
                if (afd < 0) {
#ifdef ELOOP
                    if (errno == ELOOP) return Status::Refused("refusing symlink account dir: " + adir.string());
#endif
                    return Status::IoError("failed opening account dir: " + adir.string());
                }
                struct stat dst{};
                if (::fstat(afd, &dst) != 0 || !S_ISDIR(dst.st_mode)) {
                    ::close(afd);
                    return Status::Refused("account directory is not a directory: " + adir.string());
                }
                const bool bad_mode = (dst.st_mode & 0077) != 0;
                ::close(afd);
                if (bad_mode) {
                    return Status::Refused("account directory " + adir.string() + " is not mode 0700");
                }
#endif
                const std::string acct_name = adir.filename().string();
                if (!no_ctrl_valid_utf8(acct_name)) {
                    return Status::Refused("account directory name has invalid UTF-8 or control chars");
                }
                std::vector<fs::path> sfiles;
                for (fs::directory_iterator sit(adir, ec), send; !ec && sit != send; sit.increment(ec)) {
                    sfiles.push_back(sit->path());
                }
                if (ec) return Status::IoError("failed listing account dir: " + adir.string());
                std::sort(sfiles.begin(), sfiles.end());
                for (const fs::path& sf : sfiles) {
                    const auto sf_st = fs::symlink_status(sf, ec);
                    if (ec || fs::is_symlink(sf_st)) {
                        return Status::Refused("refusing symlink legacy secret file: " + sf.string());
                    }
                    if (!fs::is_regular_file(sf_st)) {
                        return Status::Refused("refusing non-regular file in accounts/: " + sf.string());
                    }
                    const std::string sname = sf.filename().string();
                    if (!no_ctrl_valid_utf8(sname)) {
                        return Status::Refused("legacy secret filename has invalid UTF-8 or control chars");
                    }
                    if (sname.size() >= 4 && sname.substr(sname.size() - 4) == ".new") continue;
                    if (sname.size() >= 5 && sname.substr(sname.size() - 5) == ".lock") continue;
                    std::map<std::string, nexus::app::vault::SecretBytes> parsed_sec;
                    auto vst = nexus::app::vault::compat::read_legacy_account_file(sf.string(), "LEGACY_SECRET", parsed_sec);
                    if (!vst.ok()) {
                        return Status::Refused("legacy secret file refused (" + sf.string() + "): " + vst.message,
                                               vst.fix);
                    }
                    auto it_sec = parsed_sec.find("LEGACY_SECRET");
                    if (it_sec != parsed_sec.end()) {
                        V1SecretFile sec;
                        sec.account = acct_name;
                        sec.what = sname;
                        sec.full_path = sf.string();
                        sec.value.assign(it_sec->second.data(), it_sec->second.data() + it_sec->second.size());
                        out.secrets.push_back(std::move(sec));
                    }
                }
            }
        }

        // AI homes, memory, and cairns
        const std::string home_root = resolve_ai_home_root(paths, out.registry);
        for (const V1Ai& ai : out.registry.ais) {
            V1AiArtifactManifest art;
            art.ai_name = ai.name;
            art.home_dir = home_root.empty() ? std::string() : (home_root + "/" + ai.name);
            art.memory_dir = resolve_ai_memory_dir(paths, out.registry, ai);
            art.cairns_dir = !ai.cairns_dir.empty() ? ai.cairns_dir
                : (art.home_dir.empty() ? std::string() : (art.home_dir + "/cairns"));

            std::string done_txt;
            bool has_done = false;
            if (!art.home_dir.empty()) {
                st = verify_dir_nofollow(art.home_dir);
                if (!st.ok()) return st;
                st = read_text_nofollow(art.home_dir + "/.old-homes-done", done_txt, has_done);
                if (!st.ok()) return st;
            }
            art.active_old_homes = filter_old_homes(ai.old_homes, done_txt);

            if (!art.memory_dir.empty()) {
                st = walk_dir_digests(art.memory_dir, "memory", "", art.memory_files);
                if (!st.ok()) return st;
            }
            if (!art.cairns_dir.empty()) {
                st = walk_dir_digests(art.cairns_dir, "cairn", "", art.cairn_files);
                if (!st.ok()) return st;
            }
            out.ai_artifacts.push_back(std::move(art));
        }

        // Sprint store (sprint/state.json)
        st = read_text_nofollow(paths.v1_server_dir + "/sprint/state.json", txt, exists);
        if (!st.ok()) return st;
        if (exists && !(st = parse_v1_sprint_bundle_json(txt, out.sprint)).ok()) return st;
    }

    // 3. macOS Client (~/.nexus/client)
    if (!paths.v1_client_dir.empty()) {
        std::error_code ec;
        const auto cst = fs::symlink_status(paths.v1_client_dir, ec);
        if (!ec && fs::exists(cst)) {
            if (fs::is_symlink(cst)) return Status::Refused("refusing symlink ~/.nexus/client");
            out.client.present = true;
            std::string txt, hist;
            bool exists = false, hexists = false;

            st = read_text_nofollow(paths.v1_client_dir + "/config", txt, exists);
            if (!st.ok()) return st;
            if (exists && !(st = parse_v1_client_config(txt, out.client.config)).ok()) return st;

            st = read_text_nofollow(paths.v1_client_dir + "/kept-drafts.txt", txt, exists);
            if (!st.ok()) return st;
            if (exists && !(st = parse_v1_kept_drafts(txt, out.client.kept_drafts)).ok()) return st;

            st = read_text_nofollow(paths.v1_client_dir + "/composers.txt", txt, exists);
            if (!st.ok()) return st;
            if (exists && !(st = parse_v1_composers(txt, out.client.composers)).ok()) return st;

            st = read_text_nofollow(paths.v1_client_dir + "/ui-layer.json", txt, exists);
            if (!st.ok()) return st;
            Status hst = read_text_nofollow(paths.v1_client_dir + "/ui-layer-history.jsonl", hist, hexists);
            if (!hst.ok()) return hst;
            if ((exists || hexists) &&
                !(st = parse_v1_ui_layer(exists ? txt : std::string_view{},
                                         hexists ? hist : std::string_view{},
                                         out.client)).ok()) {
                return st;
            }

            st = read_text_nofollow(paths.v1_client_dir + "/tab-order.txt", txt, exists);
            if (!st.ok()) return st;
            if (exists && !(st = parse_v1_tab_order(txt, out.client.tab_order)).ok()) return st;

            st = read_text_nofollow(paths.v1_client_dir + "/tab-layout.json", txt, exists);
            if (!st.ok()) return st;
            if (exists && !(st = parse_v1_tab_layout_json(txt, out.client)).ok()) return st;

            st = read_text_nofollow(paths.v1_client_dir + "/selected-tab.txt", txt, exists);
            if (!st.ok()) return st;
            if (exists && !(st = parse_v1_selected_tab(txt, out.client.selected_tab_raw)).ok()) return st;

            st = read_text_nofollow(paths.v1_client_dir + "/text-scale.txt", txt, exists);
            if (!st.ok()) return st;
            if (exists && !(st = parse_v1_text_scale(txt, out.client.text_scale_raw)).ok()) return st;

            st = read_text_nofollow(paths.v1_client_dir + "/hide-mode.txt", txt, exists);
            if (!st.ok()) return st;
            if (exists) {
                out.client.hide_mode_present = true;
                if (!(st = parse_v1_hide_mode(txt, out.client.hide_mode)).ok()) return st;
            }

            st = read_text_nofollow(paths.v1_client_dir + "/terminals.txt", txt, exists);
            if (!st.ok()) return st;
            if (exists && !(st = parse_v1_terminals(txt, out.client.terminals)).ok()) return st;

            st = read_text_nofollow(paths.v1_client_dir + "/restart.txt", out.client.restart_raw, exists);
            if (!st.ok()) return st;
        }
    }

    // 4. Service supervision units (launchd / systemd + macOS client overlay login item)
    out.services.host = paths.host;
    if (!paths.server_service_unit_path.empty()) {
        std::vector<std::uint8_t> raw;
        bool exists = false;
        st = read_regular_nofollow_stat(paths.server_service_unit_path, raw, exists,
                                        out.services.server_unit_mtime_ns, out.services.server_unit_ino);
        if (!st.ok()) return st;
        if (exists) {
            out.services.server_unit_present = true;
            out.services.server_unit_path = paths.server_service_unit_path;
            out.services.server_unit_bytes.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
            out.services.server_unit_sha256 = sha256_hex_str(out.services.server_unit_bytes);
        }
    }
    if (!paths.macos_client_plist_path.empty()) {
        std::vector<std::uint8_t> raw;
        bool exists = false;
        st = read_regular_nofollow_stat(paths.macos_client_plist_path, raw, exists,
                                        out.services.macos_client_plist_mtime_ns, out.services.macos_client_plist_ino);
        if (!st.ok()) return st;
        if (exists) {
            out.services.macos_client_plist_present = true;
            out.services.macos_client_plist_path = paths.macos_client_plist_path;
            out.services.macos_client_plist_bytes.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
            out.services.macos_client_plist_sha256 = sha256_hex_str(out.services.macos_client_plist_bytes);
        }
    }

    // 5. Capture immutable SHA-256 baseline manifest over the entire v1 tree.
    return capture_v1_manifest(paths, &out.registry, out.baseline_manifest);
}

} // namespace nexus::app::migration
