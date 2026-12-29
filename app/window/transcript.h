// Engine Layer A11: Transcript, Markdown/Math, Inline Image Posters (#1098),
// Per-Bubble Centerline Perimeter Dash Snapping, and Knight Rider Bar / State Cursor (R239).
#pragma once

#include "status.h"
#include "sync.h"
#include "session_cursor.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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
    std::string refusal_reason;  // a code, never words: scripts/views/reply_images.star words it
    std::vector<std::uint8_t> original_bytes;
    ImageHeader header;
    std::uint64_t last_drawn_frame = 0;
    std::uint64_t version = 0;   // shown: another each time bytes came, for whoever keeps something made of them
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
    // Lets go of the shown images the newest frame that drew any did not draw, the least recently drawn first, until
    // what is held is within kMaxHeldBytes; and past kMaxSlots, of the refusals it did not draw. Never of one asked for.
    // One drawn again is asked for again, and the server reads its file again (v1.0.80 src/reply_images.cpp trim).
    void trim();
    void sync_with_window(sync::WindowSync& win);

    const ReplyImageSlot* find(const std::string& key) const noexcept;
    std::size_t in_flight_count() const noexcept;
    std::size_t held_bytes() const noexcept;

private:
    std::map<std::string, ReplyImageSlot> slots_;
    std::vector<std::string> order_;     // those wanted, oldest first
    std::uint64_t newest_frame_ = 0;     // the newest frame that drew an image
    std::uint64_t versions_ = 0;
};

enum class QuotedFileState : std::uint8_t { Ready = 0, Loading = 1, Failed = 2 };

struct QuotedImageRef {
    std::string path;
    std::string blob_id;
    std::string alt;
    std::vector<std::uint8_t> original_bytes;
    ImageHeader header;
    // A pasted or dropped file. The defaults are a ready image.
    QuotedFileState file_state = QuotedFileState::Ready;
    std::string file_error{};
    std::uint64_t file_load = 0;
    // A pasted or dropped file's bytes, shared with its upload. A quoted image has none and keeps original_bytes.
    std::shared_ptr<const std::vector<std::uint8_t>> file_bytes{};
};

inline const std::vector<std::uint8_t>& quoted_bytes(const QuotedImageRef& image) {
    return image.file_bytes ? *image.file_bytes : image.original_bytes;
}

inline bool ready_image(const QuotedImageRef& image) noexcept { return image.file_state == QuotedFileState::Ready; }

// A message that was sent and came back to the prompt: how much of what is held there is its.
struct ReturnedMessage {
    std::uint64_t order = 0;     // when it was pressed, among the session's others (composer.h pressed_after)
    std::uint64_t bytes = 0;     // of the held text, without the blank line after it
    std::uint64_t images = 0;
};

struct DraftState {
    std::string text;
    std::string held_text{};   // held above the prompt until it is sent (composer.h), its lines one text
    std::vector<ReturnedMessage> returned{};   // the messages held_text and quoted_images begin with, in the order pressed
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
    ImageFallback,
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
// session_id: the conversation the text is from. An image the text names by its path gets the blob id
// sync::reply_image_blob_id(session_id, path), which the server reads only from that session's project;
// with session_id 0 (no conversation) an image block names no blob.
std::vector<TranscriptBlock> parse_transcript_markdown(std::uint64_t entry_id,
                                                       std::string_view markdown,
                                                       bool from_person = false,
                                                       bool queued_or_held = false,
                                                       std::uint64_t session_id = 0);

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
    bool peer = false;
    bool compaction = false;
    std::string text;
};

// R254 (v1.0.42 8e89e925): Command-H hide mode and peer-talk visibility (`PeerShown`).
enum class PeerShown : std::uint8_t {
    Hidden,
    Ask,
    Undecided,
};

