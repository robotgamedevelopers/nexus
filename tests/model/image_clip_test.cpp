// What a copy of a reply's image writes, and the gestures that copy and quote it (src/image_clip.h, src/image_copy.h;
// issue #1098), on the one paragraph-image-paragraph fixture the window's tests use too
// (tests/window/test_input.cpp ImageFixture). No OS, no Prax, no time but the arguments, no sockets.

#include "image_clip.h"
#include "image_copy.h"

#include "../image_fixtures.h"

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus;

int failures = 0;
#define CHECK(x) do { if (!(x)) { ++failures; std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); } } while (0)

// The fixture: "Above the picture.", the image, "Below the picture.".
ClipImage chart() {
    auto bytes = std::make_shared<const std::string>(test::onePixelPng());
    ImageFacts facts;
    std::string why;
    checkImage(*bytes, &facts, &why);
    return ClipImage{"/ai/alex/chart.png", "chart", bytes, facts};
}

std::vector<ClipPiece> fixture() {
    return {ClipPiece{"Above the picture.", {}}, ClipPiece{{}, chart()}, ClipPiece{"Below the picture.", {}}};
}

constexpr const char* kPattern = "[Image: {image}]";

void base64Vectors() {
    // RFC 4648's test vectors.
    CHECK(base64("") == "");
    CHECK(base64("f") == "Zg==");
    CHECK(base64("fo") == "Zm8=");
    CHECK(base64("foo") == "Zm9v");
    CHECK(base64("foob") == "Zm9vYg==");
    CHECK(base64("fooba") == "Zm9vYmE=");
    CHECK(base64("foobar") == "Zm9vYmFy");
    CHECK(base64(std::string("\xff\x00\x10", 3)) == "/wAQ");
}

void plainTextHasTheWordsInPlace() {
    const auto clip = clipOfPieces(fixture(), kPattern);
    CHECK(clip.text == "Above the picture.\n\n[Image: chart (/ai/alex/chart.png)]\n\nBelow the picture.");
    // No alt text: the path alone.
    auto bare = chart();
    bare.alt.clear();
    CHECK(imageClipText(bare, kPattern) == "[Image: /ai/alex/chart.png]");
    CHECK(imageClipText(chart(), "{image}, {image}") == "chart (/ai/alex/chart.png), chart (/ai/alex/chart.png)");
}

void htmlIsInReadingOrderWithTheOriginalBytes() {
    const auto clip = clipOfPieces(fixture(), kPattern);
    const std::string img = "<img src=\"data:image/png;base64," + base64(test::onePixelPng()) + "\" alt=\"chart\">";
    CHECK(clip.html == "<meta charset=\"utf-8\"><div><p>Above the picture.</p><p>" + img +
                       "</p><p>Below the picture.</p></div>");
    CHECK(!clip.image);
    // Text alone: no HTML, so a copy of text is the text, as ever.
    const auto text = clipOfPieces({ClipPiece{"One.\n\nTwo <b>&", {}}}, kPattern);
    CHECK(text.html.empty() && text.text == "One.\n\nTwo <b>&");
    // Escaped, paragraphs and line breaks kept, once an image makes HTML.
    const auto mixed = clipOfPieces({ClipPiece{"a<b\nc&d\n\ne\"f", {}}, ClipPiece{{}, chart()}}, kPattern);
    CHECK(mixed.html.starts_with("<meta charset=\"utf-8\"><div><p>a&lt;b<br>c&amp;d</p><p>e&quot;f</p><p><img"));
    // An image whose bytes are not held is its words in the HTML too.
    auto unheld = chart();
    unheld.bytes = nullptr;
    const auto words = clipOfPieces({ClipPiece{{}, unheld}}, kPattern);
    CHECK(words.html == "<meta charset=\"utf-8\"><div><p>[Image: chart (/ai/alex/chart.png)]</p></div>");
}

