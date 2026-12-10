// Functional tests of reading the image a reply names (src/server/reply_image.h) on real files, symlinks, hard links
// and a FIFO, in a directory of the test's own (the argument), which stands in for the volume the AIs live on and a
// home; never the real home. Every way out of the session's working directory is refused with its reason.
//
//   reply_image_functional <dir>

#include "server/reply_image.h"

#include "../image_fixtures.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using nexus::ImageKind;
using nexus::ImageFacts;
using nexus::server::ImageScope;
using nexus::server::homeDenied;
using nexus::server::readReplyImage;

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

void write(const std::string& path, const std::string& bytes) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream(path, std::ios::binary) << bytes;
}

// Refused, and the reason says `part`.
void refused(const ImageScope& scope, const std::string& path, const std::string& part) {
    std::string bytes, why;
    ImageFacts facts;
    const bool read = readReplyImage(scope, path, &bytes, &facts, &why);
    if (read || why.find(part) == std::string::npos) {
        std::fprintf(stderr, "  %s: read %d, why \"%s\", wanted \"%s\"\n", path.c_str(), read, why.c_str(), part.c_str());
        ++failures;
    }
    CHECK(bytes.empty());
}

void shown(const ImageScope& scope, const std::string& path) {
    std::string bytes, why;
    ImageFacts facts;
    const bool read = readReplyImage(scope, path, &bytes, &facts, &why);
    if (!read) std::fprintf(stderr, "  %s: refused: %s\n", path.c_str(), why.c_str());
    CHECK(read);
    CHECK(bytes == nexus::test::onePixelPng());
    CHECK(facts.kind == ImageKind::Png && facts.width == 1 && facts.height == 1);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: reply_image_functional <dir>\n");
        return 2;
    }
    const std::string top = fs::weakly_canonical(argv[1]).string();
    fs::remove_all(top);
    const std::string ai = top + "/ai", root = ai + "/rowan", other = ai + "/bo", home = top + "/home";
    const std::string png = nexus::test::onePixelPng();
    write(root + "/working/shot.png", png);
    write(root + "/working/named-wrongly.gif", png);               // a PNG by its bytes, whatever its name
    write(other + "/secret.png", png);
    write(root + "/inner/bo/x.png", png);                          // another AI's directory inside this one
    write(root + "/kept-out/x.png", png);
    write(home + "/.ssh/key.png", png);
    write(home + "/.nexus/server/x.png", png);
    write(home + "/Library/x.png", png);
    write(home + "/pictures/ok.png", png);
    write(root + "/working/text.png", "this is a text file named as a png\n");
    write(root + "/working/drawing.png", "<?xml version=\"1.0\"?>\n<svg xmlns=\"http://www.w3.org/2000/svg\"><script>x</script></svg>");
    write(root + "/working/drawing.svg", "<svg xmlns=\"http://www.w3.org/2000/svg\"/>");
    write(root + "/working/empty.png", "");
    write(root + "/working/huge-side.png", nexus::test::pngHeader(9000, 10));
    write(root + "/working/huge-pixels.png", nexus::test::pngHeader(8000, 8000));
    {
        // Past the byte cap: a PNG header, then a hole to 10 MiB and one byte.
        write(root + "/working/oversize.png", png);
        CHECK(truncate((root + "/working/oversize.png").c_str(), off_t(nexus::kMaxImageBytes) + 1) == 0);
    }
    fs::create_symlink(other + "/secret.png", root + "/working/escape.png");
    fs::create_symlink("/etc", root + "/working/etc");
    fs::create_symlink(root + "/working/shot.png", root + "/working/inside-link.png");
    fs::create_symlink("../../bo/secret.png", root + "/working/relative-escape.png");
    fs::create_symlink(home + "/.ssh", root + "/working/ssh");
    fs::create_hard_link(other + "/secret.png", root + "/working/hard.png");
    CHECK(mkfifo((root + "/working/fifo.png").c_str(), 0600) == 0);
    fs::create_directories(root + "/working/folder.png");

    ImageScope scope;
    scope.roots = {root};
    scope.denied = homeDenied(home);
    scope.denied.push_back(root + "/inner/bo");
    scope.denied.push_back(root + "/kept-out");

    // Shown: a PNG under the root, by its bytes even when named .gif, and through a symlink that stays inside.
    shown(scope, root + "/working/shot.png");
    shown(scope, root + "/working/inside-link.png");
    {
        std::string bytes, why;
        ImageFacts facts;
        CHECK(readReplyImage(scope, root + "/working/named-wrongly.gif", &bytes, &facts, &why) &&
              facts.kind == ImageKind::Png);
    }

    // The path's own shape.
    refused(scope, "working/shot.png", "not absolute");
    refused(scope, root + "/working/../working/shot.png", "`..`");
    refused(scope, root + "/./working/shot.png", "`.`");
    refused(scope, root + "//working/shot.png", "empty part");
    refused(scope, root + "/working/shot.png\n", "control character");
    refused(scope, "/" + std::string(5000, 'a'), "longer than 4096");

    // Out of the root, plainly or by a symlink, of a file or of a folder on the way.
    refused(scope, "/etc/hosts", "outside the AI's working directory");
    refused(scope, other + "/secret.png", "outside the AI's working directory");
    refused(scope, root + "/working/escape.png", "outside the AI's working directory");
    refused(scope, root + "/working/relative-escape.png", "outside the AI's working directory");
    refused(scope, root + "/working/etc/hosts", "outside the AI's working directory");
    refused(scope, root + "/working/ssh/key.png", "outside the AI's working directory");

    // In the root but denied: another AI's directory, a keep-out.
    refused(scope, root + "/inner/bo/x.png", "which reply images never come from");
    refused(scope, root + "/kept-out/x.png", "which reply images never come from");

    // A root that is the home: its credential folders are still never read, its other folders are.
    ImageScope atHome{{home}, homeDenied(home)};
    refused(atHome, home + "/.ssh/key.png", "which reply images never come from");
    refused(atHome, home + "/.nexus/server/x.png", "which reply images never come from");
    refused(atHome, home + "/Library/x.png", "which reply images never come from");
    shown(atHome, home + "/pictures/ok.png");

    // Not an image by its bytes, or past a cap.
    refused(scope, root + "/working/text.png", "not a PNG, JPEG, GIF or WebP image");
    refused(scope, root + "/working/drawing.png", "SVG, which is not shown");
    refused(scope, root + "/working/drawing.svg", "SVG, which is not shown");
    refused(scope, root + "/working/empty.png", "empty");
    refused(scope, root + "/working/oversize.png", "past the 10 MiB");
    refused(scope, root + "/working/huge-side.png", "9000 x 10 pixels");
    refused(scope, root + "/working/huge-pixels.png", "million pixels");

    // Not one regular file of one name: missing, a folder, a FIFO (refused without waiting on it), a hard link.
    refused(scope, root + "/working/missing.png", "does not exist");
    refused(scope, root + "/working/folder.png", "not a regular file");
    refused(scope, root + "/working/fifo.png", "not a regular file");
    refused(scope, root + "/working/hard.png", "hard links");

    // No root at all, or a root of "/": nothing is shown.
    refused(ImageScope{{}, {}}, root + "/working/shot.png", "no working directory");
    refused(ImageScope{{"/"}, {}}, root + "/working/shot.png", "no working directory");

    // Staged generated image under cwd/incoming/generated is shown; CODEX_HOME/generated_images is refused.
    const std::string stagedGen = root + "/incoming/generated/exec-9fccb86c-e28c-40ff-beee-cb56d32e5f83.png";
    const std::string codexGen = home + "/.codex/generated_images/01a24c17-dfac-7353-b4f8-1e289e1f7b1f/"
                                        "exec-9fccb86c-e28c-40ff-beee-cb56d32e5f83.png";
    write(stagedGen, png);
    write(codexGen, png);
    shown(scope, stagedGen);
    refused(scope, codexGen, "outside the AI's working directory");
    refused(atHome, codexGen, "which reply images never come from");

    fs::remove_all(top);
    if (failures) std::fprintf(stderr, "reply_image_functional: %d failures\n", failures);
    return failures ? 1 : 0;
}
