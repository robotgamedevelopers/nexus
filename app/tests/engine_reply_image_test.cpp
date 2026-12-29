// Reading the image a reply names (app/engine/reply_image.h) on real files, symlinks, hard links, a FIFO and a
// device, in this test's own working directory, which stands in for the volume the AIs live on and a home; never
// the real home. Every way out of the session's project directory is refused with its code, as v1.0.80's
// tests/server/reply_image_functional.cpp refuses it. A crafted window blob id reaches this reader with any path it
// likes, so each refusal here is one a window can no longer turn into a read.
#include "app/engine/reply_image.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using nexus::app::engine::ReplyImageKind;
using nexus::app::engine::ReplyImageRead;
using nexus::app::engine::ReplyImageScope;
using nexus::app::engine::check_reply_image_bytes;
using nexus::app::engine::home_login_folders;
using nexus::app::engine::kMaxReplyImageBytes;
using nexus::app::engine::read_reply_image;

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

// A 1 x 1 RGB PNG that decodes.
std::string one_pixel_png() {
    static const unsigned char bytes[] = {
        0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 1, 0, 0, 0, 1, 8, 2, 0, 0,
        0, 0x90, 'w', 'S', 0xde, 0, 0, 0, 12, 'I', 'D', 'A', 'T', 8, 0xd7, 'c', 0xf8, 0xcf, 0xc0, 0, 0, 3, 1, 1, 0,
        0x18, 0xdd, 0x8d, 0xb0, 0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xae, 'B', '`', 0x82};
    return std::string(reinterpret_cast<const char*>(bytes), sizeof bytes);
}

// A PNG header of `w` x `h`: enough for its extent, not to decode.
std::string png_header(std::uint32_t w, std::uint32_t h) {
    std::string b = one_pixel_png().substr(0, 33);
    for (int i = 0; i < 4; ++i) {
        b[16 + i] = char((w >> (24 - 8 * i)) & 0xff);
        b[20 + i] = char((h >> (24 - 8 * i)) & 0xff);
    }
    return b;
}

std::string gif_header(std::uint16_t w, std::uint16_t h) {
    std::string b = "GIF89a";
    b += char(w & 0xff); b += char(w >> 8); b += char(h & 0xff); b += char(h >> 8);
    b += std::string(4, '\0');
    return b;
}

std::string jpeg_header(std::uint16_t w, std::uint16_t h) {
    std::string b = "\xff\xd8\xff\xe0";
    b += std::string("\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00", 16);
    b += std::string("\xff\xc0\x00\x11\x08", 5);
    b += char(h >> 8); b += char(h & 0xff); b += char(w >> 8); b += char(w & 0xff);
    b += std::string(10, '\0');
    return b;
}

std::string webp_header(std::uint32_t w, std::uint32_t h) {
    std::string b = "RIFF";
    b += std::string("\x20\x00\x00\x00", 4);
    b += "WEBPVP8L";
    b += std::string("\x10\x00\x00\x00", 4);
    b += '\x2f';
    const std::uint32_t bits = (w - 1) | ((h - 1) << 14);
    for (int i = 0; i < 4; ++i) b += char((bits >> (8 * i)) & 0xff);
    b += std::string(8, '\0');
    return b;
}

std::vector<std::uint8_t> bytes_of(const std::string& s) { return std::vector<std::uint8_t>(s.begin(), s.end()); }

void write(const std::string& path, const std::string& bytes) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream(path, std::ios::binary) << bytes;
}

// Refused, with exactly this code, and no bytes.
void refused(const ReplyImageScope& scope, const std::string& path, const std::string& code,
             const std::string& detail = {}) {
    const ReplyImageRead r = read_reply_image(scope, path);
    if (r.ok || r.refusal != code || (!detail.empty() && r.detail != detail)) {
        std::fprintf(stderr, "  %s: ok %d, refusal \"%s\" detail \"%s\", wanted \"%s\" \"%s\"\n", path.c_str(), r.ok,
                     r.refusal.c_str(), r.detail.c_str(), code.c_str(), detail.c_str());
        ++failures;
    }
    CHECK(r.bytes.empty());
}