void copyImageIsTheOriginalBytes() {
    const auto image = chart();
    const auto clip = clipOfImage(image, kPattern);
    CHECK(clip.image == image.bytes);            // the very bytes held, not a copy re-encoded
    CHECK(*clip.image == test::onePixelPng());
    CHECK(clip.facts.width == 1 && clip.facts.height == 1 && clip.facts.kind == ImageKind::Png);
    CHECK(clip.text == "[Image: chart (/ai/alex/chart.png)]");
    CHECK(clip.html.find("base64," + base64(test::onePixelPng())) != std::string::npos);
}

void fileNames() {
    CHECK(imageFileName(chart()) == "chart.png");
    auto odd = chart();
    odd.path = "/ai/alex/";
    CHECK(imageFileName(odd) == "image.png");
    odd.path = "/ai/alex/bad\\name.png";
    CHECK(imageFileName(odd) == "image.png");
}

void platformTypes() {
    CHECK(originalImageTypes(ImageKind::Png, ClipPlatform::Mac) == std::vector<std::string>{"public.png"});
    CHECK(originalImageTypes(ImageKind::Jpeg, ClipPlatform::Mac) == std::vector<std::string>{"public.jpeg"});
    CHECK(originalImageTypes(ImageKind::Png, ClipPlatform::Windows) == std::vector<std::string>{"PNG"});
    CHECK(originalImageTypes(ImageKind::Jpeg, ClipPlatform::Windows) == std::vector<std::string>{"JFIF"});
    CHECK(originalImageTypes(ImageKind::Png, ClipPlatform::Linux).empty());
    CHECK(originalImageTypes(ImageKind::Png, ClipPlatform::Ios).empty());
    CHECK(originalImageTypes(ImageKind::Png, ClipPlatform::Android).empty());
}

AccountMenuLayout menuAt(float x, float y) {
    return layoutImageMenu(x, y, 1, 100, 1000, 780, AccountMenuStyle{});
}

void menuOpensOnARightPressOnTheImage() {
    ImageMenuGesture g;
    auto layout = menuAt(200, 300);
    // A primary press, or a right press off an image, opens nothing and takes nothing.
    CHECK(g.down(200, 300, false, true, layout) == ImageMenuGesture::Step{});
    CHECK(g.down(200, 300, true, false, layout) == ImageMenuGesture::Step{});
    CHECK(!g.open());
    auto s = g.down(200, 300, true, true, layout);
    CHECK(s.opened && s.consumed && !s.chosen && g.phase() == ImageMenuGesture::Phase::Held);
    // Its lift where it went down: a click, the menu stays, nothing copied.
    s = g.up(200, 300, layout);
    CHECK(!s.chosen && g.phase() == ImageMenuGesture::Phase::Open);
    // Moving over the row lights it; a click on it picks it.
    g.move(250, 320, layout);
    CHECK(g.lit() == std::optional<std::size_t>(0));
    s = g.down(250, 320, false, false, layout);
    CHECK(s.consumed && !s.chosen);
    s = g.up(250, 320, layout);
    CHECK(s.chosen == std::optional<std::size_t>(0) && s.closed && !g.open());
}

void menuPressAndSlide() {
    ImageMenuGesture g;
    auto layout = menuAt(200, 300);
    g.down(200, 300, true, true, layout);
    g.move(240, 320, layout);       // slid onto the row with the button held
    const auto s = g.up(240, 320, layout);
    CHECK(s.chosen == std::optional<std::size_t>(0) && !g.open());
}

