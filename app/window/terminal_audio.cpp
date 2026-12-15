#include "terminal_audio.h"

#include <algorithm>
#include <iterator>
#include <cctype>
#include <cmath>
#include <utility>

namespace nexus::app::window {

// ---- ScrollPhysics ----

void ScrollPhysics::set_bounds(float viewport_h, float content_h) noexcept {
    if (std::isfinite(viewport_h)) viewport_h_ = std::max(1.0f, viewport_h);
    if (std::isfinite(content_h)) content_h_ = std::max(0.0f, content_h);
    offset_ = std::clamp(offset_, 0.0f, max_offset());
}

void ScrollPhysics::set_offset(float y) noexcept {
    if (!std::isfinite(y)) return;
    offset_ = std::clamp(y, 0.0f, max_offset());
    velocity_ = 0.0f;
}

void ScrollPhysics::scroll_by(float delta_pt) noexcept {
    if (!std::isfinite(delta_pt)) return;
    offset_ = std::clamp(offset_ + delta_pt, 0.0f, max_offset());
}

void ScrollPhysics::fling(float velocity_pt_per_sec) noexcept {
    if (!std::isfinite(velocity_pt_per_sec)) return;
    velocity_ = std::clamp(velocity_pt_per_sec, -16000.0f, 16000.0f);
    allow_overshoot_ = true;
}

void ScrollPhysics::end_drag(bool enable_rubber_band) noexcept { allow_overshoot_ = enable_rubber_band; }

float ScrollPhysics::max_offset() const noexcept { return std::max(0.0f, content_h_ - viewport_h_); }

bool ScrollPhysics::moving() const noexcept {
    return std::abs(velocity_) > 1.0f || offset_ < 0.0f || offset_ > max_offset();
}

void ScrollPhysics::tick(double dt_sec, bool reduce_motion) noexcept {
    if (!std::isfinite(dt_sec) || dt_sec <= 0.0) return;
    const float max_y = max_offset();
    if (reduce_motion) {
        offset_ = std::clamp(offset_, 0.0f, max_y);
        velocity_ = 0.0f;
        return;
    }
    const double dt_ms = dt_sec * 1000.0;
    offset_ += velocity_ * static_cast<float>(dt_sec);
    // Spec 11.7 / 08: ~0.998 deceleration per ms during coast.
    velocity_ *= static_cast<float>(std::pow(0.994, dt_ms));
    if (std::abs(velocity_) < 1.0f) velocity_ = 0.0f;

    if (!allow_overshoot_) {
        offset_ = std::clamp(offset_, 0.0f, max_y);
        if (offset_ <= 0.0f || offset_ >= max_y) velocity_ = 0.0f;
        return;
    }
    if (offset_ < 0.0f) {
        offset_ *= static_cast<float>(std::exp(-18.0 * dt_sec));
        if (offset_ > -0.25f) offset_ = 0.0f;
        velocity_ *= 0.5f;
    } else if (offset_ > max_y) {
        const float over = offset_ - max_y;
        offset_ = max_y + over * static_cast<float>(std::exp(-18.0 * dt_sec));
        if (offset_ - max_y < 0.25f) offset_ = max_y;
        velocity_ *= 0.5f;
    }
}

// ---- TerminalTabView ----

namespace {
constexpr std::size_t kMaxTerminalCols = 1024u;
constexpr std::size_t kMaxTerminalRows = 1024u;
constexpr std::uint32_t kMinAudioSampleRate = 8000u;
constexpr std::uint32_t kMaxAudioSampleRate = 384000u;
}  // namespace

TerminalTabView::TerminalTabView(std::uint64_t held_id, std::size_t cols, std::size_t rows)
    : held_id_(held_id),
      cols_(std::clamp<std::size_t>(cols, 1u, kMaxTerminalCols)),
      rows_(std::clamp<std::size_t>(rows, 1u, kMaxTerminalRows)) {
    grid_.assign(rows_, std::vector<TerminalCell>(cols_, blank_cell_));
    sync_scroll_bounds();
}

void TerminalTabView::resize(std::size_t cols, std::size_t rows) {
    cols_ = std::clamp<std::size_t>(cols, 1u, kMaxTerminalCols);
    rows_ = std::clamp<std::size_t>(rows, 1u, kMaxTerminalRows);
    std::vector<std::vector<TerminalCell>> next(rows_, std::vector<TerminalCell>(cols_, blank_cell_));
    for (std::size_t r = 0; r < std::min(rows_, grid_.size()); ++r) {
        for (std::size_t c = 0; c < std::min(cols_, grid_[r].size()); ++c) {
            next[r][c] = grid_[r][c];
        }
    }
    grid_ = std::move(next);
    cur_row_ = std::min(cur_row_, rows_ - 1);
    cur_col_ = std::min(cur_col_, cols_ - 1);
    sync_scroll_bounds();
}

void TerminalTabView::set_cwd(std::string cwd) { cwd_ = std::move(cwd); }

void TerminalTabView::set_problem(std::string text) {
    has_problem_ = !text.empty();
    problem_text_ = std::move(text);
}

TerminalHandoverState TerminalTabView::export_handover(std::uint64_t tab_id) const {
    TerminalHandoverState st;
    st.tab_id = tab_id;
    st.held_id = held_id_;
    st.cols = cols_;
    st.rows = rows_;
    st.cur_row = cur_row_;
    st.cur_col = cur_col_;
    st.cur_fg = cur_fg_;
    st.cur_bg = cur_bg_;
    st.cur_bold = cur_bold_;
    st.title = title_;
    st.cwd = cwd_;
    st.has_problem = has_problem_;
    st.problem_text = problem_text_;
    st.scroll_offset = scroll_.offset();
    st.selection = selection_;
    st.scrollback = scrollback_;
    st.grid = grid_;
    st.parse_state = parse_state_;
    st.csi_buf = csi_buf_;
    st.osc_buf = osc_buf_;
    return st;
}

void TerminalTabView::restore_handover(const TerminalHandoverState& st) {
    held_id_ = st.held_id;
    cols_ = std::clamp<std::size_t>(st.cols, 1u, kMaxTerminalCols);
    rows_ = std::clamp<std::size_t>(st.rows, 1u, kMaxTerminalRows);
    scrollback_.clear();
    scrollback_.reserve(std::min<std::size_t>(st.scrollback.size(), kMaxScrollback));
    for (const auto& src_row : st.scrollback) {
        if (scrollback_.size() >= kMaxScrollback) break;
        std::vector<TerminalCell> row(cols_, blank_cell_);
        for (std::size_t c = 0; c < std::min(cols_, src_row.size()); ++c) {
            row[c] = src_row[c];
        }
        scrollback_.push_back(std::move(row));
    }
    grid_.assign(rows_, std::vector<TerminalCell>(cols_, blank_cell_));
    for (std::size_t r = 0; r < std::min(rows_, st.grid.size()); ++r) {
        for (std::size_t c = 0; c < std::min(cols_, st.grid[r].size()); ++c) {
            grid_[r][c] = st.grid[r][c];
        }
    }
    cur_row_ = std::min(st.cur_row, rows_ - 1);
    cur_col_ = std::min(st.cur_col, cols_ - 1);
    cur_fg_ = st.cur_fg;
    cur_bg_ = st.cur_bg;
    cur_bold_ = st.cur_bold;
    const auto ps_raw = static_cast<std::uint8_t>(st.parse_state);
    parse_state_ = ps_raw <= static_cast<std::uint8_t>(ParseState::Osc) ? st.parse_state : ParseState::Ground;
    csi_buf_ = st.csi_buf;
    osc_buf_ = st.osc_buf;
    title_ = st.title;
    cwd_ = st.cwd;
    has_problem_ = st.has_problem;
    problem_text_ = st.problem_text;
    selection_ = st.selection;
    sync_scroll_bounds();
    scroll_.set_offset(st.scroll_offset);
}

void TerminalTabView::newline() {
    cur_col_ = 0;
    if (cur_row_ + 1 < rows_) {
        ++cur_row_;
        return;
    }
    scrollback_.push_back(std::move(grid_.front()));
    if (scrollback_.size() > kMaxScrollback) scrollback_.erase(scrollback_.begin());
    grid_.erase(grid_.begin());
    grid_.emplace_back(cols_, blank_cell_);
    sync_scroll_bounds();
}

void TerminalTabView::put_char(char c) {
    if (c == '\r') {
        cur_col_ = 0;
        return;
    }
    if (c == '\n') {
        newline();
        return;
    }
    if (c == '\b') {
        if (cur_col_ > 0) --cur_col_;
        return;
    }
    if (c == '\t') {
        const std::size_t next_tab = std::min(cols_ - 1, ((cur_col_ / 8) + 1) * 8);
        cur_col_ = next_tab;
        return;
    }
    if (static_cast<unsigned char>(c) < 0x20) return;
    if (cur_col_ >= cols_) newline();
    grid_[cur_row_][cur_col_] = TerminalCell{c, cur_fg_, cur_bg_, cur_bold_};
    ++cur_col_;
}

void TerminalTabView::handle_csi(char final_ch, const std::string& params) {
    auto parse_int = [](const std::string& s, int def_val) {
        if (s.empty()) return def_val;
        int val = 0;
        constexpr int kMaxParam = 1000000;
        for (char c : s) {
            if (c >= '0' && c <= '9') {
                const int d = c - '0';
                if (val > (kMaxParam - d) / 10) {
                    val = kMaxParam;
                } else {
                    val = val * 10 + d;
                }
            }
        }
        return val;
    };
    if (final_ch == 'J') {
        const int mode = parse_int(params, 0);
        if (mode == 2) {
            grid_.assign(rows_, std::vector<TerminalCell>(cols_, blank_cell_));
            cur_row_ = 0;
            cur_col_ = 0;
        }
    } else if (final_ch == 'K') {
        for (std::size_t c = cur_col_; c < cols_; ++c) grid_[cur_row_][c] = blank_cell_;
    } else if (final_ch == 'H' || final_ch == 'f') {
        const std::size_t semi = params.find(';');
        const int r = (semi == std::string::npos) ? parse_int(params, 1) : parse_int(params.substr(0, semi), 1);
        const int c = (semi == std::string::npos) ? 1 : parse_int(params.substr(semi + 1), 1);
        cur_row_ = std::min(rows_ - 1, static_cast<std::size_t>(std::max(0, r - 1)));
        cur_col_ = std::min(cols_ - 1, static_cast<std::size_t>(std::max(0, c - 1)));
    } else if (final_ch == 'm') {
        const int code = parse_int(params, 0);
        if (code == 0) {
            cur_fg_ = 0xF3F3F3FFu;
            cur_bg_ = 0x0C0F13FFu;
            cur_bold_ = false;
        } else if (code == 1) {
            cur_bold_ = true;
        } else if (code >= 30 && code <= 37) {
            static constexpr std::uint32_t kAnsi8[] = {0x1E1E1EFFu, 0xEA3D38FFu, 0x4EC96BFFu, 0xE5C07BFFu,
                                                       0x5CB4EFFF, 0xC678DDFFu, 0x56B6C2FFu, 0xF3F3F3FFu};
            cur_fg_ = kAnsi8[code - 30];
        }
    }
}

void TerminalTabView::feed_output(std::string_view bytes) {
    for (char c : bytes) {
        switch (parse_state_) {
        case ParseState::Ground:
            if (c == '\x1b') {
                parse_state_ = ParseState::Esc;
            } else {
                put_char(c);
            }
            break;
        case ParseState::Esc:
            if (c == '[') {
                parse_state_ = ParseState::Csi;
                csi_buf_.clear();
            } else if (c == ']') {
                parse_state_ = ParseState::Osc;
                osc_buf_.clear();
            } else {
                parse_state_ = ParseState::Ground;
            }
            break;
        case ParseState::Csi:
            if (static_cast<unsigned char>(c) >= 0x40 && static_cast<unsigned char>(c) <= 0x7E) {
                handle_csi(c, csi_buf_);
                parse_state_ = ParseState::Ground;
            } else {
                if (csi_buf_.size() < 4096u) csi_buf_.push_back(c);
            }
            break;
        case ParseState::Osc:
            if (c == '\x07') {
                if (osc_buf_.rfind("0;", 0) == 0 || osc_buf_.rfind("2;", 0) == 0) {
                    title_ = osc_buf_.substr(2);
                } else if (osc_buf_.rfind("7;", 0) == 0) {
                    std::string uri = osc_buf_.substr(2);
                    if (uri.rfind("file://", 0) == 0) {
                        const std::size_t slash = uri.find('/', 7);
                        cwd_ = (slash == std::string::npos) ? std::string("/") : uri.substr(slash);
                    } else {
                        cwd_ = std::move(uri);
                    }
                }
                parse_state_ = ParseState::Ground;
            } else {
                if (osc_buf_.size() < 65536u) osc_buf_.push_back(c);
            }
            break;
        }
    }
}

std::size_t TerminalTabView::total_lines() const noexcept { return scrollback_.size() + grid_.size(); }

std::string TerminalTabView::line_text(std::size_t line_idx) const {
    if (line_idx >= total_lines()) return {};
    const auto& row = (line_idx < scrollback_.size()) ? scrollback_[line_idx] : grid_[line_idx - scrollback_.size()];
    std::string out;
    out.reserve(row.size());
    for (const TerminalCell& c : row) out.push_back(c.ch);
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

const TerminalCell& TerminalTabView::cell_at(std::size_t visible_row, std::size_t col) const noexcept {
    if (visible_row >= rows_ || col >= cols_) return blank_cell_;
    return grid_[visible_row][col];
}

std::vector<TerminalMatch> TerminalTabView::find_matches(std::string_view query) const {
    std::vector<TerminalMatch> matches;
    if (query.empty()) return matches;
    const std::size_t total = total_lines();
    for (std::size_t line = 0; line < total; ++line) {
        const std::string text = line_text(line);
        std::size_t pos = 0;
        while ((pos = text.find(query, pos)) != std::string::npos) {
            matches.push_back(TerminalMatch{line, pos, query.size()});
            pos += query.size();
        }
    }
    return matches;
}

void TerminalTabView::set_selection(std::size_t l0, std::size_t c0, std::size_t l1, std::size_t c1) {
    selection_ = TerminalSelection{true, l0, c0, l1, c1};
}

void TerminalTabView::clear_selection() { selection_ = TerminalSelection{}; }

std::string TerminalTabView::copy_selection() const {
    if (!selection_.active || total_lines() == 0) return {};
    std::size_t l0 = std::min(selection_.start_line, selection_.end_line);
    std::size_t l1 = std::min(total_lines() - 1, std::max(selection_.start_line, selection_.end_line));
    std::string out;
    for (std::size_t l = l0; l <= l1; ++l) {
        const std::string t = line_text(l);
        if (!out.empty()) out.push_back('\n');
        std::size_t c0 = 0;
        std::size_t c1 = t.size();
        if (l == l0 && l0 == l1) {
            c0 = std::min(selection_.start_col, selection_.end_col);
            c1 = std::min(t.size(), std::max(selection_.start_col, selection_.end_col));
        } else if (l == l0) {
            c0 = std::min(t.size(), selection_.start_line <= selection_.end_line ? selection_.start_col : selection_.end_col);
        } else if (l == l1) {
            c1 = std::min(t.size(), selection_.start_line <= selection_.end_line ? selection_.end_col : selection_.start_col);
        }
        if (c1 > c0) out += t.substr(c0, c1 - c0);
    }
    return out;
}

void TerminalTabView::sync_scroll_bounds() noexcept {
    constexpr float kLinePt = 18.0f;
    scroll_.set_bounds(static_cast<float>(rows_) * kLinePt, static_cast<float>(total_lines()) * kLinePt);
}

// ---- UiAudioEngine (09-sound.md) ----

PackedCue pack_cue(const CueSpec& spec) noexcept {
    PackedCue out{};
    if (!std::isfinite(spec.gain) || !std::isfinite(spec.duration_ms) ||
        spec.gain <= 0.0f || spec.duration_ms <= 0.0f) {
        return out;
    }
    auto clamp_u64 = [](double val, std::uint64_t hi) {
        if (!std::isfinite(val) || val <= 0.0) return std::uint64_t{0};
        if (val >= static_cast<double>(hi)) return hi;
        const auto r = static_cast<std::uint64_t>(std::llround(val));
        return std::min(hi, r);
    };
    const std::uint64_t fhz = clamp_u64(spec.from_hz, 65535);
    const std::uint64_t thz = clamp_u64(spec.to_hz, 65535);
    const std::uint64_t dur = clamp_u64(spec.duration_ms, 8191);
    const std::uint64_t notes = std::clamp<std::uint64_t>(spec.notes, 1, 4) - 1;
    const std::uint64_t syn = spec.synth ? 1ULL : 0ULL;
    const std::uint64_t gn = std::max<std::uint64_t>(1, clamp_u64(static_cast<double>(spec.gain) * 65535.0, 65535));
    out.word = fhz | (thz << 16) | (dur << 32) | (notes << 45) | (syn << 47) | (gn << 48);
    return out;
}

CueSpec unpack_cue(PackedCue packed) noexcept {
    CueSpec s{};
    if (packed.word == 0) return s;
    s.from_hz = static_cast<float>(packed.word & 65535ULL);
    s.to_hz = static_cast<float>((packed.word >> 16) & 65535ULL);
    s.duration_ms = static_cast<float>((packed.word >> 32) & 8191ULL);
    s.notes = static_cast<std::uint8_t>(((packed.word >> 45) & 3ULL) + 1);
    s.synth = ((packed.word >> 47) & 1ULL) != 0;
    s.gain = static_cast<float>((packed.word >> 48) & 65535ULL) / 65535.0f;
    return s;
}

SynthesizedCue synthesize_cue(const CueSpec& spec, std::uint32_t sample_rate) {
    SynthesizedCue out;
    out.sample_rate = std::clamp<std::uint32_t>(sample_rate, kMinAudioSampleRate, kMaxAudioSampleRate);
    const PackedCue p = pack_cue(spec);
    if (p.word == 0) return out;
    const CueSpec u = unpack_cue(p);
    const std::uint32_t len =
        std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::llround(u.duration_ms * out.sample_rate / 1000.0)));
    out.samples.resize(len);
    constexpr double kPi = 3.14159265358979323846;
    double phase = 0.0;
    const double notes_d = static_cast<double>(u.notes);
    for (std::uint32_t i = 0; i < len; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(len);
        double hz = u.from_hz + t * (u.to_hz - u.from_hz);
        auto strike = [](double at) { return std::min(1.0, at * 10.0) * (1.0 - at) * (1.0 - at); };
        double amp = strike(t);
        if (u.notes > 1) {
            const double at = t * notes_d;
            const double note = std::min(notes_d - 1.0, std::floor(at));
            hz = u.from_hz + (u.to_hz - u.from_hz) * note / (notes_d - 1.0);
            amp = strike(at - note);
        }
        double wave = std::sin(phase);
        if (u.synth) {
            wave = 0.55 * wave + 0.25 * std::sin(phase * 1.501) + 0.14 * std::sin(phase * 2.008) +
                   0.06 * std::sin(phase * 3.0);
            if (u.notes == 1) {
                const double sh = std::sin(kPi * t);
                amp = sh * sh;
            }
        }
        phase += 2.0 * kPi * hz / static_cast<double>(out.sample_rate);
        const float v = static_cast<float>(wave * amp * static_cast<double>(u.gain));
        out.samples[i] = v;
        out.peak_abs = std::max(out.peak_abs, std::abs(v));
    }
    return out;
}

