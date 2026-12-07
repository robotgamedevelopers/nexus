// Engine Layer A11: Transcript, Markdown/Math, Inline Image Posters (#1098),
// Per-Bubble Centerline Perimeter Dash Snapping, and Knight Rider Bar / State Cursor (R239).
#pragma once

#include "status.h"
#include "sync.h"
#include "session_cursor.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::window {

using Status = nexus::app::store::Status;

// ---- Per-bubble rounded-rectangle centerline perimeter dash snapping ----

struct PendingDashPattern {
    bool draw = false;
    bool dashed = false;
    float width = 0.0f;
    float inset = 0.0f;
    float radius = 0.0f;
    float perimeter = 0.0f;
    float count = 0.0f;
    float period = 0.0f;
    float dash = 0.0f;
    float gap = 0.0f;
    float dash_offset = 0.0f;
};

PendingDashPattern compute_pending_dash_pattern(float size_x,
                                                float size_y,
                                                float stroke_width,
                                                float outer_radius,
                                                float dash_units,
                                                float gap_units,
                                                unsigned step) noexcept;

// ---- Image Validation, Cache & Issue #1098 Quote / Rich Clipboard ----

enum class ImageFormat : std::uint8_t {
    Unknown,
    Png,
    Jpeg,
    Gif,
    Webp,
};

struct ImageHeader {
    ImageFormat format = ImageFormat::Unknown;
    std::uint32_t width_px = 0;
    std::uint32_t height_px = 0;
};

const char* image_mime_type(ImageFormat fmt) noexcept;
ImageHeader inspect_image_header(const std::vector<std::uint8_t>& bytes) noexcept;

enum class ReplyImageState : std::uint8_t {
    Wanted,
    Fetching,
    Shown,
    Refused,
};

struct ReplyImageSlot {
    std::string key;      // e.g. session:path or blob_id
    std::string path;
    std::string blob_id;
    std::string alt;
    ReplyImageState state = ReplyImageState::Wanted;
    std::string refusal_reason;
    std::vector<std::uint8_t> original_bytes;
    ImageHeader header;
    std::uint64_t last_drawn_frame = 0;
    unsigned tries = 0;
};

class ReplyImageCache {
public:
    static constexpr std::size_t kMaxInFlight = 2;
    static constexpr unsigned kMaxTries = 3;
    static constexpr std::size_t kMaxHeldBytes = 64u * 1024u * 1024u;
    static constexpr std::size_t kMaxSlots = 256;
    static constexpr std::size_t kMaxPerReply = 8;

    const ReplyImageSlot& want(const std::string& key,
                               std::string path,
                               std::string blob_id,
                               std::string alt,
                               std::uint64_t frame);
    std::vector<std::string> issue_fetches();
    void deliver_blob(const std::string& key, std::vector<std::uint8_t> bytes);
    void deliver_refusal(const std::string& key, std::string reason);
    void deliver_unreachable(const std::string& key, std::string reason);
    void trim(std::uint64_t current_frame);
    void sync_with_window(sync::WindowSync& win, std::uint64_t current_frame);

    const ReplyImageSlot* find(const std::string& key) const noexcept;
    std::size_t in_flight_count() const noexcept;
    std::size_t held_bytes() const noexcept;

private:
    std::map<std::string, ReplyImageSlot> slots_;
    std::vector<std::string> order_;
};

struct QuotedImageRef {
    std::string path;
    std::string blob_id;
    std::string alt;
    std::vector<std::uint8_t> original_bytes;
    ImageHeader header;
};

struct DraftState {
    std::string text;
    std::size_t caret = 0;
    std::size_t selection_anchor = 0;
    std::vector<QuotedImageRef> quoted_images;
    std::vector<std::string> quoted_text_blocks;

    bool has_selection() const noexcept { return selection_anchor != caret; }
};

struct CopiedImagePayload {
    std::string alt;
    std::string path;
    std::string mime_type;
    std::uint32_t width_px = 0;
    std::uint32_t height_px = 0;
    std::vector<std::uint8_t> original_bytes;
};

struct ClipboardBundle {
    bool has_content = false;
    std::string plain_text;
    std::string markdown;
    std::string html;
    std::string rtf;
    std::vector<CopiedImagePayload> images;
};

// ---- Markdown, Math & Transcript Blocks ----

enum class TranscriptBlockKind : std::uint8_t {
    Paragraph,
    Heading,
    ListItem,
    Quote,
    CodeBlock,
    Table,
    MathDisplay,
    ImagePoster,
    Notice,
    SwitchBubble,
    CompactionBubble,
    OutOfCreditsBubble,
};

struct TranscriptBlock {
    std::uint64_t entry_id = 0;
    std::size_t block_index = 0;
    TranscriptBlockKind kind = TranscriptBlockKind::Paragraph;
    bool from_person = false;
    bool queued_or_held = false;
    std::string raw_markdown;
    std::string rendered_text;
    std::vector<std::vector<std::string>> table_rows;

    // Image poster fields (ImagePoster):
    std::string image_key;
    std::string image_path;
    std::string image_blob_id;
    std::string image_alt;
    ImageHeader image_header;
    std::vector<std::uint8_t> image_original_bytes;
};

struct TranscriptSelection {
    bool active = false;
    std::size_t start_block = 0;
    std::size_t start_char = 0;
    std::size_t end_block = 0;
    std::size_t end_char = 0;
};

