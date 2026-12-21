// Engine Layer A11: Held-PTY Terminal Tab View, Kinetic Scroll Physics,
// and Subtle UI Audio Cue Synthesizer & Session Policy (docs/ui-spec/09-sound.md, docs/terminals.md).
#pragma once

#include "status.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::window {

using Status = nexus::app::store::Status;

// ---- Kinetic Scroll Physics (08-indicators-motion-scroll.md, 11.7) ----

class ScrollPhysics {
public:
    void set_bounds(float viewport_h, float content_h) noexcept;
    void set_offset(float y) noexcept;
    void scroll_by(float delta_pt) noexcept;
    void fling(float velocity_pt_per_sec) noexcept;
    void end_drag(bool enable_rubber_band) noexcept;
    void tick(double dt_sec, bool reduce_motion) noexcept;

    float offset() const noexcept { return offset_; }
    float max_offset() const noexcept;
    float velocity() const noexcept { return velocity_; }
    bool moving() const noexcept;

private:
    float viewport_h_ = 400.0f;
    float content_h_ = 400.0f;
    float offset_ = 0.0f;
    float velocity_ = 0.0f;
    bool allow_overshoot_ = false;
};

// ---- Held-PTY Terminal Tab View ----

struct TerminalCell {
    char ch = ' ';
    std::uint32_t fg = 0xF3F3F3FFu;
    std::uint32_t bg = 0x0C0F13FFu;
    bool bold = false;
};

struct TerminalMatch {
    std::size_t line = 0;
    std::size_t col = 0;
    std::size_t len = 0;
};

struct TerminalSelection {
    bool active = false;
    std::size_t start_line = 0;
    std::size_t start_col = 0;
    std::size_t end_line = 0;
    std::size_t end_col = 0;
};

enum class TerminalParseState : std::uint8_t { Ground, Esc, Csi, Osc };

struct TerminalHandoverState {
    std::uint64_t tab_id = 0;
    std::uint64_t held_id = 0;
    std::size_t cols = 80;
    std::size_t rows = 24;
    std::size_t cur_row = 0;
    std::size_t cur_col = 0;
    std::uint32_t cur_fg = 0xF3F3F3FFu;
    std::uint32_t cur_bg = 0x0C0F13FFu;
    bool cur_bold = false;
    std::string title;
    std::string cwd;
    bool has_problem = false;
    std::string problem_text;
    float scroll_offset = 0.0f;
    TerminalSelection selection;
    std::vector<std::vector<TerminalCell>> scrollback;
    std::vector<std::vector<TerminalCell>> grid;
    TerminalParseState parse_state = TerminalParseState::Ground;
    std::string csi_buf;
    std::string osc_buf;
};

class TerminalTabView {
public:
    explicit TerminalTabView(std::uint64_t held_id = 0, std::size_t cols = 80, std::size_t rows = 24);

    std::uint64_t held_id() const noexcept { return held_id_; }
    void resize(std::size_t cols, std::size_t rows);
    void feed_output(std::string_view bytes);

    std::size_t cols() const noexcept { return cols_; }
    std::size_t rows() const noexcept { return rows_; }
    std::size_t total_lines() const noexcept;
    std::size_t cursor_row() const noexcept { return cur_row_; }
    std::size_t cursor_col() const noexcept { return cur_col_; }
    const std::string& title() const noexcept { return title_; }
    const std::string& cwd() const noexcept { return cwd_; }
    void set_cwd(std::string cwd);
    bool problem() const noexcept { return has_problem_; }
    const std::string& problem_text() const noexcept { return problem_text_; }
    void set_problem(std::string text);

    TerminalHandoverState export_handover(std::uint64_t tab_id) const;
    void restore_handover(const TerminalHandoverState& st);

    std::string line_text(std::size_t line_idx) const;
    const TerminalCell& cell_at(std::size_t visible_row, std::size_t col) const noexcept;

    // Scrollback search & selection copy:
    std::vector<TerminalMatch> find_matches(std::string_view query) const;
    void set_selection(std::size_t l0, std::size_t c0, std::size_t l1, std::size_t c1);
    void clear_selection();
    std::string copy_selection() const;

    ScrollPhysics& scroll() noexcept { return scroll_; }
    const ScrollPhysics& scroll() const noexcept { return scroll_; }

private:
    void newline();
    void put_char(char c);
    void handle_csi(char final_ch, const std::string& params);
    void sync_scroll_bounds() noexcept;

    std::uint64_t held_id_ = 0;
    std::size_t cols_ = 80;
    std::size_t rows_ = 24;
    static constexpr std::size_t kMaxScrollback = 4096;