CueSpec default_cue_for(CueSlot slot) noexcept {
    switch (slot) {
    case CueSlot::Tab: return CueSpec{392.0f, 330.0f, 45.0f, 0.045f, 1, false, 0.0f};
    case CueSlot::Select: return CueSpec{523.25f, 659.25f, 55.0f, 0.055f, 1, true, 0.0f};
    case CueSlot::Send: return CueSpec{440.0f, 659.25f, 70.0f, 0.065f, 1, true, 0.0f};
    case CueSlot::Open: return CueSpec{330.0f, 523.25f, 90.0f, 0.050f, 1, true, 0.0f};
    case CueSlot::Close: return CueSpec{587.33f, 293.66f, 110.0f, 0.055f, 2, true, 0.0f};
    case CueSlot::Copy: return CueSpec{880.0f, 660.0f, 50.0f, 0.045f, 1, false, 0.0f};
    case CueSlot::Step: return CueSpec{300.0f, 260.0f, 24.0f, 0.012f, 1, false, 0.0f};
    case CueSlot::Nudge: return CueSpec{523.25f, 783.99f, 95.0f, 0.070f, 2, true, 0.0f};
    case CueSlot::Discard: return CueSpec{311.13f, 220.0f, 80.0f, 0.045f, 1, false, 0.0f};
    case CueSlot::Confirm: return CueSpec{440.0f, 587.33f, 80.0f, 0.060f, 1, true, 0.0f};
    case CueSlot::Startup: return CueSpec{220.0f, 440.0f, 320.0f, 0.080f, 1, true, 0.0f};
    case CueSlot::SignIn: return CueSpec{392.0f, 783.99f, 220.0f, 0.120f, 3, true, 0.0f};
    }
    return CueSpec{};
}

