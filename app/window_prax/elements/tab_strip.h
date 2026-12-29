// A strip of tabs, as v1.0.80 draws one (src/view.cpp strip): the kit's tab strip, whose selection and order follow the
// game's tree. `scripts/views/window_tabs.star` describes it, field by field.
//
// What it says to the game (window.star event):
//   {"kind": "tab_chosen", "strip", "id"}             a click on a tab the tree does not select, or Left or Right
//   {"kind": "tab_clicked", "strip", "id"}            a click, with no drag, on the one it does
//   {"kind": "tab_caption", "strip", "id"}            a click on the control under a tab's title
//   {"kind": "tab_moved", "strip", "id", "to", "order"}  a tab dragged to place `to`, counted without it; `order` is the
//                                                     strip's tabs in the tree's order. The kit chose it too: no
//                                                     tab_chosen follows
//   {"kind": "strip_end", "strip", "key"}             Left ("left") on the first tab or Right ("right") on the last
//
//
// With "exchange": true a tab of another strip of the row that has it too may be dropped on this one: tab_row.h says so.
//
// A click gives a tab the keyboard, and Left and Right then step between tabs, on the press only (v1: "one press per
// change"). Any other key goes on to the window, and the strip keeps the keyboard; a press elsewhere takes it. With
// "keys": false the strip never has it: a prompt, a shell or a dashboard's page holds it.
#pragma once

#include "element.h"

#include <memory>

namespace nexus::app::window_prax {

// Where the selected tab stands along the strips declared so far in a round, px from the first one's start (v1:
// src/view.cpp HeaderSpan).
struct TabSpan {
    float left = 0.0f, right = 0.0f;
    bool measured = true;    // every width up to it is known before the layout
    bool selected = false;   // the selected tab was among them
};

// What the row the strips share (tab_row.h) asks of each and tells it.
class TabRun {
public:
    virtual ~TabRun() = default;
    // Adds this round's tabs, up to the selected one.
    virtual void add_to(TabSpan& span) const = 0;
    virtual const std::string* selected_id() const = 0;       // null for none
    virtual PrLayoutNode selected_node() const = 0;           // the last round's
    virtual bool holds(PrLayoutNode tab) const = 0;
    virtual const std::string& chosen_id() const = 0;         // the tab last chosen in the strip itself
    // Whether no press is held on it and it said nothing this frame: only then may the keyboard be passed on from it.
    virtual bool settled(const Frame& f) const = 0;
    // The tab of another strip dropped on this one this round, and the place it was dropped at; false for none.
    virtual bool received(std::uint64_t& kit_id, std::size_t& to) const = 0;
    virtual const std::string* id_of(std::uint64_t kit_id) const = 0;   // of its own tabs; null for another's
    virtual void set_quiet(bool quiet) = 0;                   // tabs that are not selected show no hover
};

std::unique_ptr<Element> make_tab_strip();

}  // namespace nexus::app::window_prax
