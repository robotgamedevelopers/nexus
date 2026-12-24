#include "image_fit.h"

#include "png_scale.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <utility>

#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <filesystem>
#include <fstream>
#endif

namespace nexus::app::drivers {
namespace {

bool is_incoming_boundary(char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    return !(std::isalnum(u) || c == '_' || c == '.' || c == '/' || c == '-');
}

bool is_lower_hex24(std::string_view s) {
    if (s.size() != 24) return false;
    for (char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

std::string kind_name(const std::string& kind) {
    std::string name = kind.substr(kind.find('/') + 1);
    for (char& c : name) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return name;
}

// Each incoming folder the prompt names, and where each naming of it starts.
std::map<std::string, std::vector<std::size_t>> incoming_names(std::string_view source) {
    std::map<std::string, std::vector<std::size_t>> starts;
    for (std::size_t pos = 0; pos < source.size();) {
        const std::size_t hit = source.find("incoming/", pos);
        if (hit == std::string_view::npos) break;
        if ((hit == 0 || is_incoming_boundary(source[hit - 1])) && hit + 34 <= source.size() &&
            source[hit + 33] == '/' && is_lower_hex24(source.substr(hit + 9, 24))) {
            starts[std::string(source.substr(hit + 9, 24))].push_back(hit);
        }
        pos = hit + 9;
    }
    return starts;
}

} // namespace

bool image_kind_and_extent(const ImageBytes& d, std::string& mime, std::uint32_t& w, std::uint32_t& h,
                           bool& known_magic) {
    known_magic = false;
    w = 0;
    h = 0;
    if (d.size() >= 8 && std::memcmp(d.data(), "\x89PNG\r\n\x1a\n", 8) == 0) {
        known_magic = true;
        mime = "image/png";
        if (d.size() >= 24 && std::memcmp(d.data() + 12, "IHDR", 4) == 0) {
            w = (static_cast<std::uint32_t>(d[16]) << 24) | (static_cast<std::uint32_t>(d[17]) << 16) |
                (static_cast<std::uint32_t>(d[18]) << 8) | d[19];
            h = (static_cast<std::uint32_t>(d[20]) << 24) | (static_cast<std::uint32_t>(d[21]) << 16) |
                (static_cast<std::uint32_t>(d[22]) << 8) | d[23];
            return w > 0 && h > 0;
        }
        return false;
    }
    if (d.size() >= 6 && (std::memcmp(d.data(), "GIF87a", 6) == 0 || std::memcmp(d.data(), "GIF89a", 6) == 0)) {
        known_magic = true;
        mime = "image/gif";
        if (d.size() >= 10) {
            w = static_cast<std::uint32_t>(d[6]) | (static_cast<std::uint32_t>(d[7]) << 8);
            h = static_cast<std::uint32_t>(d[8]) | (static_cast<std::uint32_t>(d[9]) << 8);
            return w > 0 && h > 0;
        }
        return false;
    }
    if (d.size() >= 12 && std::memcmp(d.data(), "RIFF", 4) == 0 && std::memcmp(d.data() + 8, "WEBP", 4) == 0) {
        known_magic = true;
        mime = "image/webp";
        if (d.size() < 30) return false;
        if (std::memcmp(d.data() + 12, "VP8X", 4) == 0) {
            w = (static_cast<std::uint32_t>(d[24]) | (static_cast<std::uint32_t>(d[25]) << 8) |
                 (static_cast<std::uint32_t>(d[26]) << 16)) + 1u;
            h = (static_cast<std::uint32_t>(d[27]) | (static_cast<std::uint32_t>(d[28]) << 8) |
                 (static_cast<std::uint32_t>(d[29]) << 16)) + 1u;
            return w > 0 && h > 0;
        }
        if (std::memcmp(d.data() + 12, "VP8 ", 4) == 0) {
            w = (static_cast<std::uint32_t>(d[26]) | (static_cast<std::uint32_t>(d[27]) << 8)) & 0x3FFFu;
            h = (static_cast<std::uint32_t>(d[28]) | (static_cast<std::uint32_t>(d[29]) << 8)) & 0x3FFFu;
            return w > 0 && h > 0;
        }
        if (std::memcmp(d.data() + 12, "VP8L", 4) == 0 && d[20] == 0x2Fu) {
            const std::uint32_t bits = static_cast<std::uint32_t>(d[21]) | (static_cast<std::uint32_t>(d[22]) << 8) |
                                       (static_cast<std::uint32_t>(d[23]) << 16) | (static_cast<std::uint32_t>(d[24]) << 24);
            w = (bits & 0x3FFFu) + 1u;
            h = ((bits >> 14) & 0x3FFFu) + 1u;
            return w > 0 && h > 0;
        }
        return false;
    }
    if (d.size() >= 3 && d[0] == 0xFFu && d[1] == 0xD8u && d[2] == 0xFFu) {
        known_magic = true;
        mime = "image/jpeg";
        std::size_t at = 2;
        while (at + 4 <= d.size()) {
            if (d[at] != 0xFFu) return false;
            const std::uint8_t marker = d[at + 1];
            if (marker == 0xFFu) { ++at; continue; }
            if (marker == 0xD8u || marker == 0x01u || (marker >= 0xD0u && marker <= 0xD7u)) { at += 2; continue; }
            if (marker == 0xD9u || marker == 0xDAu) return false;
            const std::size_t seglen = (static_cast<std::size_t>(d[at + 2]) << 8) | d[at + 3];
            if (seglen < 2) return false;
            if (marker >= 0xC0u && marker <= 0xCFu && marker != 0xC4u && marker != 0xC8u && marker != 0xCCu) {
                if (at + 9 > d.size()) return false;
                h = (static_cast<std::uint32_t>(d[at + 5]) << 8) | d[at + 6];
                w = (static_cast<std::uint32_t>(d[at + 7]) << 8) | d[at + 8];
                return w > 0 && h > 0;
            }
            at += 2 + seglen;
        }
        return false;
    }
    return false;
}

bool names_incoming(std::string_view prompt) { return !incoming_names(prompt).empty(); }

namespace {

struct Named {
    std::size_t where = 0;  // where the prompt names it
    std::string folder;     // the 24 hex digits
    std::string file;
    std::string relative() const { return "incoming/" + folder + "/" + file; }
};

// The place in `source` that names this file whole, if one does.
bool named_at(std::string_view source, const std::vector<std::size_t>& starts, const std::string& relative, std::size_t& where) {
    for (const std::size_t at : starts) {
        if (source.substr(at, relative.size()) == relative) {
            where = at;
            return true;
        }
    }
    return false;
}

#if !defined(_WIN32)
// Opened through no link below the working directory, one folder at a time and never inherited by a child: a prompt can
// name any number of folders, and this runs beside the loop's own spawns.
int open_folder(const std::string& root, const std::string& folder) {
    int fd = ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    for (const char* part : {"incoming", folder.c_str()}) {
        if (fd < 0) break;
        const int next = ::openat(fd, part, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        ::close(fd);
        fd = next;
    }
    return fd;
}

// Each file in `folder`, until `seen` says no more.
void list_folder(const std::string& root, const std::string& folder, const std::function<bool(const std::string&)>& seen) {
    const int fd = open_folder(root, folder);
    if (fd < 0) return;
    DIR* dir = ::fdopendir(fd);
    if (!dir) {
        ::close(fd);
        return;
    }
    while (const struct dirent* entry = ::readdir(dir)) {
        if (entry->d_name[0] != '.' && !seen(entry->d_name)) break;
    }
    ::closedir(dir);
}

// A regular file of one name, its first `cap` bytes; false when it is not one or cannot be read whole.
bool read_named(const std::string& root, const Named& file, std::size_t cap, ImageBytes& bytes, std::uint64_t& size) {
    const int folder = open_folder(root, file.folder);
    if (folder < 0) return false;
    const int fd = ::openat(folder, file.file.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    ::close(folder);
    if (fd < 0) return false;
    struct stat st{};
    bool whole = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1;
    size = whole ? static_cast<std::uint64_t>(st.st_size) : 0;
    bytes.clear();
    std::uint8_t piece[16384];
    while (whole && bytes.size() < cap) {
        const ssize_t n = ::read(fd, piece, std::min<std::size_t>(sizeof(piece), cap - bytes.size()));
        if (n < 0 && errno == EINTR) continue;
        whole = n >= 0;
        if (n <= 0) break;
        bytes.insert(bytes.end(), piece, piece + n);
    }
    ::close(fd);
    return whole;
}
#else
namespace fs = std::filesystem;

void list_folder(const std::string& root, const std::string& folder, const std::function<bool(const std::string&)>& seen) {
    std::error_code ec;
    const fs::path incoming = fs::path(root) / "incoming";
    const fs::path place = incoming / folder;
    if (fs::is_symlink(incoming, ec) || ec || fs::is_symlink(place, ec) || ec || !fs::is_directory(place, ec) || ec) return;
    for (fs::directory_iterator it(place, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (!name.empty() && name[0] != '.' && !seen(name)) return;
    }
}

bool read_named(const std::string& root, const Named& file, std::size_t cap, ImageBytes& bytes, std::uint64_t& size) {
    std::error_code ec;
    const fs::path path = fs::path(root) / "incoming" / file.folder / file.file;
    if (fs::is_symlink(path, ec) || ec || !fs::is_regular_file(path, ec) || ec) return false;
    size = fs::file_size(path, ec);
    if (ec) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return false;
    bytes.clear();
    char piece[16384];
    while (bytes.size() < cap && in.good()) {
        in.read(piece, static_cast<std::streamsize>(std::min<std::size_t>(sizeof(piece), cap - bytes.size())));
        const std::streamsize n = in.gcount();
        if (n <= 0) break;
        bytes.insert(bytes.end(), reinterpret_cast<const std::uint8_t*>(piece), reinterpret_cast<const std::uint8_t*>(piece) + n);
    }
    return !in.bad();
}
#endif

constexpr const char* kNoTime = "there was no time to read the rest of the files pasted with this prompt";

} // namespace

PromptImages read_prompt_images(std::string_view source, std::string_view cwd, const StopFn& stop) {
    PromptImages out;
    if (cwd.empty()) return out;
    const auto starts = incoming_names(source);
    const std::string root(cwd);
    const auto time_is_up = [&stop] { return stop && stop(); };
    bool ended = false;
    std::vector<Named> named;
    for (const auto& [folder, places] : starts) {
        if (ended || (ended = time_is_up())) break;
        list_folder(root, folder, [&, &folder = folder, &places = places](const std::string& name) {
            if ((ended = time_is_up())) return false;
            Named file{0, folder, name};
            if (named_at(source, places, file.relative(), file.where)) named.push_back(std::move(file));
            return true;
        });
    }
    std::sort(named.begin(), named.end(), [](const Named& a, const Named& b) {
        return a.where != b.where ? a.where < b.where : a.relative() < b.relative();
    });
    ImageBytes bytes;
    for (const Named& file : named) {
        if (ended || (ended = time_is_up())) break;
        // Past the count a prompt gives, enough to know a picture by. Its bytes are read again when its turn comes
        // (fit_prompt_images): all of them are never held at once.
        const std::size_t cap = out.images.size() < kImageCount ? kPasteBytes + 1u : 64u;
        std::uint64_t size = 0;
        if (!read_named(root, file, cap, bytes, size)) continue;
        PromptImage image;
        image.relative = file.relative();
        bool known = false;
        const bool sized = image_kind_and_extent(bytes, image.kind, image.width, image.height, known);
        if (!known) continue;  // a pasted text, or a file of another kind: only its path is given
        if (bytes.size() > kPasteBytes) {
            out.refused.push_back(image.relative + " is " + std::to_string(size) + " bytes, past the " +
                                  std::to_string(kPasteBytes) + " a pasted file may be");
        } else if (out.images.size() >= kImageCount) {
            out.refused.push_back(image.relative + " is past the " + std::to_string(kImageCount) + " images one prompt gives");
        } else if (!sized) {
            out.refused.push_back(image.relative + " is a damaged " + kind_name(image.kind) + ": no size could be read");
        } else {
            out.images.push_back(std::move(image));
        }
    }
    if (ended) out.refused.push_back(kNoTime);
    return out;
}

ImageLoader image_loader(std::string cwd) {
    return [cwd = std::move(cwd)](PromptImage& image) {
        constexpr std::size_t folder = sizeof("incoming/") - 1;
        const Named file{0, image.relative.substr(folder, 24), image.relative.substr(folder + 25)};
        std::uint64_t size = 0;
        bool known = false;
        // Read anew, so looked at anew: the AI may have changed it meanwhile.
        return read_named(cwd, file, kPasteBytes + 1u, image.bytes, size) && image.bytes.size() <= kPasteBytes &&
               image_kind_and_extent(image.bytes, image.kind, image.width, image.height, known);
    };
}

ImageScaler png_scaler(StopFn stop) {
    return [stop = std::move(stop)](const ImageBytes& bytes, const std::string& kind, std::uint32_t side,
                                    const std::string& to) {
        Rgba small;
        if (kind != "image/png" || to != "image/png" ||
            !decode_png_scaled(bytes.data(), bytes.size(), side, small, stop).is_ok()) {
            return ImageBytes{};
        }
        return encode_png(small, stop);
    };
}

std::variant<PromptImage, std::string> fit_image(const PromptImage& image, std::size_t budget, const ImageScaler& scaler,
                                                 const StopFn& stop) {
    const std::uint32_t longer = std::max(image.width, image.height);
    if (longer <= kImageFitSide && image.bytes.size() <= budget) return image;
    if (static_cast<std::uint64_t>(image.width) * image.height > kScalePixels) {
        return "it is " + std::to_string(image.width) + " x " + std::to_string(image.height) + " pixels, past the " +
               std::to_string(kScalePixels) + " pixels nexus scales";
    }
    const std::string unread = "no image tool on this machine could read this " + kind_name(image.kind);
    if (!scaler) return unread;
    std::uint32_t side = std::min(kImageFitSide, longer);
    std::string to = image.kind == "image/jpeg" ? "image/jpeg" : "image/png";
    bool jpeg_tried = false;
    for (int attempt = 0; attempt < 12; ++attempt) {
        if (stop && stop()) return std::string("there was no time to make it smaller");
        PromptImage out;
        out.relative = image.relative;
        out.bytes = scaler(image.bytes, image.kind, side, to);
        bool known = false;
        const bool ok = image_kind_and_extent(out.bytes, out.kind, out.width, out.height, known) && out.kind == to &&
                        std::max(out.width, out.height) <= side;
        if (to == "image/jpeg" && image.kind != "image/jpeg" && !ok) {
            // No JPEG from this machine (the PNG scaler writes PNG alone): a smaller PNG instead.
            to = "image/png";
            jpeg_tried = true;
            side = std::max(1u, static_cast<std::uint32_t>(side * 0.7));
            continue;
        }
        if (!ok) return unread;
        if (out.bytes.size() <= budget) return out;
        if (to == "image/png" && !jpeg_tried) {
            to = "image/jpeg";
            jpeg_tried = true;
            continue;
        }
        const double k = std::sqrt(static_cast<double>(budget) / static_cast<double>(out.bytes.size())) * 0.95;
        side = static_cast<std::uint32_t>(side * std::min(0.9, k));
        if (side < 16) break;
    }
    return "it could not be made as small as " + std::to_string(budget) + " bytes";
}

PromptImages fit_prompt_images(PromptImages read, const ImageLoader& load, const ImageScaler& scaler, const StopFn& stop) {
    PromptImages out;
    out.refused = std::move(read.refused);
    const std::size_t budget = std::min(kImageBytes, kPromptImageBytes / std::max<std::size_t>(1, read.images.size()));
    for (PromptImage& turn : read.images) {
        PromptImage image = std::move(turn);  // its bytes go when its turn ends, given or refused
        if (stop && stop()) {
            out.refused.push_back(image.relative + " could not be given as an image: there was no time to read it");
            continue;
        }
        if (!load(image)) {
            out.refused.push_back(image.relative + " could not be given as an image: it could not be read again");
            continue;
        }
        auto fit = fit_image(image, budget, scaler, stop);
        if (const auto* why = std::get_if<std::string>(&fit)) {
            out.refused.push_back(image.relative + " could not be given as an image: " + *why);
            continue;
        }
        PromptImage& given = std::get<PromptImage>(fit);
        if (given.bytes.size() != image.bytes.size() || given.width != image.width || given.kind != image.kind) {
            out.scaled.push_back(image.relative + " is " + std::to_string(image.width) + " x " +
                                 std::to_string(image.height) + " pixels and " + std::to_string(image.bytes.size()) +
                                 " bytes; it was attached scaled to " + std::to_string(given.width) + " x " +
                                 std::to_string(given.height) + " (" + kind_name(given.kind) + ", " +
                                 std::to_string(given.bytes.size()) + " bytes), and the file is the original");
        }
        out.images.push_back(std::move(given));
    }
    return out;
}

std::string prompt_with_image_notes(std::string_view prompt, const PromptImages& images, std::string_view open_it) {
    std::string out(prompt);
    if (!images.scaled.empty() || !images.refused.empty()) out += "\n";
    for (const auto& said : images.scaled) out += "\n(nexus: " + said + ".)";
    for (const auto& why : images.refused) {
        out += "\n(nexus: " + why + "; it was not attached as an image. " + std::string(open_it) + ")";
    }
    return out;
}

} // namespace nexus::app::drivers