    std::vector<std::vector<TerminalCell>> scrollback_;
    std::vector<std::vector<TerminalCell>> grid_;
    std::size_t cur_row_ = 0;
    std::size_t cur_col_ = 0;
    std::uint32_t cur_fg_ = 0xF3F3F3FFu;
    std::uint32_t cur_bg_ = 0x0C0F13FFu;
    bool cur_bold_ = false;

    using ParseState = TerminalParseState;
    ParseState parse_state_ = ParseState::Ground;
    std::string csi_buf_;
    std::string osc_buf_;
    std::string title_;
    std::string cwd_;
    bool has_problem_ = false;
    std::string problem_text_;

    ScrollPhysics scroll_;
    TerminalSelection selection_;
    TerminalCell blank_cell_{};
};

// ---- UI Audio Cue Synthesizer & Session Integration (09-sound.md) ----

enum class CueSlot : std::uint8_t {
    Tab,
    Select,
    Send,
    Open,
    Close,
    Copy,
    Step,
    Nudge,
    Discard,
    Confirm,
    Startup,
    SignIn,
};

struct CueSpec {
    float from_hz = 0.0f;
    float to_hz = 0.0f;
    float duration_ms = 0.0f;
    float gain = 0.0f;
    std::uint8_t notes = 1;
    bool synth = false;
    float gap_ms = 0.0f;
};

struct PackedCue {
    std::uint64_t word = 0;
};

struct SynthesizedCue {
    std::uint32_t sample_rate = 48000;
    float peak_abs = 0.0f;
    std::vector<float> samples;
};

PackedCue pack_cue(const CueSpec& spec) noexcept;
CueSpec unpack_cue(PackedCue packed) noexcept;
SynthesizedCue synthesize_cue(const CueSpec& spec, std::uint32_t sample_rate = 48000);
CueSpec default_cue_for(CueSlot slot) noexcept;

// One 48 kHz mono voice rendered to interleaved stereo. The output owns
// synchronization. Rendering neither allocates nor frees sample buffers.
class CueMixer {
public:
    void submit(SynthesizedCue pcm);
    void render(float* stereo, std::size_t frames) noexcept;
    // Device loss may retain only the newest request not yet rendered.
    void discard_playing() noexcept;
    void clear() noexcept;
    bool busy() const noexcept { return pending() || cursor_ < current_.samples.size() || fade_left_; }
    bool pending() const noexcept { return pending_; }

private:
    SynthesizedCue next_, current_, fading_;
    bool pending_ = false;
    std::size_t cursor_ = 0, fading_cursor_ = 0, fade_left_ = 0;
    float gain_ = 1.f, fading_gain_ = 1.f;
};

class UiAudioEngine {
public:
    using SinkFn = std::function<void(CueSlot slot, SynthesizedCue pcm)>;

    void set_sink(SinkFn sink) { sink_ = std::move(sink); }
    void set_slot(CueSlot slot, CueSpec spec);
    // Resolve the selected conversation at cue time, including the first sound after a tab change.
    void set_conversation_quiet(std::function<bool()> quiet) { quiet_ = std::move(quiet); }
    bool conversation_quiet() const { return quiet_ && quiet_(); }
    void set_muted(bool muted) noexcept { muted_ = muted; }
    bool muted() const noexcept { return muted_; }

    // Triggers a cue ONLY when window is unlocked (`draws_content == true`) and gain > 0.
    // CueMixer handles ducking only when a cue actually interrupts playback.
    bool play(CueSlot slot, bool draws_content, double now_sec, std::uint32_t sample_rate = 48000);
    std::uint64_t played_count() const noexcept { return played_count_; }
    std::uint64_t suppressed_count() const noexcept { return suppressed_count_; }

private:
    CueSpec slot_specs_[12] = {
        default_cue_for(CueSlot::Tab),     default_cue_for(CueSlot::Select),
        default_cue_for(CueSlot::Send),    default_cue_for(CueSlot::Open),
        default_cue_for(CueSlot::Close),   default_cue_for(CueSlot::Copy),
        default_cue_for(CueSlot::Step),    default_cue_for(CueSlot::Nudge),
        default_cue_for(CueSlot::Discard), default_cue_for(CueSlot::Confirm),
        default_cue_for(CueSlot::Startup), default_cue_for(CueSlot::SignIn),
    };
    SinkFn sink_;
    std::function<bool()> quiet_;
    bool muted_ = false;
    std::uint64_t played_count_ = 0;
    std::uint64_t suppressed_count_ = 0;
};

}  // namespace nexus::app::window