void UiAudioEngine::set_slot(CueSlot slot, CueSpec spec) {
    const std::size_t idx = static_cast<std::size_t>(slot);
    if (idx >= std::size(slot_specs_)) return;
    slot_specs_[idx] = spec;
}

bool UiAudioEngine::play(CueSlot slot, bool draws_content, double now_sec, std::uint32_t sample_rate) {
    // Locked window invariant (client_lock.h): ZERO audio leaks while locked!
    if (!draws_content || muted_) {
        ++suppressed_count_;
        return false;
    }
    const std::size_t idx = static_cast<std::size_t>(slot);
    if (idx >= std::size(slot_specs_)) return false;
    CueSpec spec = slot_specs_[idx];
    if (!std::isfinite(spec.gain) || !std::isfinite(spec.duration_ms) ||
        spec.gain <= 0.0f || spec.duration_ms <= 0.0f) {
        return false;
    }
    // Gentle ducking on rapid bursts (< 60 ms since previous cue) + 5 ms tail crossfade.
    if (std::isfinite(now_sec) && now_sec - last_play_sec_ < 0.060) {
        spec.gain *= 0.65f;
    }
    SynthesizedCue pcm = synthesize_cue(spec, sample_rate);
    const std::size_t fade_samples = std::min<std::size_t>(
        pcm.samples.size(),
        static_cast<std::size_t>((static_cast<std::uint64_t>(pcm.sample_rate) * 5ULL) / 1000ULL));
    for (std::size_t i = 0; i < fade_samples; ++i) {
        const float ramp = static_cast<float>(i) / static_cast<float>(std::max<std::size_t>(1, fade_samples));
        pcm.samples[i] *= ramp;
    }
    last_play_sec_ = now_sec;
    ++played_count_;
    if (sink_) sink_(slot, pcm);
    return true;
}

}  // namespace nexus::app::window
