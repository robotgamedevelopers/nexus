#include "window/place.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>

namespace nexus::core::window {
namespace {

constexpr char kHeader[] = "nexus window 1\n";

double limit_of(double given, double work) { return given > 0 ? given : work; }

std::uint32_t whole(double value) {
    if (!(value > 0)) return 0;
    const auto rounded = std::llround(value);
    if (rounded <= 0 || rounded > static_cast<long long>(UINT32_MAX)) return 0;
    return static_cast<std::uint32_t>(rounded);
}

PlaceRect content_limit(const PlaceScreen& screen) {
    PlaceRect box = screen.work;
    const double max_w = limit_of(screen.max_w, screen.work.w);
    const double max_h = limit_of(screen.max_h, screen.work.h);
    box.w = max_w;
    box.h = max_h;
    return box;
}

void clamp_size(double& width, double& height, const PlaceScreen& screen) {
    const PlaceRect box = content_limit(screen);
    if (box.w > 0) width = std::min(width, box.w);
    if (box.h > 0) height = std::min(height, box.h);
    if (!(width > 0)) width = box.w > 0 ? box.w : 1;
    if (!(height > 0)) height = box.h > 0 ? box.h : 1;
}

// Content bottom-left after appKitPlaceOnScreen.
void place_on(const PlaceScreen& screen, double x, double y, double width, double height, double& origin_x,
              double& origin_y) {
    const PlaceRect& frame = screen.frame;
    const PlaceRect& work = screen.work;
    double left = frame.x + x;
    double top = frame.y + frame.h - y;
    left = std::max(std::min(left, work.x + work.w - width), work.x);
    top = std::min(std::max(top, work.y + height), work.y + work.h);
    origin_x = left;
    origin_y = top - height;
}

PlaceFrame shown_on(const PlaceScreen& screen, double origin_x, double origin_y, double width, double height) {
    PlaceFrame out;
    out.display = screen.id;
    out.x = origin_x - screen.frame.x;
    out.y = (screen.frame.y + screen.frame.h) - (origin_y + height);
    out.width = whole(width);
    out.height = whole(height);
    return out;
}

void center_on(const PlaceScreen& screen, double width, double height, double& origin_x, double& origin_y) {
    const PlaceRect& frame = screen.frame;
    const PlaceRect& work = screen.work;
    const double x = (work.w - width) / 2 + work.x - frame.x;
    const double y = (frame.y + frame.h) - (work.y + work.h) + (work.h - height) / 2;
    place_on(screen, x, y, width, height, origin_x, origin_y);
}

bool fits(const PlaceScreen& screen, double x, double y, double width, double height) {
    const PlaceRect& frame = screen.frame;
    const PlaceRect& work = screen.work;
    const double left = work.x - frame.x;
    const double top = (frame.y + frame.h) - (work.y + work.h);
    const double right = left + work.w;
    const double bottom = top + work.h;
    return x >= left && y >= top && x + width <= right && y + height <= bottom;
}

std::string_view next_line(std::string_view& text) {
    if (text.empty()) return {};
    const auto cut = text.find('\n');
    const auto line = text.substr(0, cut == std::string_view::npos ? text.size() : cut);
    text.remove_prefix(line.size() + (cut == std::string_view::npos ? 0 : 1));
    if (!line.empty() && line.back() == '\r') return line.substr(0, line.size() - 1);
    return line;
}

}  // namespace

PlaceChoice place_window(const PlaceFrame* saved, double open_w, double open_h, const PlaceScreen* screens,
                          std::size_t count) {
    PlaceChoice choice;
    if (screens == nullptr || count == 0) return choice;
    const bool have = saved != nullptr && saved->width != 0 && saved->height != 0;
    const PlaceScreen* screen = &screens[0];
    double width = open_w;
    double height = open_h;
    double x = 0, y = 0;
    bool center = !have;
    if (have) {
        width = saved->width;
        height = saved->height;
        x = saved->x;
        y = saved->y;
        for (std::size_t i = 0; i < count; ++i) {
            if (screens[i].id == saved->display) screen = &screens[i];
        }
        if (screen == &screens[0] && screens[0].id != saved->display) {
            clamp_size(width, height, *screen);
            center = !fits(*screen, saved->x, saved->y, width, height);
        }
    }
    clamp_size(width, height, *screen);
    if (center) center_on(*screen, width, height, choice.origin_x, choice.origin_y);
    else place_on(*screen, x, y, width, height, choice.origin_x, choice.origin_y);
    choice.shown = shown_on(*screen, choice.origin_x, choice.origin_y, width, height);
    choice.have = choice.shown.width != 0 && choice.shown.height != 0;
    return choice;
}

std::string encode_window_place(const PlaceFrame& frame) {
    char line[160];
    std::snprintf(line, sizeof line, "window %llu %.1f %.1f %u %u\n",
                  static_cast<unsigned long long>(frame.display), frame.x, frame.y, frame.width, frame.height);
    return std::string(kHeader) + line;
}

std::optional<PlaceFrame> decode_window_place(std::string_view text) {
    if (text.empty()) return std::nullopt;
    PlaceFrame frame;
    bool saw = false;
    const std::string_view header(kHeader);
    if (text.size() >= header.size() && text.substr(0, header.size()) == header) text.remove_prefix(header.size());
    while (!text.empty()) {
        const auto line = next_line(text);
        if (line.empty()) continue;
        if (line.rfind("window ", 0) != 0) return std::nullopt;
        const auto body = line.substr(7);
        const std::string copy(body);
        unsigned long long display = 0;
        double x = 0, y = 0;
        unsigned width = 0, height = 0;
        char extra = 0;
        if (std::sscanf(copy.c_str(), "%llu %lf %lf %u %u %c", &display, &x, &y, &width, &height, &extra) != 5)
            return std::nullopt;
        if (display > UINT32_MAX || width == 0 || height == 0) return std::nullopt;
        frame.display = static_cast<std::uint32_t>(display);
        frame.x = x;
        frame.y = y;
        frame.width = width;
        frame.height = height;
        saw = true;
        break;
    }
    if (!saw) return std::nullopt;
    return frame;
}

bool write_window_place(const std::string& path, const PlaceFrame& frame) {
    if (path.empty() || frame.width == 0 || frame.height == 0) return false;
    const auto temp = path + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        const auto text = encode_window_place(frame);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!out) return false;
    }
    if (std::rename(temp.c_str(), path.c_str()) != 0) {
        std::remove(temp.c_str());
        return false;
    }
    return true;
}

std::optional<PlaceFrame> read_window_place(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return decode_window_place(text);
}

}  // namespace nexus::core::window
