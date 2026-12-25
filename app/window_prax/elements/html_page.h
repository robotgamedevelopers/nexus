// A dashboard's page in the window (v1.0.80: src/board.h and src/view.cpp sprint; the page itself is page/page_view.h).
//
//   url, id              its address, and its own id: a new one of either, or of the look below, is a new document
//   shown                whether its tab is the one that shows. One that does not goes on running, keeps the page it has
//                        whatever `url` says, and takes no room; the first given is made ready before its tab is chosen
//   home, reload         counts: one more of `home` brings the page back to its address if a script took it elsewhere,
//                        one more of `reload` fetches it all again
//   held                 the page stays as it was last drawn
//   failed               a node (a label) shown in its place while its address cannot be loaded
//   background_updates, retry_seconds, scroll {coast_decay_per_ms, ...}      as the settings of those names
//   style, script, prelude, origin, fit_selector, fit_open, fit_style, wait_child, wait_if,
//   labels [{"selector", "text", "from"}]                                     page/page_rules.h PageLook
//   and where it sits (place.h)
//
// A node with no `url` keeps the page there is, hidden: what a locked window's tree holds, which names nothing.
//
// What it says to the game: {"kind": "link", "key", "url"}: a web address the person clicked that leaves the page.
//
// The page's scripts reach nothing of the window or of nexus: they have the page's own document, its network and its
// own storage, and no function of ours.
#pragma once

#include "element.h"

#include <memory>

namespace nexus::app::window_prax {

std::unique_ptr<Element> make_html_page();

}  // namespace nexus::app::window_prax
