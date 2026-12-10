// Issue #1098 on macOS's real clipboard: what nexus's copy writes (src/clip_write.h writeClip, through Prax's
// prAppDataWrite) read back by another process, osascript, as another app pastes it. The paragraph-image-paragraph
// fixture's two copies: Copy Image (its original PNG bytes, byte for byte, its full-size pixels as TIFF, its words) and a
// selection across it (HTML with the image itself between the paragraphs, plain text with the image's words in place).
// The person's clipboard is saved first and put back after, every item and type, whatever happens in between.

#import <AppKit/AppKit.h>

#include "clip_write.h"
#include "image_clip.h"

#include "pr/app_select.h"
#include "pr/compress_select.h"
#include "pr/png.h"

#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace nexus;

int failures = 0;
#define CHECK(x) do { if (!(x)) { ++failures; std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); } } while (0)

// The clipboard as it was: each item's every type and its bytes.
struct Saved {
    std::vector<NSDictionary<NSPasteboardType, NSData*>*> items;
};

Saved save() {
    Saved saved;
    for (NSPasteboardItem* item in NSPasteboard.generalPasteboard.pasteboardItems) {
        NSMutableDictionary* types = [NSMutableDictionary dictionary];
        for (NSPasteboardType type in item.types)
            if (NSData* data = [item dataForType:type]) types[type] = data;
        saved.items.push_back(types);
    }
    return saved;
}

void restore(const Saved& saved) {
    NSPasteboard* board = NSPasteboard.generalPasteboard;
    [board clearContents];
    NSMutableArray* items = [NSMutableArray array];
    for (NSDictionary<NSPasteboardType, NSData*>* types : saved.items) {
        NSPasteboardItem* item = [[NSPasteboardItem alloc] init];
        for (NSPasteboardType type in types) [item setData:types[type] forType:type];
        [items addObject:item];
    }
    if (items.count) [board writeObjects:items];
}

// Another app's read of the clipboard: osascript, in a process of its own, writing what it found to `dir`.
std::string outside(const std::string& dir) {
    const std::string script =
        "ObjC.import('AppKit'); ObjC.import('Foundation');"
        "var pb = $.NSPasteboard.generalPasteboard;"
        "function put(type, name) { var d = pb.dataForType(type); if (d.isNil()) return 'none';"
        "  d.writeToFileAtomically('" + dir + "/' + name, true); return 'ok'; }"
        "[put('public.png', 'png'), put('public.tiff', 'tiff'), put('public.html', 'html'),"
        " put('public.utf8-plain-text', 'text')].join(',')";
    const std::string command = "/usr/bin/osascript -l JavaScript -e \"" + script + "\" 2>&1";
    std::string out;
    if (FILE* p = popen(command.c_str(), "r")) {
        char buffer[512];
        while (fgets(buffer, sizeof buffer, p)) out += buffer;
        pclose(p);
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

std::string slurp(const std::string& path) {
    std::string out;
    if (FILE* f = std::fopen(path.c_str(), "rb")) {
        char buffer[65536];
        std::size_t n;
        while ((n = std::fread(buffer, 1, sizeof buffer, f)) > 0) out.append(buffer, n);
        std::fclose(f);
    }
    return out;
}

std::string fixturePng() {
    // 640 x 320, a gradient, so a downscaled copy could not pass for it.
    std::vector<uint8_t> pixels(640 * 320 * 4);
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        pixels[i] = uint8_t(i / 4 % 640 / 3);
        pixels[i + 1] = uint8_t(i / 4 / 640);
        pixels[i + 2] = 0x80;
        pixels[i + 3] = 0xff;
    }
    std::unique_ptr<PrCompressCodecSet, decltype(&prCompressCodecSetDestroy)> codecs(prCompressCodecSetCreateDefault(),
        prCompressCodecSetDestroy);
    const PrPixelView view{pixels.data(), 640 * 4, {640, 320}};
    std::string png(prPngEncode(view, 0, codecs.get(), nullptr, 0), '\0');
    prPngEncode(view, 0, codecs.get(), reinterpret_cast<uint8_t*>(png.data()), png.size());
    return png;
}

} // namespace

int main() {
    @autoreleasepool {
        const std::string dir = std::string(NSTemporaryDirectory().UTF8String) + "nexus-clip-" +
            std::to_string(getpid());
        [NSFileManager.defaultManager createDirectoryAtPath:@(dir.c_str()) withIntermediateDirectories:YES
                                                attributes:nil error:nil];
        PrAppOptions options = prAppOptionsDefault();
        options.headless = true;
        PrApp* app = prAppCreate(PrAppBackend_Default, &options);
        CHECK(app != nullptr);
        if (!app) return 1;
        const Saved saved = save();

        const auto png = std::make_shared<const std::string>(fixturePng());
        ImageFacts facts;
        std::string why;
        CHECK(checkImage(*png, &facts, &why));
        const ClipImage image{"/ai/alex/chart.png", "chart", png, facts};
        const char* pattern = "[Image: {image}]";

        // Copy Image: the original bytes as public.png, byte for byte, and then the full-size pixels as TIFF.
        CHECK(writeClip(app, clipOfImage(image, pattern)));
        std::string found;
        for (int i = 0; i < 50; ++i) {
            found = outside(dir);
            if (found.find("ok,ok") == 0) break;    // the pixels' write came
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        CHECK(found.find("ok,ok,ok,ok") == 0);
        CHECK(slurp(dir + "/png") == *png);
        NSImage* tiff = [[NSImage alloc] initWithData:[NSData dataWithContentsOfFile:@((dir + "/tiff").c_str())]];
        NSBitmapImageRep* rep = tiff ? (NSBitmapImageRep*)tiff.representations.firstObject : nil;
        CHECK(rep && rep.pixelsWide == 640 && rep.pixelsHigh == 320);
        CHECK(slurp(dir + "/text") == "[Image: chart (/ai/alex/chart.png)]");

        // A selection across the image: HTML in reading order with the image itself, and the words in plain text.
        const std::vector<ClipPiece> pieces{{"Above the picture.", {}}, {{}, image}, {"Below the picture.", {}}};
        CHECK(writeClip(app, clipOfPieces(pieces, pattern)));
        found = outside(dir);
        CHECK(found == "none,none,ok,ok");
        const std::string html = slurp(dir + "/html");
        const auto p1 = html.find("<p>Above the picture.</p>");
        const auto img = html.find("<img src=\"data:image/png;base64," + base64(*png) + "\"");
        const auto p2 = html.find("<p>Below the picture.</p>");
        CHECK(p1 != std::string::npos && img != std::string::npos && p2 != std::string::npos && p1 < img && img < p2);
        CHECK(slurp(dir + "/text") ==
              "Above the picture.\n\n[Image: chart (/ai/alex/chart.png)]\n\nBelow the picture.");

        stopClipWrites();
        restore(saved);
        prAppDestroy(app);
        [NSFileManager.defaultManager removeItemAtPath:@(dir.c_str()) error:nil];
    }
    if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
    return failures ? 1 : 0;
}