enum class PeerTalkMode : std::uint8_t {
    Show,  // v1.0.42 stock: AI prose in peer turns stays visible; Bus/Tool entries hide by `kinds`.
    Fold,  // explicit fold: peer entries hide completely except an AI question ending a peer turn.
};

struct HideModeConfig {
    bool enabled = true;
    PeerTalkMode peer_talk = PeerTalkMode::Show;
    std::vector<TranscriptEntryKind> kinds{TranscriptEntryKind::Tool, TranscriptEntryKind::Bus};
    std::vector<std::string> notice_fragments;
    std::vector<std::string> hidden_tool_prefixes{
        "Agent:", "SendMessage:", "mcp__nexus__nexus_bus_send:", "nexus_bus_send:"};
    bool show_tools = true;
    bool show_notices = true;

    bool hides_entry(const TranscriptEntry& e) const;
};

bool entry_asks_question(std::string_view reply);
PeerShown peer_shown(const std::vector<TranscriptEntry>& transcript,
                     std::size_t i,
                     bool busy,
                     bool growing_peer) noexcept;

struct TranscriptHandoverState {
    std::uint64_t next_id = 1;
    std::uint64_t open_turn_id = 0;
    std::uint64_t streaming_entry_id = 0;
    bool next_chunk_continues = false;
    std::string streaming_text;
    float scroll_y = 0.0f;
    std::vector<TranscriptEntry> entries;
    bool following_latest = true;
    bool unread_tail = false;
};

// R258 (v1.0.43 bf4c8464): Cross-mode transcript item spacing & height cache so toggling Cmd+H never shuffles
// adjacent AI blocks when nothing visible changes between hide mode on and off.
struct TranscriptSpacingStyle {
    float line_pitch = 39.76f;
    float entry_gap = 44.8f;
};

struct TranscriptLayoutItem {
    std::uint64_t entry_id = 0;
    TranscriptEntryKind kind = TranscriptEntryKind::Ai;
    std::uint32_t entry_count = 1;
    std::uint32_t piece_count = 1;
    bool continues_reply = false;
    bool growing = false;
    float gap_above = 0.0f;
    float height = 0.0f;
    float top = 0.0f;
    float bottom = 0.0f;
    std::string text;
};

struct TranscriptModeLayout {
    float width = 0.0f;
    bool hide_mode = true;
    float total_height = 0.0f;
    std::vector<TranscriptLayoutItem> items;
};

struct TranscriptLayoutCache {
    TranscriptModeLayout items;         // hide_mode == false
    TranscriptModeLayout hidden_items;  // hide_mode == true

    void clear() noexcept {
        items = TranscriptModeLayout{};
        hidden_items = TranscriptModeLayout{};
    }
};

// R257 (v1.0.43 7bbd9d29): Window-side Out-of-credits bubble metadata (suppression uses sync::shows_out_of_credits).
struct OutOfCreditsStatus {
    bool out = false;
    std::uint64_t reset_at = 0;
    std::string account;
};

// R244: Antigravity /usage formatter (never emits "Antigravity does not report usage").
std::string format_antigravity_usage(const sync::SessionMeter& meter);

// v1.0.44 (78d29433): /agents short model name and Markdown table formatter matching server/conversation.star &
// Hub::applyMessage (effective parent model/effort resolution + true child_count > 1024 overflow handling).
std::string short_agent_model_name(std::string_view model);
std::string format_agents_table(const sync::SessionAgentsRecord& rec,
                                const std::map<std::string, std::string>& default_efforts = {},
                                const std::vector<std::string>& catalog_order = {});

struct TranscriptViewport {
    std::size_t first_line = 0;
    std::size_t end_line = 0;
    std::size_t line_count = 0;
    float scroll_y = 0.0f;
    float max_scroll_y = 0.0f;
};

struct TranscriptLineRange {
    std::uint64_t entry_id = 0;
    std::size_t begin = 0;
    std::size_t end = 0;
};