std::string render_math_unicode(std::string_view latex_source);
std::vector<TranscriptBlock> parse_transcript_markdown(std::uint64_t entry_id,
                                                       std::string_view markdown,
                                                       bool from_person = false,
                                                       bool queued_or_held = false);

// Issue #1098 operations:
[[nodiscard]] Status quote_image_into_draft(DraftState& draft, const TranscriptBlock& image_block);
ClipboardBundle copy_image_at_original_resolution(const TranscriptBlock& image_block);
ClipboardBundle copy_mixed_selection(const TranscriptSelection& sel,
                                     const std::vector<TranscriptBlock>& blocks);

std::pair<float, float> fit_image_poster_bounds(std::uint32_t img_w,
                                                std::uint32_t img_h,
                                                float max_col_width_pt,
                                                float display_scale,
                                                float zoom_k) noexcept;

// ---- Knight Rider Bar & State Cursor (R239) ----

struct AnimationPolicy {
    bool idle_animations = true;
    bool reduce_motion = false;
    bool low_power_mode = false;
    double battery_animation_idle_sec = 0.0;
    double time_since_input_sec = 0.0;

    bool may_animate() const noexcept;
};

// R243: Transcript timeline that always commits visible open-turn streaming text before inserting
// slash-command notices so command output NEVER appears above already-displayed streaming text.
enum class TranscriptEntryKind : std::uint8_t {
    Person,
    Ai,
    Notice,
    Tool,
    Bus,
};

struct TranscriptEntry {
    std::uint64_t entry_id = 0;
    TranscriptEntryKind kind = TranscriptEntryKind::Ai;
    bool closed = true;
    bool continues = false;
    bool answer = false;
    bool from_person = false;
    std::string text;
};

// R244: Antigravity /usage formatter (never emits "Antigravity does not report usage").
std::string format_antigravity_usage(const sync::SessionMeter& meter);

class SessionTranscript {
public:
    void begin_ai_turn(std::uint64_t turn_id);
    void append_streaming_ai(std::uint64_t turn_id, std::string_view delta);
    void append_person_message(std::string text);
    void append_command_notice(std::string text,
                               bool is_answer = true,
                               std::string_view harness = {},
                               const sync::SessionMeter* meter = nullptr);
    void finish_ai_turn(std::uint64_t turn_id);
    void clear();

    bool has_open_turn() const noexcept { return open_turn_id_ != 0; }
    std::uint64_t open_turn_id() const noexcept { return open_turn_id_; }
    const std::string& streaming_text() const noexcept { return streaming_text_; }
    const std::vector<TranscriptEntry>& committed_entries() const noexcept { return entries_; }

    std::vector<TranscriptEntry> rendered_entries() const;
    std::vector<TranscriptBlock> rendered_blocks() const;

private:
    void commit_shown_streaming_chunk(bool cut = false);

    std::uint64_t next_id_ = 1;
    std::uint64_t open_turn_id_ = 0;
    std::uint64_t streaming_entry_id_ = 0;
    bool next_chunk_continues_ = false;
    std::string streaming_text_;
    std::vector<TranscriptEntry> entries_;
};

// R245: Knight Rider Bar hard-capped at <= 1/2 row width + grey overflow popup on right when clipped.
struct KnightRiderLayout {
    std::uint32_t requested_agents = 1;
    std::uint32_t rendered_lamps = 1;
    std::uint32_t overflow_count = 0;
    bool clipped = false;
    float bar_width_pt = 0.0f;
    float max_bar_width_pt = 0.0f;
};

KnightRiderLayout compute_knight_rider_layout(std::uint32_t requested_agents,
                                              float row_width_pt,
                                              float cell_width_pt = 17.3f,
                                              float gap_pt = 4.0f) noexcept;

struct KnightRiderRenderState {
    sync::CursorState cursor_state = sync::CursorState::None;
    sync::CursorLook look = sync::CursorLook::None;
    std::uint32_t requested_agents = 1;
    std::uint32_t lamp_count = 1;
    std::uint32_t overflow_count = 0;
    bool clipped = false;
    float bar_width_pt = 0.0f;
    std::string overflow_popup_text;
    bool animating = false;
    float lit_level = 0.0f;
    float scan_pos = 0.0f;       // [0 .. max(1, lamp_count - 1)]
    float nudge_flash = 0.0f;    // [0 .. 1]
    std::vector<float> lamp_levels;
};

class KnightRiderBar {
public:
    void set_row_width(float row_width_pt, float zoom_k = 1.0f) noexcept;
    void apply_sync_cursor(sync::CursorState state, std::uint32_t active_agents, bool suppressed_reset = false) noexcept;
    void apply_window_sync(const sync::WindowSync& win,
                           std::uint64_t session_id,
                           sync::LinkPhase phase,
                           std::uint64_t heard_ms_ago) noexcept;
    void on_optimistic_prompt_send() noexcept;
    // Returns true iff a nudge poke should be forwarded to the server (only when prompts wait).
    bool on_nudge(bool has_queued_prompts) noexcept;
    void tick(double dt_sec, const AnimationPolicy& anim);

    const KnightRiderRenderState& state() const noexcept { return state_; }

private:
    void recompute_layout();

    sync::CursorState raw_state_ = sync::CursorState::None;
    std::uint32_t agents_ = 0;
    float row_width_pt_ = 0.0f;
    float zoom_k_ = 1.0f;
    bool optimistic_working_ = false;
    double phase_sec_ = 0.0;
    float direction_ = 1.0f;
    double nudge_timer_sec_ = 0.0;
    KnightRiderRenderState state_;
};

}  // namespace nexus::app::window
