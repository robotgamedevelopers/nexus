// The text of a message, drawn: Markdown, code, tables, quotes, lists, links and images, typeset as v1.0.80 does
// (src/view.cpp message :4826, markdownTable :4100, replyImage :3282 and what they call). The look is the game's
// (reply_look.h). Made for the AI's reply and used for every bubble that holds text.
//
// `ReplyDrawer` is what the transcript holds, one for all its entries, for as long as it lives: the parses, the breaks,
// the tables' columns and the pictures it keeps make a round that draws the same text again shape nothing. `reply` is
// also a kind of node of its own (make_reply), one message:
//
//   {"kind": "reply", "key", "text", "session": "7", "growing": false, "pieces": false, "look": reply_look(layer, "ai"), and place.h's}
//
// `pieces`: a long one drawn in its pieces, one under another, as the transcript draws them.
//
// A link pressed and let go is the event {"kind": "link", "url"}, which the game answers.
#pragma once

#include "element.h"
#include "picture_loads.h"
#include "reply_look.h"
#include "reply_markdown.h"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nexus::app::window_prax {

// ---- A long reply in pieces ----

// A place in a reply's Markdown (parse_chat_markdown): a paragraph, and in it a byte of its drawn runs (prose, a code
// block) or a row (a table); 0 is the paragraph's start.
struct ReplyCut {
    std::uint32_t paragraph = 0;
    std::uint32_t at = 0;
    bool operator==(const ReplyCut&) const = default;
};

// The part of a reply one item of the transcript lays out: its paragraphs from `from` up to `to` (to.at 0: up to the
// start of to.paragraph). The default is the whole of it.
struct ReplyPiece {
    ReplyCut from;
    ReplyCut to{std::numeric_limits<std::uint32_t>::max(), 0};
    std::uint32_t index = 0;    // its place among the reply's pieces
    std::uint32_t count = 1;
};

// How a piece stands below the one above it.
enum class ReplyJoin : std::uint8_t {
    Entry,       // the first: an entry's gap
    Paragraph,   // a paragraph's gap
    ListItem,    // the gap between two items of a list
    Flush,       // none: the cut is inside a paragraph (lines, rows)
};

struct ReplySpan {
    ReplyPiece piece;
    std::uint32_t lines = 1, chars = 0;   // for an estimate of its height until it is laid out
    ReplyJoin join = ReplyJoin::Entry;
};

// A reply longer than this many bytes is laid out in pieces of about kReplyPieceBytes of drawn text (v1: src/view.h).
inline constexpr std::uint32_t kReplyPieceEntryBytes = 6 * 1024;
inline constexpr std::uint32_t kReplyPieceBytes = 2 * 1024;

// ---- What the drawing tells whoever selects, copies and finds ----

// An image as it is drawn, with the file's own bytes.
struct ReplyImageDrawn {
    std::string path, alt;
    std::shared_ptr<const std::string> bytes;
    std::uint32_t width_px = 0, height_px = 0;
};

// Called while a message is declared, in reading order, each round. All of it is optional.
class ReplySink {
public:
    struct ImageMarks {
        bool selected = false;
        float flash = 0.0f;   // the copy's flash: its opacity now, 0 for none
    };
    virtual ~ReplySink() = default;
    // A block of text that may be selected (a paragraph, a list item without its marker, a code block, a table).
    // `part` is its number in its entry, the same whichever piece draws it; none for a line that is not the message's
    // own words (an image's place).
    virtual void paragraph(PrLayoutNode node, std::optional<std::size_t> part) { (void)node; (void)part; }
    // `node`, a paragraph, goes on with one cut between pieces: `between` is all that stands between the two in a copy.
    virtual void goes_on(PrLayoutNode node, std::string_view between) { (void)node; (void)between; }
    // A node whose text nobody sees or selects (what sizes a table's columns).
    virtual void aside(PrLayoutNode node) { (void)node; }
    // A text leaf that is a link, for a look that depends on it. Pressing it is the drawer's (ReplyDrawer::event).
    virtual void link(PrLayoutNode leaf, const std::string& url) { (void)leaf; (void)url; }
    // A double-click on `node` quotes `text`, not the paragraph it is in (a table's cell).
    virtual void quote_as(PrLayoutNode node, std::string text) { (void)node; (void)text; }
    // An image's picture, drawn in `box`.
    virtual ImageMarks image(PrLayoutNode box, const ReplyImageDrawn& image) { (void)box; (void)image; return {}; }
};