class SessionTranscript {
public:
    void begin_ai_turn(std::uint64_t turn_id);
    void append_streaming_ai(std::uint64_t turn_id, std::string_view delta);
    // R255 (v1.0.42 7d701c36): seal an open assistant text block at ACP/Grok step boundaries.
    void end_ai_text_block(std::uint64_t turn_id);
    void append_person_message(std::string text);
    void append_bus_message(std::string text, bool peer = true);
    void append_tool_line(std::string text, bool peer = false);
    void append_peer_ai(std::string text, bool continues = false);
    // A finished piece of the AI's text, as synced; `continues`: it goes on the block a message cut before it.
    void append_sealed_ai(std::uint64_t turn_id, std::string text, bool continues);
    void append_command_notice(std::string text,
                               bool is_answer = true,
                               std::string_view harness = {},
                               const sync::SessionMeter* meter = nullptr);
    void finish_ai_turn(std::uint64_t turn_id);
    void clear();

    void set_scroll_y(float y) noexcept;
    void scroll_to(float y, float max_y) noexcept;
    void jump_to_latest() noexcept;
    bool has_unread_tail() const noexcept { return unread_tail_; }
    float scroll_y() const noexcept { return scroll_y_; }

    bool has_open_turn() const noexcept { return open_turn_id_ != 0; }
    std::uint64_t open_turn_id() const noexcept { return open_turn_id_; }
    const std::string& streaming_text() const noexcept { return streaming_text_; }
    const std::vector<TranscriptEntry>& committed_entries() const noexcept { return entries_; }

    // The raster text fallback uses fixed cells. This index stores byte ranges and
    // returns only the rows intersecting the viewport. Views borrow transcript text.
    static constexpr float kViewportCellWidth = 8.0f;
    static constexpr float kViewportLineHeight = 20.0f;
    TranscriptViewport viewport(const HideModeConfig& cfg, float width, float height) const;
    std::string_view viewport_line(std::size_t line) const noexcept;
    // Records dimensions from bytes already authorized for this session and path.
    bool preload_reply_image(std::string path, const std::vector<std::uint8_t>& bytes);
    void set_reply_image_column_fraction(float fraction) noexcept;
    float viewport_line_top(std::size_t line) const noexcept;
    std::size_t viewport_line_at(double content_y) const noexcept;
    std::pair<float, float> viewport_poster_size(std::size_t line) const noexcept;
    // A usage card aligns balances without inserting spaces into copied text.
    struct BalanceLayout {
        std::size_t byte = std::string_view::npos;
        std::size_t column = 0;
        std::size_t padding = 0;
    };
    BalanceLayout viewport_balance(std::size_t line) const noexcept;
    float viewport_cell_at(std::size_t line, std::size_t byte) const noexcept;
    TranscriptBlockKind viewport_line_kind(std::size_t line) const noexcept;
    // The find corpus and byte ranges share the viewport's visibility index.
    std::uint64_t viewport_revision() const noexcept { return viewport_revision_; }
    std::size_t viewport_entry_count() const noexcept { return entries_.size() + 1; }
    std::pair<std::uint64_t, std::string_view> viewport_entry(std::size_t entry_index) const noexcept;
    TranscriptLineRange viewport_line_range(std::size_t line) const noexcept;
    void reveal_viewport_match(std::uint64_t entry_id, std::size_t offset,
                               const TranscriptViewport& viewport, float height);

    void adopt_synced_content(SessionTranscript&& next) { adopt_synced_content(std::move(next), 0); }
    // `next` is what stands after the first `base` entries, which are the ones there are (continuing()).
    // `older`: so many of them are older than all it had, and nothing new.
    void adopt_synced_content(SessionTranscript&& next, std::size_t base, std::size_t older = 0);
    // An empty transcript whose entries are numbered on from `next_id`.
    static SessionTranscript continuing(std::uint64_t next_id) {
        SessionTranscript out;
        out.next_id_ = next_id;
        return out;
    }
    std::uint64_t next_id() const noexcept { return next_id_; }

