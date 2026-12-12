// Unit tests of what an image's bytes are (src/image_check.h) and of the window's record of the images replies name
// (src/reply_images.h). Logic only: no time, no sockets, no files.

#include "image_check.h"
#include "reply_images.h"

#include "../image_fixtures.h"

#include <cstdio>
#include <string>

namespace {

using namespace nexus;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool says(std::string_view bytes, const std::string& part) {
    ImageFacts facts;
    std::string why;
    return !checkImage(bytes, &facts, &why) && why.find(part) != std::string::npos;
}

void kinds() {
    ImageFacts f;
    std::string why;
    CHECK(checkImage(test::onePixelPng(), &f, &why) && f.kind == ImageKind::Png && f.width == 1 && f.height == 1);
    CHECK(checkImage(test::gifHeader(320, 200), &f, &why) && f.kind == ImageKind::Gif && f.width == 320 && f.height == 200);
    CHECK(checkImage(test::jpegHeader(640, 480), &f, &why) && f.kind == ImageKind::Jpeg && f.width == 640 && f.height == 480);
    CHECK(checkImage(test::webpHeader(100, 50), &f, &why) && f.kind == ImageKind::Webp && f.width == 100 && f.height == 50);
    CHECK(imageMediaType(ImageKind::Webp) == "image/webp" && imageMediaType(ImageKind::None).empty());
}

void refusals() {
    CHECK(says("", "empty"));
    CHECK(says("just some words, named shot.png", "not a PNG, JPEG, GIF or WebP"));
    CHECK(says("<svg xmlns=\"http://www.w3.org/2000/svg\" onload=\"x()\"/>", "SVG"));
    CHECK(says("\xef\xbb\xbf  <?xml version=\"1.0\"?><svg/>", "SVG"));
    CHECK(says("BM\x36\x00\x00\x00", "not a PNG"));                  // a BMP: real, but not one of the four
    CHECK(says(std::string("\x89PNG\r\n\x1a\n", 8), "header is damaged"));
    CHECK(says(test::pngHeader(0, 10), "header is damaged"));
    CHECK(says(test::pngHeader(8193, 1), "8193 x 1 pixels"));
    CHECK(says(test::pngHeader(8192, 8192), "million pixels"));
    std::string big = test::onePixelPng();
    big.resize(kMaxImageBytes + 1);
    CHECK(says(big, "past the 10 MiB"));
    CHECK(says(std::string("\xff\xd8\xff\xd9", 4), "header is damaged"));   // a JPEG that ends before a frame
}

const ImageRef kA{1, "/ai/rowan/a.png"}, kB{1, "/ai/rowan/b.png"}, kC{2, "/ai/rowan/a.png"};

void asks() {
    ReplyImages images;
    CHECK(images.want(kA, 1).state == ImageState::Wanted);
    images.want(kB, 1);
    images.want(kC, 1);
    // At most two in flight, in the order wanted; a second issue asks nothing more.
    const auto first = images.issue();
    CHECK(first.size() == 2 && first[0] == kA && first[1] == kB);
    CHECK(images.issue().empty() && images.inFlight() == 2);
    // A slot that is not asked for takes no answer.
    images.answer(kC, ImageAnswer::Bytes, test::onePixelPng());
    CHECK(images.find(kC)->state == ImageState::Wanted);
    images.answer(kA, ImageAnswer::Bytes, test::onePixelPng());
    CHECK(images.find(kA)->state == ImageState::Shown && images.find(kA)->facts.width == 1);
    // Bytes that are no image are refused here too, whatever the server said.
    images.answer(kB, ImageAnswer::Bytes, "#!/bin/sh\n");
    CHECK(images.find(kB)->state == ImageState::Refused &&
          images.find(kB)->why.find("what came is no image") != std::string::npos);
    CHECK(images.issue() == std::vector<ImageRef>{kC});
    images.answer(kC, ImageAnswer::Refused, "/ai/rowan/a.png is outside the AI's working directory");
    CHECK(images.find(kC)->why == "/ai/rowan/a.png is outside the AI's working directory");
    // A refusal stays: drawing it again asks nothing.
    images.want(kC, 2);
    CHECK(images.issue().empty());
    // A refusal without words still says something.
    ReplyImages other;
    other.want(kA, 1);
    other.issue();
    other.answer(kA, ImageAnswer::Refused, "");
    CHECK(!other.find(kA)->why.empty());
}

void unreached() {
    ReplyImages images;
    images.want(kA, 1);
    for (unsigned i = 1; i < ReplyImages::kMaxTries; ++i) {
        CHECK(images.issue() == std::vector<ImageRef>{kA});
        images.answer(kA, ImageAnswer::Unreached, "ssh: connect to host studio port 22: Connection refused");
        CHECK(images.find(kA)->state == ImageState::Wanted);
    }
    CHECK(images.issue() == std::vector<ImageRef>{kA});
    images.answer(kA, ImageAnswer::Unreached, "ssh: connect to host studio port 22: Connection refused");
    CHECK(images.find(kA)->state == ImageState::Refused);
    CHECK(images.find(kA)->why.find("could not be reached") != std::string::npos);
    CHECK(images.find(kA)->why.find("Connection refused") != std::string::npos);
}

void trims() {
    ReplyImages images;
    // Seven images of 9.5 MiB each, past the 64 MiB held: the least recently drawn goes, the one drawn this frame stays.
    std::string big = test::pngHeader(100, 100);
    big.resize(kMaxImageBytes - 512 * 1024);
    for (std::uint64_t i = 0; i < 7; ++i) {
        const ImageRef ref{1, "/ai/rowan/" + std::to_string(i) + ".png"};
        images.want(ref, 10 + i);
        CHECK(images.issue() == std::vector<ImageRef>{ref});
        images.answer(ref, ImageAnswer::Bytes, big);
        CHECK(images.find(ref)->state == ImageState::Shown);
    }
    images.want({1, "/ai/rowan/0.png"}, 20);       // drawn again now: it stays
    const auto gone = images.trim(20);
    CHECK((gone == std::vector<ImageRef>{ImageRef{1, "/ai/rowan/1.png"}}));
    CHECK(images.heldBytes() <= ReplyImages::kMaxHeldBytes);
    CHECK(images.find({1, "/ai/rowan/0.png"}) != nullptr);
    // Let go, it is asked again when drawn again.
    images.want({1, "/ai/rowan/1.png"}, 21);
    CHECK((images.issue() == std::vector<ImageRef>{ImageRef{1, "/ai/rowan/1.png"}}));
}

} // namespace

int main() {
    kinds();
    refusals();
    asks();
    unreached();
    trims();
    // checkImage handles null optional output pointers cleanly.
    CHECK(!checkImage({}, nullptr, nullptr));
    CHECK(checkImage(test::pngHeader(4, 4), nullptr, nullptr));
    if (failures) std::fprintf(stderr, "reply_images_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