// ---- The light of text that just came ----

// Ranges of a message's source, each with when it was born; an empty one draws nothing.
struct GlyphTrail {
    struct Range { std::size_t start = 0, end = 0; double birth = 0.0; };
    std::vector<Range> ranges;
};

// ---- The drawing ----

struct ReplyMessage {
    std::string_view source;
    std::uint64_t session = 0;              // whose images it names; 0: none yet
    float column_width = 0.0f;              // the transcript's column, as last laid out
    bool growing = false;                   // the AI is still writing it: its last paragraph keeps the greedy wrap
    const ReplyPiece* piece = nullptr;      // of a long reply, the part to draw; null: all of it
    double gain = 1.0;                      // the ink's light, above 1 for a flash on a brighter display
    const GlyphTrail* trail = nullptr;
    // Paragraphs to draw in place of the source's Markdown (a usage report's), `blocks_gap` apart; null for none.
    const ChatMarkdown* blocks = nullptr;
    float blocks_gap = 0.0f;
};

class ReplyDrawer {
public:
    ReplyDrawer();
    ~ReplyDrawer();
    ReplyDrawer(const ReplyDrawer&) = delete;
    ReplyDrawer& operator=(const ReplyDrawer&) = delete;

    // At the start of every round, before the first message.
    void begin(Frame& f);
    // The box an AI's reply stands in: no fill and no padding, width_percent of `parent` wide, a flow root that holds
    // the first line's negative margin (v1: Part::AssistantMessage).
    PrLayoutNode box(Frame& f, PrLayoutNode parent, const ReplyLook& look, PrUiKey key = 0);
    // Declares the message under `parent`: the box above, or any other bubble.
    void draw(Frame& f, PrLayoutNode parent, const ReplyLook& look, const ReplyMessage& message, ReplySink* sink = nullptr);

    // The pieces of a reply: one, the whole, unless it is long. By its text and the look's markdown flag alone, so
    // every width, scale and mode cuts it the same.
    std::vector<ReplySpan> pieces(std::string_view source, const ReplyLook& look);
    // The parse the drawing uses, kept for the last 32 texts. Good until the next call.
    const ChatMarkdown& markdown(std::string_view source, bool keep_breaks) { return parses_.get(source, keep_breaks); }

    // Adds a leaf the caller drew itself (a tool line's) to the links event() opens, until the next begin().
    void link(PrLayoutNode leaf, const std::string& url) { links_.push_back({leaf, url}); }

    // A press and a release on one link opens it (v1: src/chat_selection.cpp linkAt), with nothing selected between:
    // the caller says whether something is. `slop` is how far the pointer may move, px. Never takes the event: the
    // press is the selection's too.
    void event(Frame& f, const PrAppEvent& e, bool selected, float slop);

    // Whether a picture is loading or a light is fading.
    bool wants_frame(double now_s) const;

