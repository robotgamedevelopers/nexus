// The transcript's moving parts that hold no window: the find bar's matches and cursor, a quoted paragraph's text, what a
// copy across an image writes, and the image menu's gesture. The cases are v1.0.80's (tests/window/reading_test.cpp,
// tests/model/image_clip_test.cpp). No OS, no Prax, no clock.
#include "../clip_content.h"
#include "../image_menu.h"
#include "../quote_text.h"
#include "../transcript_find.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::window;

int failures = 0;
#define CHECK(x) do { if (!(x)) { ++failures; std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); } } while (0)

// The bytes stand for an image: only their magic is read.
std::string onePixelPng() { return std::string("\x89PNG\r\n\x1a\n", 8) + "pixels"; }

ClipImage chart() { return ClipImage{"/ai/alex/chart.png", "chart", std::make_shared<const std::string>(onePixelPng())}; }

std::vector<ClipPiece> fixture() {
    return {ClipPiece{"Above the picture.", {}}, ClipPiece{{}, chart()}, ClipPiece{"Below the picture.", {}}};
}

void quotes() {
    CHECK(quoteForPrompt("One line.", "") == "> One line.\n\n");
    CHECK(quoteForPrompt("First.\n\nSecond.\n", "") == "> First.\n>\n> Second.\n\n");
    CHECK(quoteForPrompt("Line\r\nNext", "") == "> Line\n> Next\n\n");
    CHECK(quoteForPrompt("Q", "Hi") == "\n\n> Q\n\n");
    CHECK(quoteForPrompt("Q", "Hi\n") == "\n> Q\n\n");
    CHECK(quoteForPrompt("Q", "Hi\n\n") == "> Q\n\n");
    CHECK(quoteForPrompt("\n \n", "Hi").empty());
}

// v1's Entry, as far as these need it, and what the finder is told of it.
struct Entry {
    std::uint8_t kind;
    std::string text;
    int at;
    std::uint64_t origin;
};
std::vector<FindEntry> known(const std::vector<Entry>& list) {
    std::vector<FindEntry> out;
    for (const Entry& e : list) out.push_back(FindEntry{e.kind, e.text.size(), e.origin});
    return out;
}

void finds() {
    CHECK((TranscriptFind::find("Apple apple APPLE", "apple") == std::vector<std::size_t>{0, 6, 12}));
    CHECK((TranscriptFind::find("aaaa", "aa") == std::vector<std::size_t>{0, 2}));
    CHECK(TranscriptFind::find("é", "É").empty());   // only ASCII letters fold
    std::vector<Entry> t{{0, "one apple", 0, 5}, {0, "no", 0, 6}, {0, "apple apple", 0, 7}};
    const auto units = [&](std::size_t i) { return std::vector<std::string>{t[i].text}; };
    TranscriptFind f;
    f.setQuery("apple");
    f.refresh(known(t), 1, units);
    CHECK(f.count() == 3 && f.position() == 2u && f.current()->origin == 7 && f.current()->ordinal == 1);
    CHECK(f.matchesIn(0) == 1 && f.matchesIn(1) == 0 && f.matchesIn(2) == 2);
    f.next();
    CHECK(f.position() == 0u);
    f.previous();
    f.previous();
    CHECK(f.position() == 1u && f.current()->origin == 7 && f.current()->ordinal == 0);
    // History arrives before: the cursor stays on its match.
    t.insert(t.begin(), Entry{0, "apple history", 0, 4});
    f.refresh(known(t), 2, units);
    CHECK(f.count() == 4 && f.position() == 2u && f.current()->origin == 7 && f.current()->ordinal == 0);
    // Its entry goes: the next match after it.
    t.pop_back();
    f.refresh(known(t), 3, units);
    CHECK(f.count() == 2 && f.position() == 1u && f.current()->origin == 5);
    f.setQuery("");
    f.refresh(known(t), 3, units);
    CHECK(f.count() == 0 && !f.current());
    f.setQuery(std::string(300, 'q'));
    CHECK(f.query().size() == TranscriptFind::kMaxQueryBytes);
}