    bool begin_viewport_selection(std::size_t line, float x) noexcept;
    void extend_viewport_selection(std::size_t line, float x) noexcept;
    void clear_viewport_selection() noexcept { viewport_selection_.reset(); }
    bool has_viewport_selection() const noexcept;
    std::pair<float, float> viewport_selection_cells(std::size_t line) const noexcept;
    ClipboardBundle copy_viewport_selection() const;

    std::vector<TranscriptEntry> rendered_entries() const;
    std::vector<TranscriptEntry> visible_entries(const HideModeConfig& cfg,
                                                 bool busy = false,
                                                 bool growing_peer = false,
                                                 bool* out_growing_visible = nullptr) const;
    std::vector<TranscriptBlock> rendered_blocks() const;
    // The conversation this transcript is of: its reply images' blob ids name it (rendered_blocks).
    void set_session_id(std::uint64_t session_id) noexcept { session_id_ = session_id; }
    std::uint64_t session_id() const noexcept { return session_id_; }

    TranscriptModeLayout layout_visible_items(const HideModeConfig& cfg,
                                              float column_width,
                                              const TranscriptSpacingStyle& spacing = {},
                                              bool busy = false,
                                              bool growing_peer = false,
                                              const std::function<float(const TranscriptEntry&, float)>& measure_fn = {},
                                              const TranscriptModeLayout* known_other_mode = nullptr) const;
    static float anchor_scroll_for_hide_toggle(const TranscriptModeLayout& prev_layout,
                                               const TranscriptModeLayout& next_layout,
                                               float scroll_y,
                                               float viewport_h,
                                               bool pinned_to_bottom) noexcept;

    TranscriptHandoverState export_handover(bool with_entries = true) const;     // else its scroll alone
    void restore_handover(const TranscriptHandoverState& st);

private:
    // Ordered by entry index, then by byte offset within the entry. A row can
    // move when the text reflows without moving either selection endpoint.
    using SelectionPoint = std::pair<std::size_t, std::size_t>;
    std::optional<SelectionPoint> viewport_selection_point(std::size_t line, float x) const noexcept;
    mutable std::optional<std::pair<SelectionPoint, SelectionPoint>> viewport_selection_;

    struct IndexedLine {
        std::size_t entry_index;
        std::size_t begin;
        std::size_t end;
        TranscriptBlockKind kind;
        std::uint32_t balance_edge = 0;
    };

    struct ViewportProjection {
        std::size_t begin = 0;
        std::size_t size = 0;
        bool active = false;
    };

    struct ScanProgress {
        std::size_t source = 0;
        std::size_t rows = 0;
        std::size_t projected_bytes = 0;
        std::size_t images = 0;
        char fence_marker = 0;
        std::size_t fence_length = 0;
        ViewportProjection projection;
        std::size_t join_cells = 0;
        bool join_crlf = false;
    };

    void commit_shown_streaming_chunk(bool cut = false);
    void note_new_content() noexcept { unread_tail_ |= !following_latest_; }
    void index_lines(std::size_t entry_index, std::string_view text, std::size_t columns,
                     bool markdown, ScanProgress scan, ScanProgress* tail) const;
    std::string_view viewport_entry_text(std::size_t index) const noexcept;
    void layout_posters(float width) const;
    double viewport_row_top(std::size_t line) const noexcept;
    std::size_t viewport_row_at(double y) const noexcept;

    struct PosterReference {
        std::size_t line;
        std::string path;
    };
    struct PosterLayout {
        std::size_t line;
        float width;
        float height;
        double extra_before;
        double bottom;
    };
    std::map<std::string, ImageHeader> preloaded_reply_images_;
    std::uint64_t session_id_ = 0;
    float reply_image_column_fraction_ = 1.0f;
    mutable float poster_layout_width_ = 0.0f;
    mutable bool poster_layout_dirty_ = true;
    mutable std::vector<PosterReference> poster_references_;
    mutable std::vector<PosterLayout> poster_layout_;