void shown(const ReplyImageScope& scope, const std::string& path) {
    const ReplyImageRead r = read_reply_image(scope, path);
    if (!r.ok) std::fprintf(stderr, "  %s: refused: %s %s\n", path.c_str(), r.refusal.c_str(), r.detail.c_str());
    CHECK(r.ok);
    CHECK(r.bytes == bytes_of(one_pixel_png()));
    CHECK(r.facts.kind == ReplyImageKind::Png && r.facts.width == 1 && r.facts.height == 1);
}

void test_image_bytes() {
    nexus::app::engine::ReplyImageFacts facts;
    std::string code, detail;
    CHECK(check_reply_image_bytes(bytes_of(gif_header(40, 30)), &facts, &code, &detail) &&
          facts.kind == ReplyImageKind::Gif && facts.width == 40 && facts.height == 30);
    std::string older = gif_header(40, 30);
    older.replace(0, 6, "GIF87a");
    CHECK(check_reply_image_bytes(bytes_of(older), &facts, &code, &detail) && facts.kind == ReplyImageKind::Gif &&
          facts.width == 40 && facts.height == 30);
    CHECK(check_reply_image_bytes(bytes_of(png_header(50, 60)), &facts, &code, &detail) &&
          facts.kind == ReplyImageKind::Png && facts.width == 50 && facts.height == 60);
    CHECK(check_reply_image_bytes(bytes_of(jpeg_header(640, 480)), &facts, &code, &detail) &&
          facts.kind == ReplyImageKind::Jpeg && facts.width == 640 && facts.height == 480);
    CHECK(check_reply_image_bytes(bytes_of(webp_header(300, 200)), &facts, &code, &detail) &&
          facts.kind == ReplyImageKind::Webp && facts.width == 300 && facts.height == 200);
    CHECK(!check_reply_image_bytes(bytes_of("\x89PNG\r\n\x1a\n" + std::string(4, '\0')), &facts, &code, &detail) &&
          code == "damaged-header" && detail == "png");
    CHECK(!check_reply_image_bytes(bytes_of(gif_header(9000, 1)), &facts, &code, &detail) && code == "image-too-big" &&
          detail == "9000x1");
    CHECK(!check_reply_image_bytes({}, &facts, &code, &detail) && code == "empty");
}

}  // namespace