// An entry from the server keeps its units: a new query searches them without asking again, an entry that grows or
// changes kind is asked again, and forget() lets go of them all (docs/frame-budget.md, the audit of 2026-12-02).
void findKeepsUnits() {
    std::vector<Entry> t{
        {0, "Apple pie", 0, 1}, {0, "an APPLE", 0, 2}, {1, "apple", 0, 0}};
    std::vector<int> asked(3, 0);
    const auto units = [&](std::size_t i) {
        ++asked[i];
        return std::vector<std::string>{t[i].text, "and an apple"};
    };
    TranscriptFind f;
    f.setQuery("apple");
    f.refresh(known(t), 1, units);
    CHECK(f.count() == 6 && asked == (std::vector<int>{1, 1, 1}));
    // A new query: the kept units, case folded as find() folds; the window's own entry (no origin) is asked again.
    f.setQuery("APPLE P");
    f.refresh(known(t), 1, units);
    CHECK(f.count() == 1 && f.matchesIn(0) == 1 && asked == (std::vector<int>{1, 1, 2}));
    f.setQuery("an");
    f.refresh(known(t), 1, units);
    CHECK(f.count() == 7 && f.matchesIn(1) == 3 && asked == (std::vector<int>{1, 1, 3}));
    // The open entry grows: only it is asked again, and its count is the new text's.
    t[1].text = "an APPLE and more";
    f.refresh(known(t), 2, units);
    CHECK(f.count() == 8 && f.matchesIn(1) == 4 && asked == (std::vector<int>{1, 2, 4}));
    // It changes kind at the same length: asked again.
    t[0].kind = 2;
    f.refresh(known(t), 3, units);
    CHECK(asked == (std::vector<int>{2, 2, 5}));
    // Forgotten: every entry is asked again.
    f.forget();
    f.refresh(known(t), 3, units, true);
    CHECK(f.count() == 8 && asked == (std::vector<int>{3, 3, 6}));
}

// The find bar makes units within a budget of bytes a call, the newest entries first, and counts only what is made:
// pending() until every entry is made, and the cursor stays on its match as older matches are counted.
void findMakesUnitsOverFrames() {
    std::vector<Entry> t;
    for (std::uint64_t i = 0; i < 10; ++i) t.push_back(Entry{0, "apple " + std::to_string(i), 0, i + 1});
    std::vector<int> asked(t.size(), 0);
    const auto units = [&](std::size_t i) {
        ++asked[i];
        return std::vector<std::string>{t[i].text};
    };
    TranscriptFind f;
    // The bar opens with no query: it starts making units, two entries (7 bytes each) a call.
    f.refresh(known(t), 1, units, true, 14);
    CHECK(f.pending() && f.count() == 0 && asked[9] == 1 && asked[8] == 1 && asked[7] == 0);
    f.setQuery("apple");
    f.refresh(known(t), 1, units, true, 14);
    CHECK(f.pending() && f.count() == 4 && f.current() && f.current()->entry == 9);
    f.previous();       // on entry 8
    // An entry past the whole budget is made alone; a budget of 0 makes nothing and counts what is made.
    f.refresh(known(t), 1, units, false, 3);
    CHECK(f.pending() && f.count() == 5 && f.current()->entry == 8);
    f.refresh(known(t), 1, units, false, 0);
    CHECK(f.pending() && f.count() == 5);
    for (int i = 0; i < 10 && f.pending(); ++i) f.refresh(known(t), 1, units, false, 14);
    CHECK(!f.pending() && f.count() == 10 && f.current()->entry == 8);
    CHECK(asked == std::vector<int>(t.size(), 1));     // each made once
    // With no budget, as before: every entry at once.
    TranscriptFind g;
    g.setQuery("apple");
    g.refresh(known(t), 1, units);
    CHECK(!g.pending() && g.count() == 10 && g.current()->entry == 9);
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
    const std::string img = "<img src=\"data:image/png;base64," + base64(onePixelPng()) + "\" alt=\"chart\">";
    CHECK(clip.html == "<meta charset=\"utf-8\"><div><p>Above the picture.</p><p>" + img +
                       "</p><p>Below the picture.</p></div>");
    CHECK(!clip.image);
    // Text alone: no HTML, so a copy of text is the text, as ever.
    const auto text = clipOfPieces({ClipPiece{"One.\n\nTwo <b>&", {}}}, kPattern);
    CHECK(text.html.empty() && text.text == "One.\n\nTwo <b>&");
    // Escaped, paragraphs and line breaks kept, once an image makes HTML.
    const auto mixed = clipOfPieces({ClipPiece{"a<b\nc&d\n\ne\"f", {}}, ClipPiece{{}, chart()}}, kPattern);
    CHECK(mixed.html.rfind("<meta charset=\"utf-8\"><div><p>a&lt;b<br>c&amp;d</p><p>e&quot;f</p><p><img", 0) == 0);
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
    CHECK(*clip.image == onePixelPng());
    CHECK(sniffImage(*clip.image) == ImageKind::Png);
    CHECK(clip.text == "[Image: chart (/ai/alex/chart.png)]");
    CHECK(clip.html.find("base64," + base64(onePixelPng())) != std::string::npos);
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

ImageMenuLayout menuAt(float x, float y) {
    return layoutImageMenu(x, y, 1, 100, 1000, 780, 44, 14);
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
    const auto l = layoutImageMenu(990, 770, 1, 100, 1000, 780, 44, 14);
    CHECK(l.menu.right <= 1000 && l.menu.bottom <= 780 && l.menu.left >= 0 && l.menu.top >= 0);
    CHECK(l.rows.size() == 1 && l.rows[0].height() >= kMinImageRowHeight);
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
    quotes();
    finds();
    findKeepsUnits();
    findMakesUnitsOverFrames();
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
    flashEnvelope();
    if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
    return failures ? 1 : 0;
}