    // Text layouts made so far: a round that draws what the last one did makes none.
    std::uint64_t shapings() const { return shapings_; }
    // Texts parsed so far: likewise.
    std::uint64_t parses() const { return parses_.parses(); }
    PictureLoads& pictures() { return loads_; }
    // The picture of an image a person sent, its load kept as long as the window keeps the image.
    PictureLoads::Handle sent_picture(Frame& f, const std::shared_ptr<const std::string>& bytes);

private:
    struct Draw;     // one message being declared (reply.cpp, reply_table.cpp)
    struct Piece;    // a stretch of a paragraph in one face
    // A long table's columns as each of its pieces sizes them: for each, the row of its widest cell, its longest word,
    // and whether it wraps at spaces alone.
    struct TableSizing {
        struct Word { std::uint32_t row = 0; PrKitTextRole role = PrKitTextRole_Body; std::string text; };
        std::vector<std::uint32_t> widest;
        std::vector<Word> longest;
        std::vector<bool> whole;
    };
    struct FontFree { void operator()(PrTextFont* font) const { prTextFontRelease(font); } };
    struct LayoutFree { void operator()(PrTextLayout* layout) const { prTextLayoutDestroy(layout); } };
    struct Face { bool mono = false; std::unique_ptr<PrTextFont, FontFree> font; };
    struct Link { PrLayoutNode leaf; std::string url; };
    struct Held {                                 // an image, by "session:path"
        std::shared_ptr<const std::string> bytes;
        std::uint64_t version = 0;                // the facts' version they are
        PictureLoads::Handle picture;
        std::uint64_t drawn = 0;                  // the Frame::serial that last drew it
    };

    std::string link_at(Frame& f, PrVec2 point) const;
    // A face of the kit's ui or mono family like `like` (its locale), made once.
    PrTextFont* face(Frame& f, const PrTextFont* like, bool mono, float size, float weight, bool italic);
    // The advance of `text` in `font`, with no wrap.
    float shaped(Frame& f, std::string_view text, PrTextFont* font);

    ChatMarkdownCache parses_;
    std::vector<Face> faces_;
    std::unique_ptr<PrTextLayout, LayoutFree> measure_;
    std::unordered_map<std::string, std::size_t> breaks_;
    std::unordered_map<std::string, std::vector<bool>> whole_words_;
    std::map<std::string, TableSizing> sizings_;
    std::vector<Link> links_;
    std::string pressed_link_;
    PrVec2 pressed_at_{};
    PictureLoads loads_;
    struct SentHeld { std::shared_ptr<const std::string> bytes; PictureLoads::Handle picture; };
    std::map<const std::string*, SentHeld> sent_;
    std::map<std::string, Held> images_;
    std::uint64_t shapings_ = 0;
    std::uint64_t serial_ = 0, theme_ = 0;
    double lit_until_ = -1.0;
    bool asking_ = false;                         // an image drawn last round is still on its way
};

// The picture at its size: as wide as `room` where the image has the pixels for it, never larger than its own pixels at
// the display's ratio, at most look.max_height tall; its corners rounded, nothing round it. While it loads, an empty box
// of that size, so that nothing moves when it comes. False when it did not load: the caller says so. `box` is given its
// frame once it shows (v1: src/view.cpp picture :3650).
bool draw_picture(Frame& f, PrLayoutNode parent, const PictureLoads::Picture* picture, std::uint32_t width_px,
                  std::uint32_t height_px, float room, const ReplyLook::Image& look, PrUiKey key,
                  PrLayoutNode* box = nullptr);

// `pattern` with each {name} that `fields` has replaced, once: what is put in is not read again (v1: uiFormat).
std::string fill_words(std::string_view pattern,
                       std::initializer_list<std::pair<std::string_view, std::string_view>> fields);

// Text that came at [start, end) of `text`, lit from now, in at most 16 steps of whole characters (v1: lightNewText).
// Nothing on a display no brighter than SDR white, or for a person who asked for less motion.
void light_new_text(Frame& f, const ReplyLook::Glyph& look, GlyphTrail& trail, std::string_view text, std::size_t start,
                    std::size_t end);
// Forgets the light that has faded.
void expire_light(const ReplyLook::Glyph& look, GlyphTrail& trail, double now_s);

std::unique_ptr<Element> make_reply();

}  // namespace nexus::app::window_prax
