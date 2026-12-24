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

PromptImages read_prompt_images(std::string_view source, std::string_view cwd, const StopFn& stop) {
    PromptImages out;
    if (cwd.empty()) return out;
    const auto starts = incoming_names(source);
    if (starts.empty()) return out;

    struct Candidate {
        std::size_t where = 0;
        std::string relative;
        std::string hex_name;
        std::string file_name;
    };
    const auto accept_image_bytes = [&](const std::string& relative, ImageBytes buf, std::uint64_t reported_size) {
        PromptImage image;
        bool known = false;
        const bool sized = image_kind_and_extent(buf, image.kind, image.width, image.height, known);
        if (!known) return;  // a pasted text, or a file of another kind: only its path is given
        if (buf.size() > kPasteBytes) {
            out.refused.push_back(relative + " is " + std::to_string(reported_size) + " bytes, past the " +
                                  std::to_string(kPasteBytes) + " a pasted file may be");
        } else if (out.images.size() >= kImageCount) {
            out.refused.push_back(relative + " is past the " + std::to_string(kImageCount) + " images one prompt gives");
        } else if (!sized) {
            out.refused.push_back(relative + " is a damaged " + kind_name(image.kind) + ": no size could be read");
        } else {
            image.relative = relative;
            image.bytes = std::move(buf);
            out.images.push_back(std::move(image));
        }
    };
#if !defined(_WIN32)
    // Opened through no link below the working directory, one folder at a time and never inherited by a child: a prompt
    // can name any number of folders, and this runs beside the loop's own spawns.
    const std::string root(cwd);
    const auto open_folder = [&root](const std::string& hex_name) {
        int fd = ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        for (const char* part : {"incoming", hex_name.c_str()}) {
            if (fd < 0) break;
            const int next = ::openat(fd, part, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            ::close(fd);
            fd = next;
        }
        return fd;
    };
    std::vector<Candidate> named;
    for (const auto& [hex_name, positions] : starts) {
        if (stop && stop()) return out;
        const int fd = open_folder(hex_name);
        if (fd < 0) continue;
        DIR* dp = ::fdopendir(fd);
        if (!dp) {
            ::close(fd);
            continue;
        }
        while (const struct dirent* de = ::readdir(dp)) {
            if (de->d_name[0] == '.') continue;
            const std::string rel = "incoming/" + hex_name + "/" + de->d_name;
            for (const std::size_t at : positions) {
                if (source.substr(at, rel.size()) == rel) {
                    named.push_back(Candidate{at, rel, hex_name, de->d_name});
                    break;
                }
            }
        }
        ::closedir(dp);
    }
    std::sort(named.begin(), named.end(), [](const Candidate& a, const Candidate& b) {
        return a.where != b.where ? a.where < b.where : a.relative < b.relative;
    });
    for (const auto& c : named) {
        if (stop && stop()) return out;
        const int folder = open_folder(c.hex_name);
        if (folder < 0) continue;
        const int ffd = ::openat(folder, c.file_name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        ::close(folder);
        if (ffd < 0) continue;
        struct stat st{};
        if (::fstat(ffd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1) {
            ::close(ffd);
            continue;
        }
        ImageBytes buf;
        // Past the count a prompt gives, enough to know a picture by.
        const std::size_t cap = out.images.size() < kImageCount ? kPasteBytes + 1u : 64u;
        std::uint8_t tmp[16384];
        bool whole = true;
        while (buf.size() < cap) {
            const ssize_t nr = ::read(ffd, tmp, std::min<std::size_t>(sizeof(tmp), cap - buf.size()));
            if (nr < 0 && errno == EINTR) continue;
            whole = nr >= 0;
            if (nr <= 0) break;
            buf.insert(buf.end(), tmp, tmp + nr);
        }
        ::close(ffd);
        if (whole) accept_image_bytes(c.relative, std::move(buf), static_cast<std::uint64_t>(st.st_size));
    }
#else
    namespace fs = std::filesystem;
    std::vector<Candidate> named;
    std::error_code ec;
    const fs::path inc_p = fs::path(std::string(cwd)) / "incoming";
    if (!fs::is_symlink(inc_p, ec) && !ec && fs::is_directory(inc_p, ec) && !ec) {
        for (const auto& [hex_name, positions] : starts) {
            const fs::path hex_p = inc_p / hex_name;
            if (fs::is_symlink(hex_p, ec) || ec || !fs::is_directory(hex_p, ec) || ec) continue;
            std::vector<std::string> names;
            for (const auto& entry : fs::directory_iterator(hex_p, ec)) {
                if (ec) break;
                const std::string nm = entry.path().filename().string();
                if (!nm.empty() && nm[0] != '.') names.push_back(nm);
            }
            std::sort(names.begin(), names.end());
            for (const auto& nm : names) {
                const std::string rel = "incoming/" + hex_name + "/" + nm;
                for (std::size_t st_pos : positions) {
                    if (source.substr(st_pos).rfind(rel, 0) == 0) {
                        named.push_back(Candidate{st_pos, rel, hex_name, nm});
                        break;
                    }
                }
            }
        }
    }
    std::sort(named.begin(), named.end(), [](const Candidate& a, const Candidate& b) {
        return a.where != b.where ? a.where < b.where : a.relative < b.relative;
    });
    for (const auto& c : named) {
        const fs::path fp = inc_p / c.hex_name / c.file_name;
        if (fs::is_symlink(fp, ec) || ec || !fs::is_regular_file(fp, ec) || ec) continue;
        const std::uintmax_t fsz = fs::file_size(fp, ec);
        if (ec) continue;
        std::ifstream in(fp, std::ios::binary);
        if (!in.is_open()) continue;
        std::vector<std::uint8_t> buf;
        const std::size_t cap = kPasteBytes + 1u;
        char tmp[16384];
        while (buf.size() < cap && in.good()) {
            const std::size_t want = std::min<std::size_t>(sizeof(tmp), cap - buf.size());
            in.read(tmp, static_cast<std::streamsize>(want));
            const std::streamsize got = in.gcount();
            if (got <= 0) break;
            buf.insert(buf.end(), reinterpret_cast<const std::uint8_t*>(tmp),
                       reinterpret_cast<const std::uint8_t*>(tmp) + got);
        }
        accept_image_bytes(c.relative, std::move(buf), static_cast<std::uint64_t>(fsz));
    }
#endif
    return out;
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

PromptImages fit_prompt_images(PromptImages read, const ImageScaler& scaler, const StopFn& stop) {
    PromptImages out;
    out.refused = std::move(read.refused);
    const std::size_t budget = std::min(kImageBytes, kPromptImageBytes / std::max<std::size_t>(1, read.images.size()));
    for (PromptImage& image : read.images) {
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
        image.bytes = ImageBytes{};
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