    mutable std::vector<IndexedLine> viewport_lines_;
    mutable std::vector<ViewportProjection> viewport_projections_;
    mutable std::string viewport_text_;
    mutable ScanProgress stream_tail_;
    mutable std::uint64_t viewport_revision_ = 0;
    mutable HideModeConfig viewport_config_;
    mutable std::size_t viewport_columns_ = 0;
    mutable std::size_t indexed_entries_ = 0;
    mutable std::size_t committed_lines_ = 0;
    mutable std::size_t committed_text_ = 0;
    mutable std::size_t indexed_stream_size_ = 0;
    mutable bool indexed_open_turn_ = false;
    mutable bool stream_index_dirty_ = false;

    std::uint64_t next_id_ = 1;
    std::uint64_t open_turn_id_ = 0;
    std::uint64_t streaming_entry_id_ = 0;
    bool next_chunk_continues_ = false;
    std::string streaming_text_;
    mutable float scroll_y_ = 0.0f;
    bool following_latest_ = true;
    bool unread_tail_ = false;
    bool left_out_ = false;     // the window before handed over its place alone: the entries come from the server
    std::vector<TranscriptEntry> entries_;
};

// Aurora's ceiling + R246 (v1.0.39 3e38ba32):
// Cap child agents at kMaxChildAgents (4096) -> kMaxActiveAgents (4097), cap bar at 2/3 row width
// (`scanner_share_percent = 66.666667`, matching AI reply text) reserving grey `+N` pill width, and
// report `above = true` once drawn strip passes `100 - person_max_percent` (50% desktop).
inline constexpr std::uint32_t kMaxChildAgents = sync::kMaxChildAgents;
inline constexpr std::uint32_t kMaxActiveAgents = sync::kMaxActiveAgents;

inline constexpr std::uint32_t clamp_active_child_agents(std::uint32_t active_child_agents) noexcept {
    return active_child_agents > kMaxChildAgents ? kMaxChildAgents : active_child_agents;
}

struct KnightRiderLayout {
    std::uint32_t requested_agents = 1;
    std::uint32_t rendered_lamps = 1;
    std::uint32_t overflow_count = 0;
    bool clipped = false;
    bool above = false;
    float bar_width_pt = 0.0f;
    float max_bar_width_pt = 0.0f;
    float drawn_width_pt = 0.0f;
};

KnightRiderLayout compute_knight_rider_layout(std::uint32_t requested_agents,
                                              float row_width_pt,
                                              float cell_width_pt = 17.3f,
                                              float gap_pt = 4.0f,
                                              float share_percent = 66.666667f,
                                              float badge_width_pt = 0.0f,
                                              float person_max_percent = 50.0f) noexcept;

struct KnightRiderRenderState {
    sync::CursorState cursor_state = sync::CursorState::None;
    sync::CursorLook look = sync::CursorLook::None;
    std::uint32_t requested_agents = 1;
    std::uint32_t lamp_count = 1;
    std::uint32_t overflow_count = 0;
    bool clipped = false;
    bool person_bubbles_above = false;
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
    void set_layout_policy(float scanner_share_percent, float person_bubble_max_percent) noexcept;
    void set_row_width(float row_width_pt, float zoom_k = 1.0f) noexcept;
    void apply_sync_cursor(sync::CursorState state, std::uint32_t active_agents, bool suppressed_reset = false) noexcept;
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
    float scanner_share_percent_ = 66.666667f;
    float person_bubble_max_percent_ = 50.0f;
    double phase_sec_ = 0.0;
    float direction_ = 1.0f;
    double nudge_timer_sec_ = 0.0;
    KnightRiderRenderState state_;
};

}  // namespace nexus::app::window
