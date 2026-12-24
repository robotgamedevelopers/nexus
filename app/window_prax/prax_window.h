// The Prax window (roadmap row 4.3): v1's window carried into v2, the engine's half.
//
// The game (scripts/views/*.star) decides what the window shows and how: it returns a kit tree, one node per Prax kit
// call, with every word, size and colour in it, and a kit theme. This class declares that tree through Prax's kit each
// frame and draws it into pixels. It holds no word, colour, size or choice of its own: change the Starlark or the
// settings layer and the next frame shows it (docs/ui-customization.md).
//
// This header is plain C++17 with no Prax header, so the engine's C++17 code can hold a PraxWindow; Prax is behind the
// pointer, in prax_window.cpp (C++20, as Prax's headers need).
#pragma once

#include "app/engine/window_element_facts.h"
#include "app/engine/window_painter.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::window_prax {

struct PageHost;

// A frame's pixels: RGBA8, straight alpha, rows top down, `width_px` * 4 bytes a row.
struct Pixels {
    std::uint32_t width_px = 0;
    std::uint32_t height_px = 0;
    std::vector<std::uint8_t> rgba;
};

// Where the last frame laid out a node that the kit tree keyed, in logical px from the window's top left, and the
// text it drew, if it is a label.
struct NodeBox {
    std::string key;
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    std::string text;
};

class PraxWindow {
public:
    // A window drawn at `pixel_ratio` device pixels per logical px, headless: Prax lays out and draws on its memory
    // device and CPU renderer, with the system's fonts.
    // With `gpu`, on this Mac's Metal device and Prax's GPU renderer instead, if there is one (on_gpu): it draws with
    // render_to and not with render.
    explicit PraxWindow(float pixel_ratio, bool gpu = false);
    bool on_gpu() const noexcept;
    ~PraxWindow();
    PraxWindow(const PraxWindow&) = delete;
    PraxWindow& operator=(const PraxWindow&) = delete;

    // Whether Prax gave a font system, shaper, layout tree, UI context and kit.
    bool ready() const noexcept;

    // The kit's theme, as JSON from the game (window_tabs.star kit_theme): {"variant" (required: dark or light),
    // "palette": {slot: "#rrggbb[aa]"}, "types": {role: {"size", "line_height", "weight", "mono", "italic",
    // "letter_spacing"}}, "ui_family", "mono_family", "default_family"}. A theme with an unknown slot or role, or a
    // value out of its range, is refused with the reason and the one in force stays. The same theme again is a no-op.
    bool set_theme(std::string_view theme_json, std::string& error);

    // The game's tree (window.star frame's "view"), one node per element (elements/element.h), drawn from the next run
    // on. It is not trusted: one with an unknown kind or value, a size that is not finite or out of its range, or a key
    // two nodes of a kind share is refused whole, with the reason, and the tree in force stays. In two steps, so that a
    // theme can be taken between them: read_tree checks and holds it, commit_tree puts it in force.
    bool set_tree(std::string_view view_json, std::string& error);
    bool read_tree(std::string_view view_json, std::string& error);
    void commit_tree();

    // Device pixels per logical px, from the next run on.
    void set_scale(float pixel_ratio);    // What the elements read themselves; null for nothing. It outlives its use.
    void set_facts(const engine::WindowFacts* facts);
    // A test's network and clocks for the pages made after it (page/page_view.h); it outlives its use.
    void set_page_host(const PageHost* host);
    // What the elements write themselves; null for nothing. It outlives its use.
    void set_edits(engine::WindowEdits* edits);
    // What the system says of moving pictures, and when the person last typed or pressed, for the next runs.
    void set_comfort(const engine::WindowComfort& comfort, double last_input_s);
    // The hand-drawn window's picture for the next runs; its pixels are read during them.
    void set_legacy(const engine::LegacyPicture& picture);

    // Runs Prax's rounds over the tree in force, at `time_s` seconds of the window's clock and `width` x `height`
    // logical px: takes the input pushed since, and lays the tree out. False with the reason before a theme and a tree.
    bool run(double time_s, float width, float height, std::string& error);
    // set_tree, then run.
    bool frame(std::string_view view_json, double time_s, float width, float height, std::string& error);
    // run, at the last run's size.
    bool refresh(double time_s, std::string& error);

    // The last run's pixels, at its size times the pixel ratio.
    bool render(Pixels& out, std::string& error);
    // The last run's picture into the surface core shows, drawn by the GPU and finished when this returns.
    bool render_to(const engine::FrameSurface& surface, std::string& error);

    // How many times brighter than white the display shows now, and could (1: it cannot).
    void set_display(float headroom, float potential_headroom);

    // Offers an input to the elements, the topmost first; whether one took it. An element that takes a press of the
    // primary button gets its moves and its end alone. Nothing before the first run.
    bool offer(const core::interface::Input& input);
    // A key press or text that neither an element nor the game's bindings took, for an element that is typed into.
    bool typed(const core::interface::Input& input);
    // The window lost the keyboard.
    void let_go();
    // Gives an input to Prax's kit, for the next run.
    void push(const core::interface::Input& input);
    // The window's clock, for the inputs that follow: a pause in the frames is not a pause in them.
    void set_time(double time_s);
    // The pointer has left the window, for the next run.
    void leave();

    // Whether the press an element took is the kit's from the last input on (Frame::press_to_kit).
    bool take_press_to_kit();

    // What the elements said (Frame::emit) since the last call.
    std::vector<std::string> take_events();

    // The parts that are open and would have the keys, and who has them (window_painter.h WindowPainter).
    engine::KeysOpen keys_open();
    void keys_go_to(engine::KeyHolder holder);

    // Whether a key or text is for the element that has the keyboard, and taking the keyboard away.
    bool keyboard(const core::interface::Input& input) const;
    // Whether the element that takes this key says that it types nothing (Element::keeps_text).
    bool keeps_text(const core::interface::Input& input) const;
    void blur();

    // The caret and the cursor, as of the last run.
    engine::WindowOutput output() const;

    // Whether an animation is running.
    bool wants_frame(double time_s) const;

    // Whether the topmost thing under a point (logical px) is the hand-drawn window's picture.
    bool on_legacy(float x, float y) const;

    // The texts shaped so far: by Prax as it laid the window out, and by the elements in force to measure and to set
    // text. A still frame adds none.
    std::uint64_t shapings() const;

    // How many elements of a kind the window holds state for: those of the tree in force.
    std::size_t count(std::string_view kind) const;

    // The box of the node keyed `key` in the last frame, if it drew one.
    std::optional<NodeBox> box(std::string_view key) const;

    // Every keyed node of the last frame, in the order the tree declared them.
    std::vector<NodeBox> boxes() const;

private:
    void settle_keys();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace nexus::app::window_prax