int main() {
    test_image_bytes();

    const std::string top = (fs::canonical(fs::current_path()) / "reply-image-files").string();
    fs::remove_all(top);
    const std::string ai = top + "/ai", root = ai + "/rowan", other = ai + "/bo", home = top + "/home";
    const std::string png = one_pixel_png();
    write(root + "/working/shot.png", png);
    write(root + "/working/named-wrongly.gif", png);  // a PNG by its bytes, whatever its name
    write(other + "/secret.png", png);
    write(root + "/inner/bo/x.png", png);  // another AI's directory inside this one
    write(root + "/kept-out/x.png", png);
    write(home + "/.ssh/key.png", png);
    write(home + "/.nexus/server/x.png", png);
    write(home + "/Library/x.png", png);
    write(home + "/pictures/ok.png", png);
    write(root + "/working/text.png", "this is a text file named as a png\n");
    write(root + "/working/drawing.png",
          "<?xml version=\"1.0\"?>\n<svg xmlns=\"http://www.w3.org/2000/svg\"><script>x</script></svg>");
    write(root + "/working/drawing.svg", "<svg xmlns=\"http://www.w3.org/2000/svg\"/>");
    write(root + "/working/empty.png", "");
    write(root + "/working/huge-side.png", png_header(9000, 10));
    write(root + "/working/huge-pixels.png", png_header(8000, 8000));
    // Past the byte bound: a PNG header, then a hole to 10 MiB and one byte.
    write(root + "/working/oversize.png", png);
    CHECK(truncate((root + "/working/oversize.png").c_str(), off_t(kMaxReplyImageBytes) + 1) == 0);
    fs::create_symlink(other + "/secret.png", root + "/working/escape.png");
    fs::create_symlink("/etc", root + "/working/etc");
    fs::create_symlink(root + "/working/shot.png", root + "/working/inside-link.png");
    fs::create_symlink("../../bo/secret.png", root + "/working/relative-escape.png");
    fs::create_symlink(home + "/.ssh", root + "/working/ssh");
    fs::create_symlink(other, root + "/working/bo-dir");  // a folder on the way that leads out
    fs::create_hard_link(other + "/secret.png", root + "/working/hard.png");
    CHECK(mkfifo((root + "/working/fifo.png").c_str(), 0600) == 0);
    fs::create_directories(root + "/working/folder.png");

    ReplyImageScope scope;
    scope.roots = {root};
    scope.denied = home_login_folders(home);
    scope.denied.push_back(root + "/inner/bo");
    scope.denied.push_back(root + "/kept-out");

    // Shown: a PNG under the root, by its bytes even when named .gif, and through a symlink that stays inside.
    shown(scope, root + "/working/shot.png");
    shown(scope, root + "/working/inside-link.png");
    {
        const ReplyImageRead r = read_reply_image(scope, root + "/working/named-wrongly.gif");
        CHECK(r.ok && r.facts.kind == ReplyImageKind::Png);
    }

    // The path's own shape: traversal never reaches the file system.
    refused(scope, "working/shot.png", "path-not-absolute");
    refused(scope, root + "/working/../working/shot.png", "path-dot-part");
    refused(scope, root + "/working/../../bo/secret.png", "path-dot-part");
    refused(scope, root + "/./working/shot.png", "path-dot-part");
    refused(scope, root + "//working/shot.png", "path-dot-part");
    refused(scope, root + "/working/shot.png\n", "path-control-character");
    refused(scope, "/" + std::string(5000, 'a'), "path-too-long");

    // Out of the root, plainly or by a symlink: at the last step, or a folder on the way.
    refused(scope, "/etc/hosts", "outside-project");
    refused(scope, other + "/secret.png", "outside-project");
    refused(scope, root + "/working/escape.png", "outside-project");
    refused(scope, root + "/working/relative-escape.png", "outside-project");
    refused(scope, root + "/working/etc/hosts", "outside-project");
    refused(scope, root + "/working/ssh/key.png", "outside-project");
    refused(scope, root + "/working/bo-dir/secret.png", "outside-project");

    // In the root but denied: another AI's directory, a keep-out.
    refused(scope, root + "/inner/bo/x.png", "denied", root + "/inner/bo");
    refused(scope, root + "/kept-out/x.png", "denied", root + "/kept-out");

    // A root that is the home: its login folders are still never read, its other folders are.
    ReplyImageScope at_home;
    at_home.roots = {home};
    at_home.denied = home_login_folders(home);
    refused(at_home, home + "/.ssh/key.png", "denied", home + "/.ssh");
    refused(at_home, home + "/.nexus/server/x.png", "denied", home + "/.nexus");
    refused(at_home, home + "/Library/x.png", "denied", home + "/Library");
    for (const char* own : {"/.nexus-v2", "/.nexus-vault-wrap", "/.nexus-v2-vault-wrap"}) {
        write(home + own + "/x.png", png);
        refused(at_home, home + own + "/x.png", "denied", home + own);
    }
    shown(at_home, home + "/pictures/ok.png");
    {   // A project the server keeps in its own state is the AI's; the state beside it is not, nor the key's folder.
        const std::string state = home + "/.nexus-v2", mine = state + "/work/ada";
        write(mine + "/own.png", png);
        ReplyImageScope in_state;
        in_state.roots = {mine};
        in_state.denied = home_login_folders(home, state, mine);
        shown(in_state, mine + "/own.png");
        const auto custom = home_login_folders(home, "/srv/nexus", home + "/work");
        for (const std::string& own : {std::string("/srv/nexus"), std::string("/srv/nexus-vault-wrap"), state}) {
            CHECK(std::find(custom.begin(), custom.end(), own) != custom.end());
        }
    }

    // Not an image by its bytes, or past a bound.
    refused(scope, root + "/working/text.png", "not-image");
    refused(scope, root + "/working/drawing.png", "svg");
    refused(scope, root + "/working/drawing.svg", "svg");
    refused(scope, root + "/working/empty.png", "empty");
    refused(scope, root + "/working/oversize.png", "too-large", std::to_string(kMaxReplyImageBytes + 1));
    refused(scope, root + "/working/huge-side.png", "image-too-big", "9000x10");
    refused(scope, root + "/working/huge-pixels.png", "image-too-big", "8000x8000");

    // Not one regular file of one name: missing, a folder, a FIFO (refused without waiting on it), a hard link,
    // and a device (the system's own /dev/null, inside a root of /dev).
    refused(scope, root + "/working/missing.png", "missing");
    refused(scope, root + "/working/folder.png", "not-regular-file");
    refused(scope, root + "/working/fifo.png", "not-regular-file");
    refused(scope, root + "/working/hard.png", "hard-links");
    {
        ReplyImageScope devices;
        devices.roots = {"/dev"};
        refused(devices, "/dev/null", "not-regular-file");
    }

    // No root at all, or a root of "/": nothing is shown.
    refused(ReplyImageScope{}, root + "/working/shot.png", "no-project");
    {
        ReplyImageScope slash;
        slash.roots = {"/"};
        refused(slash, root + "/working/shot.png", "no-project");
    }

    // A folder on the way swapped for a symlink out of the root between the check and the open: the opened file is
    // checked again, so what was opened is refused, never read. The swap is guarded to have happened.
    {
        write(root + "/swap/inner/pic.png", png);
        write(other + "/inner/pic.png", png);
        bool swapped = false;
        ReplyImageScope racing = scope;
        racing.before_open = [&] {
            fs::rename(root + "/swap/inner", root + "/swap/was-inner");
            fs::create_directory_symlink(other + "/inner", root + "/swap/inner");
            swapped = true;
        };
        const ReplyImageRead r = read_reply_image(racing, root + "/swap/inner/pic.png");
        CHECK(swapped);
        CHECK(!r.ok && r.refusal == "changed-while-opened" && r.bytes.empty());
    }
    // The last step swapped for a symlink between the check and the open: O_NOFOLLOW refuses to open it.
    {
        write(root + "/swap2/pic.png", png);
        bool swapped = false;
        ReplyImageScope racing = scope;
        racing.before_open = [&] {
            fs::remove(root + "/swap2/pic.png");
            fs::create_symlink(other + "/secret.png", root + "/swap2/pic.png");
            swapped = true;
        };
        const ReplyImageRead r = read_reply_image(racing, root + "/swap2/pic.png");
        CHECK(swapped);
        CHECK(!r.ok && r.refusal == "changed-while-opened" && r.bytes.empty());
    }

    // A generated image staged under the project is shown; one left in the AI's login home is not.
    const std::string staged = root + "/incoming/generated/exec-1.png";
    const std::string codex = home + "/.codex/generated_images/run-1/exec-1.png";
    write(staged, png);
    write(codex, png);
    shown(scope, staged);
    refused(scope, codex, "outside-project");
    refused(at_home, codex, "denied", home + "/.codex");

    fs::remove_all(top);
    if (failures) std::fprintf(stderr, "engine_reply_image_test: %d failures\n", failures);
    else std::printf("engine_reply_image_test: all passed\n");
    return failures ? 1 : 0;
}
