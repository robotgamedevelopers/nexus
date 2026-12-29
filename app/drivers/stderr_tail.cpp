// A vendor program's standard error (row 2.12): see stderr_tail.h.

#include "stderr_tail.h"

#include "sessions.h"

#include <vector>

namespace nexus::app::drivers {

namespace {

bool is_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

bool is_blank(std::string_view s) noexcept {
    for (char c : s) {
        if (!is_space(c)) return false;
    }
    return true;
}

// Bytes as v1 reads them, line.decode("utf-8", "replace") (reach.py Tail._drain): each maximal subpart of an
// ill-formed sequence becomes one U+FFFD, as Python (and Unicode's recommended practice) replaces them: a stray
// continuation byte, a lead byte that cannot start a sequence (C0, C1, F5-FF), an overlong or surrogate second byte
// (E0 80-9F, ED A0-BF, F0 80-8F, F4 90-BF), or a sequence cut short. Valid text is unchanged.
std::string utf8_replaced(std::string_view in) {
    static constexpr std::string_view kReplacement = "\xEF\xBF\xBD";
    std::string out;
    out.reserve(in.size());
    std::size_t i = 0;
    while (i < in.size()) {
        const auto b = static_cast<unsigned char>(in[i]);
        if (b < 0x80) {
            out.push_back(static_cast<char>(b));
            ++i;
            continue;
        }
        std::size_t need = 0;
        unsigned char lo = 0x80, hi = 0xBF;  // the range of the byte after the lead
        if (b >= 0xC2 && b <= 0xDF) {
            need = 1;
        } else if (b >= 0xE0 && b <= 0xEF) {
            need = 2;
            if (b == 0xE0) lo = 0xA0;
            if (b == 0xED) hi = 0x9F;
        } else if (b >= 0xF0 && b <= 0xF4) {
            need = 3;
            if (b == 0xF0) lo = 0x90;
            if (b == 0xF4) hi = 0x8F;
        } else {
            out.append(kReplacement);
            ++i;
            continue;
        }
        std::size_t len = 1;
        bool whole = true;
        for (std::size_t k = 0; k < need; ++k) {
            if (i + len >= in.size()) {
                whole = false;
                break;
            }
            const auto c = static_cast<unsigned char>(in[i + len]);
            const unsigned char clo = k == 0 ? lo : 0x80;
            const unsigned char chi = k == 0 ? hi : 0xBF;
            if (c < clo || c > chi) {
                whole = false;
                break;
            }
            ++len;
        }
        if (whole) {
            out.append(in.substr(i, len));
        } else {
            out.append(kReplacement);
        }
        i += len;
    }
    return out;
}

} // namespace

StderrTail::StderrTail(std::unique_ptr<TurnStreamRedactor> redactor, std::deque<std::string> kept)
    : redactor_(std::move(redactor)), lines_(std::move(kept)) {
    while (lines_.size() > kStderrTailLines) lines_.pop_front();
}

StderrTail::~StderrTail() = default;

void StderrTail::add_line(std::string_view raw_line, const Emit& emit) {
    if (finished_) return;
    std::string chunk(raw_line);
    chunk.push_back('\n');
    take(redactor_->feed(chunk), emit);
}

void StderrTail::finish(const Emit& emit) {
    if (finished_) return;
    finished_ = true;
    take(redactor_->finish(), emit);
    if (!pending_.empty()) {
        std::string last;
        last.swap(pending_);
        take(last + "\n", emit);
    }
}

bool StderrTail::holding() const {
    if (finished_) return false;
    if (!pending_.empty()) return true;
    return redactor_->holds_input();
}

void StderrTail::take(std::string_view redacted, const Emit& emit) {
    // stderr has no notices to place: no cut is ever wanted, so none is left behind.
    (void)redactor_->take_cuts();
    // The redactor gives back what it no longer holds; whole lines of it are logged and kept, a part line waits.
    std::size_t pos = 0;
    for (;;) {
        const std::size_t nl = redacted.find('\n', pos);
        if (nl == std::string_view::npos) {
            pending_.append(redacted.substr(pos));
            return;
        }
        std::string line = pending_;
        pending_.clear();
        line.append(redacted.substr(pos, nl - pos));
        pos = nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        line = utf8_replaced(line);
        if (is_blank(line)) continue;
        if (emit) emit(line);
        lines_.push_back(std::move(line));
        if (lines_.size() > kStderrTailLines) lines_.pop_front();
    }
}

std::string StderrTail::said() const {
    // driver.py harness_ended: the last three non-blank lines, " | " between them, white space runs made one space.
    std::vector<const std::string*> last;
    for (auto it = lines_.rbegin(); it != lines_.rend() && last.size() < kStderrSaidLines; ++it) last.push_back(&*it);
    std::string joined;
    for (auto it = last.rbegin(); it != last.rend(); ++it) {
        if (!joined.empty()) joined += " | ";
        joined += **it;
    }
    std::string said;
    bool gap = false;
    for (char c : joined) {
        if (is_space(c)) {
            gap = !said.empty();
            continue;
        }
        if (gap) said.push_back(' ');
        gap = false;
        said.push_back(c);
    }
    // Characters as v1's Python counts them: code points, each a UTF-8 byte that is not a continuation byte.
    auto is_lead = [](char c) { return (static_cast<unsigned char>(c) & 0xC0u) != 0x80u; };
    std::size_t chars = 0;
    for (char c : said) chars += is_lead(c) ? 1 : 0;
    if (chars <= kStderrSaidChars) return said;
    // Its end is what matters: the last STDERR_SAID - 1 characters, from the first space in them, after an ellipsis
    // (all of them when there is no space).
    std::size_t start = said.size();
    for (std::size_t kept = 0; start > 0 && kept < kStderrSaidChars - 1;) {
        --start;
        if (is_lead(said[start])) ++kept;
    }
    std::string_view cut(said);
    cut.remove_prefix(start);
    const std::size_t sp = cut.find(' ');
    if (sp != std::string_view::npos) cut.remove_prefix(sp + 1);
    return "\u2026" + std::string(cut);
}

void DriverSessionManager::drain_stderr(Runtime& rt, const std::string& session_id, bool finish) {
    std::vector<std::string> lines;
    std::vector<proto::OversizedLine> over;
    if (finish && rt.proc) rt.proc->finish_stderr();
    if (rt.proc) rt.proc->take_stderr_lines(lines, over);
    if (lines.empty() && over.empty() && !(finish && rt.stderr_tail)) return;
    if (!rt.stderr_tail) rt.stderr_tail = std::make_unique<StderrTail>(make_turn_redactor());
    const std::string prefix =
        "nexus drivers[" + session_id + "]: " + std::string(harness_name(rt.snap.config.harness)) + " stderr: ";
    const StderrTail::Emit emit = [&](std::string_view line) { log_line(prefix + std::string(line)); };
    for (const auto& line : lines) {
        if (resume_refused(rt, line, true)) {
            lose_conversation(rt);
            (void)persist_session(rt.snap);  // one that fails is kept, and refuses the next open (store_failed)
        }
        rt.stderr_tail->add_line(line, emit);
    }
    // No byte of an over-limit line is kept or quoted: what part of a secret its first bytes hold cannot be known.
    for (const auto& o : over) {
        log_line(prefix + "a line passed the " + std::to_string(kMaxStderrLineBytes) + "-byte limit (" +
                 std::to_string(o.bytes) + " bytes of it read); it is not kept.");
    }
    if (finish) rt.stderr_tail->finish(emit);
}

void DriverSessionManager::note_stderr_hold(Runtime& rt, std::uint64_t now_ms) {
    rt.stderr_seen_ms = now_ms;
    if (!rt.stderr_tail || !rt.stderr_tail->holding()) {
        rt.stderr_holding_since_ms.reset();
    } else if (!rt.stderr_holding_since_ms) {
        rt.stderr_holding_since_ms = now_ms;
    }
}

std::string DriverSessionManager::stderr_ends(const Runtime& rt) {
    if (!rt.stderr_tail) return {};
    const std::string said = rt.stderr_tail->said();
    if (said.empty()) return {};
    return "; its stderr ends \"" + said + "\"";
}

} // namespace nexus::app::drivers