void menuClosesWithNothingDone() {
    ImageMenuGesture g;
    auto layout = menuAt(200, 300);
    g.down(200, 300, true, true, layout);
    g.up(200, 300, layout);
    // A press off the menu closes it and is the menu's alone: no selection starts under it.
    auto s = g.down(10, 10, false, false, layout);
    CHECK(s.closed && s.consumed && !s.chosen && !g.open());
    g.down(200, 300, true, true, layout);
    g.up(200, 300, layout);
    s = g.key(ImageMenuGesture::Key::Escape, 1);
    CHECK(s.closed && !s.chosen && !g.open());
    g.down(200, 300, true, true, layout);
    g.up(200, 300, layout);
    s = g.key(ImageMenuGesture::Key::Other, 1);
    CHECK(s.consumed && !s.closed && g.open());     // modal for keys
    s = g.key(ImageMenuGesture::Key::Enter, 1);     // nothing lit: closes, nothing picked
    CHECK(s.closed && !s.chosen);
    g.down(200, 300, true, true, layout);
    g.up(200, 300, layout);
    g.key(ImageMenuGesture::Key::Down, 1);
    s = g.key(ImageMenuGesture::Key::Enter, 1);
    CHECK(s.chosen == std::optional<std::size_t>(0));
    g.down(200, 300, true, true, layout);
    s = g.cancel();
    CHECK(s.closed && !g.open());
}

void menuStaysInTheWindow() {
    const auto l = layoutImageMenu(990, 770, 1, 100, 1000, 780, AccountMenuStyle{});
    CHECK(l.menu.right <= 1000 && l.menu.bottom <= 780 && l.menu.left >= 0 && l.menu.top >= 0);
    CHECK(l.rows.size() == 1 && l.rows[0].height() >= kMinRowHeight);
}

void longPressAtTheThreshold() {
    // ui_style image_long_press_ms, stock 1000.
    const double hold = 1.0;
    ImageLongPress p;
    p.press(100, 100, 10.0, true);
    CHECK(!p.tick(10.999, hold));
    CHECK(p.tick(11.0, hold));
    CHECK(!p.tick(12.0, hold));     // once per press
    // Lifted before: nothing.
    p.press(100, 100, 20.0, true);
    p.end();
    CHECK(!p.tick(21.5, hold));
    // Moved past the slop: a scroll, nothing; within it, still a long press.
    p.press(100, 100, 30.0, true);
    p.move(100, 100 + 10.5f, 10);
    CHECK(!p.tick(31.5, hold));
    p.press(100, 100, 40.0, true);
    p.move(103, 104, 10);
    CHECK(p.tick(41.0, hold));
    // Off an image: nothing.
    p.press(100, 100, 50.0, false);
    CHECK(!p.tick(51.5, hold));
}

void flashEnvelope() {
    // ui_style image_copy_flash_ms 150, image_copy_flash_opacity 0.25.
    const double d = 0.150;
    const float peak = 0.25f;
    CHECK(imageFlashOpacity(-0.001, d, peak) == 0);
    const float first = imageFlashOpacity(0, d, peak);
    CHECK(first > 0 && first < peak);                       // on the copy's own frame already
    float most = 0;
    double at = 0;
    float last = first;
    bool rose = true, fell = true;
    for (int i = 0; i <= 150; ++i) {
        const double t = i / 1000.0;
        const float o = imageFlashOpacity(t, d, peak);
        if (o > most) { most = o; at = t; }
        if (t < 0.056 && o + 1e-6f < last) rose = false;    // one rise ...
        if (t > 0.057 && o > last + 1e-6f) fell = false;    // ... then one fall: no strobe
        last = o;
    }
    CHECK(rose && fell);
    CHECK(most <= peak && most > peak - 0.001f && at > 0.05 && at < 0.06);
    CHECK(imageFlashOpacity(d, d, peak) == 0 && imageFlashOpacity(1, d, peak) == 0);   // gone by the duration
}

} // namespace

int main() {
    base64Vectors();
    plainTextHasTheWordsInPlace();
    htmlIsInReadingOrderWithTheOriginalBytes();
    copyImageIsTheOriginalBytes();
    fileNames();
    platformTypes();
    menuOpensOnARightPressOnTheImage();
    menuPressAndSlide();
    menuClosesWithNothingDone();
    menuStaysInTheWindow();
    longPressAtTheThreshold();
    flashEnvelope();
    if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
    return failures ? 1 : 0;
}
