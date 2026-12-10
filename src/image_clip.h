// What a copy of a reply's image, or of a selection that spans one, writes to the clipboard, and what a quote of an
// image attaches (docs/policy.md "Images in replies", issue #1098). Pure: no OS, no Prax, no time. The window's
// platform code (main.cpp, main_ios.cpp, main_android.cpp View::copyClip) turns a ClipContent into the clipboard's
// forms; tests/model/image_clip_test.cpp checks every piece of it on the paragraph-image-paragraph fixture.
//
// One copy writes every flavour at once, so each target takes the richest it reads:
//   text   always: the selection's text in reading order, each image as its description (ui_text image_clip_text)
//   html   when an image is in it: the same reading order, each image an <img> of its original bytes (a data URL)
//   image  Copy Image alone: the image's original bytes, as the server read them from the file; never the window's
//          downscaled texture. The platform writes them as its own type for the kind (originalImageTypes) beside
//          the decoded pixels at the image's full size.

#pragma once

#include "image_check.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus {

// One reply image as the window holds it: the path the reply named, its alt text, and its bytes as the server sent
// them (the file's own, at its full size); bytes are null while they are not held.
struct ClipImage {
    std::string path, alt;
    std::shared_ptr<const std::string> bytes;
    ImageFacts facts;
    bool operator==(const ClipImage& o) const {
        return path == o.path && alt == o.alt && bytes == o.bytes && facts.kind == o.facts.kind &&
            facts.width == o.facts.width && facts.height == o.facts.height;
    }
};

// A selection in reading order: text pieces (paragraphs already joined by blank lines) and images between them.
struct ClipPiece {
    std::string text;
    std::optional<ClipImage> image;
    bool operator==(const ClipPiece&) const = default;
};

// What one copy writes.
struct ClipContent {
    std::string text;                           // every target that reads text
    std::string html;                           // empty: no image in the copy, so the text says it all
    std::shared_ptr<const std::string> image;   // Copy Image: the original bytes
    ImageFacts facts;                           // the image's kind and full extent
    bool operator==(const ClipContent& o) const {
        return text == o.text && html == o.html && image == o.image && facts.kind == o.facts.kind &&
            facts.width == o.facts.width && facts.height == o.facts.height;
    }
};

// An image's words in a plain-text copy: `pattern` (ui_text image_clip_text) with {image} its alt and path as the
// transcript names it ("alt (path)", or the path alone).
std::string imageClipText(const ClipImage& image, std::string_view pattern);

// The pieces as one copy: the text with each image's words in place, and HTML with each image whose bytes are held as
// an <img> of them (one whose bytes are not held is its words there too). Pieces stand a blank line apart.
ClipContent clipOfPieces(const std::vector<ClipPiece>& pieces, std::string_view pattern);

// Copy Image: the image's original bytes, its words as the text, and HTML of the image alone.
ClipContent clipOfImage(const ClipImage& image, std::string_view pattern);

// The file name a quoted image is attached as: the path's last component when it is a file's name, otherwise
// "image" with the kind's extension.
std::string imageFileName(const ClipImage& image);

std::string base64(std::string_view bytes);
std::string htmlEscape(std::string_view text);

// The platforms whose clipboards the window writes. Each names an image kind's original bytes as its own type, beside
// the decoded pixels Prax writes; a platform whose Prax backend takes no image (Linux, Android) names none.
enum class ClipPlatform { Mac, Windows, Linux, Ios, Android };
std::vector<std::string> originalImageTypes(ImageKind kind, ClipPlatform platform);

} // namespace nexus
