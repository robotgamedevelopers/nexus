// The clipboard's side of a copy of a reply's image, or of a selection that spans one (image_clip.h ClipContent;
// issue #1098), through Prax's data layer (pr/app_data.h prAppDataWrite), the same on every platform's window.
//
// What each platform's Prax backend takes, at the pin (77764d7c): macOS text, HTML, the image (PNG and TIFF) and any
// type by name; Windows CF_UNICODETEXT, CF_HTML, CF_DIBV5 and any registered format; iOS text, HTML and the image (PNG);
// Linux (Wayland and X11) text and HTML alone; Android nothing (every write answers NotSupported). So a copy writes,
// in one write, the text (each image's words in place), the HTML (each image an <img> of its original bytes), and for
// Copy Image the original bytes as the platform's own type for their kind (originalImageTypes); then, off the frame
// thread, the image decoded at its full size is added as Prax's image form, written again with the rest, unless
// another copy came first. Where a backend takes less, it writes what it takes: plain text with the image's words is
// the floor. Prax gap, recorded for its author: the Linux backends offer no image/png and no custom types.

#pragma once

#include "image_clip.h"

#include "pr/app_data.h"

namespace nexus {

// This build's platform, for originalImageTypes.
ClipPlatform clipPlatform();

// Writes `clip` to the clipboard of `app`; true when the system took it. The full-size pixels of an image follow off
// the frame thread.
bool writeClip(PrApp* app, const ClipContent& clip);

// The window is closing: no write still under way reaches `app` after this returns.
void stopClipWrites();

} // namespace nexus
