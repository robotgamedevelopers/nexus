// Unit tests of the decoder of a bus delivery (src/server/bus_frame.h): a body held in memory while it fits
// kBusInlineBytes and staged to an unlinked private file past that, memory never holding more than kBusStageBuffer of
// it, and no body refused for its size. The staging directory is made inside the test's working directory; no time,
// no sockets.
#include "server/bus_frame.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <string>
#include <string_view>
#include <unistd.h>

namespace fs = std::filesystem;
using nexus::server::BusFrame;
using nexus::server::BusMessage;
using nexus::server::kBusInlineBytes;
using nexus::server::kBusStageBuffer;

namespace {
int failures = 0;
#define CHECK(test) do { if (!(test)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #test); ++failures; } } while (false)

struct Staging {
    fs::path path;
    int fd = -1;
    explicit Staging(const char* name) : path(fs::current_path() / name) {
        fs::remove_all(path);
        fs::create_directory(path);
        fd = ::open(path.c_str(), O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    }
    ~Staging() {
        if (fd >= 0) ::close(fd);
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

const std::string kHead = "1730800000000-1\tsender\t-\tsubject\t";

std::string bodyOf(const BusMessage& message) {
    if (!message.bodyFile) return message.body;
    std::string out(static_cast<std::size_t>(message.bodyFile->size), '\0');
    std::size_t at = 0;
    while (at < out.size()) {
        const auto n = ::pread(message.bodyFile->fd, out.data() + at, out.size() - at, static_cast<off_t>(at));
        if (n <= 0) return "(short read)";
        at += static_cast<std::size_t>(n);
    }
    return out;
}

// The whole line fed in chunks of `chunk` bytes; memory checked after each.
BusFrame::Fed feedAll(BusFrame& frame, std::string_view line, std::size_t chunk) {
    for (std::size_t at = 0; at < line.size(); at += chunk) {
        const auto fed = frame.feed(line.substr(at, chunk));
        if (fed != BusFrame::Fed::Ok) return fed;
        CHECK(frame.heldBytes() <= (frame.spilled() ? kBusStageBuffer : kBusInlineBytes));
    }
    return BusFrame::Fed::Ok;
}

void inlineBody() {
    Staging staging("bus_frame_inline");
    BusFrame frame(staging.fd);
    const std::string body(kBusInlineBytes, 'x');
    CHECK(feedAll(frame, kHead + body + "\n", 1000) == BusFrame::Fed::Ok && frame.ended());
    CHECK(!frame.spilled() && !frame.message().bodyFile && frame.message().body == body);
    CHECK(frame.message().bodySize() == body.size());
}

void stagedBody() {
    Staging staging("bus_frame_staged");
    BusFrame frame(staging.fd);
    const std::string body(kBusInlineBytes + 1, 'y');
    CHECK(feedAll(frame, kHead + body + "\n", 997) == BusFrame::Fed::Ok && frame.ended());
    CHECK(frame.spilled() && frame.message().body.empty() && frame.message().bodyFile);
    CHECK(frame.message().bodySize() == body.size() && bodyOf(frame.message()) == body);
    CHECK(fs::is_empty(staging.path)); // reached only through its descriptor
}

// Escapes split across chunks (a chunk of one byte ends inside every escape), and buffers filled exactly.
void escapesAcrossChunks() {
    Staging staging("bus_frame_escapes");
    std::string body, wire;
    for (std::size_t i = 0; body.size() < 3 * kBusStageBuffer; ++i) {
        const char c = "ab\t\n\r\\cd"[i % 8];
        body += c;
        wire += c == '\t' ? "\\t" : c == '\n' ? "\\n" : c == '\r' ? "\\r" : c == '\\' ? "\\\\" : std::string(1, c);
    }
    for (const std::size_t chunk : {std::size_t{1}, std::size_t{7}, kBusStageBuffer, 3 * kBusStageBuffer + 100}) {
        BusFrame frame(staging.fd);
        CHECK(feedAll(frame, kHead + wire + "\n", chunk) == BusFrame::Fed::Ok && frame.ended());
        CHECK(bodyOf(frame.message()) == body);
        CHECK(frame.writtenBytes() == body.size() && frame.heldBytes() == 0);
    }
}

// Past the 32 MiB the bus refused until 2026-11-30: taken whole, memory never past one buffer.
void noSizeLimit() {
    Staging staging("bus_frame_large");
    BusFrame frame(staging.fd);
    const std::size_t size = 40 * 1024 * 1024 + 3;
    CHECK(frame.feed(kHead) == BusFrame::Fed::Ok);
    const std::string block(1024 * 1024, 'z');
    std::size_t sent = 0;
    while (sent < size) {
        const auto take = std::min(block.size(), size - sent);
        CHECK(frame.feed(std::string_view(block).substr(0, take)) == BusFrame::Fed::Ok);
        CHECK(frame.heldBytes() < kBusStageBuffer);
        sent += take;
    }
    CHECK(frame.feed("\n") == BusFrame::Fed::Ok && frame.ended());
    CHECK(frame.message().bodySize() == size && frame.message().body.empty());
    CHECK(fs::is_empty(staging.path));
}

// A cut delivery (reset) drops what was staged; the frame decodes the next whole.
void cutThenAgain() {
    Staging staging("bus_frame_cut");
    BusFrame frame(staging.fd);
    const std::string body(2 * kBusStageBuffer + 5, 'q');
    CHECK(frame.feed(kHead + body.substr(0, kBusStageBuffer + 9)) == BusFrame::Fed::Ok && frame.spilled());
    frame.reset(staging.fd);
    CHECK(!frame.spilled() && frame.bodyBytes() == 0 && frame.writtenBytes() == 0 && !frame.ended());
    CHECK(feedAll(frame, kHead + body + "\n", 4096) == BusFrame::Fed::Ok && bodyOf(frame.message()) == body);
    CHECK(fs::is_empty(staging.path));
}

// What is refused is an envelope that is not one, never a body's size.
void invalid() {
    Staging staging("bus_frame_invalid");
    const auto fed = [&](const std::string& line) {
        BusFrame frame(staging.fd);
        return frame.feed(line);
    };
    CHECK(fed("1-0\tsender\t-\tsubject\tbody\textra\n") == BusFrame::Fed::Invalid);  // a tab in the body
    CHECK(fed("1-0\tsender\t-\tsubject\tbo\rdy\n") == BusFrame::Fed::Invalid);       // an unescaped carriage return
    CHECK(fed("1-0\tsender\t-\tsubject\tbody\\x\n") == BusFrame::Fed::Invalid);      // an unknown escape
    CHECK(fed("x\tsender\t-\tsubject\tbody\n") == BusFrame::Fed::Invalid);           // not a stream id
    CHECK(fed("1-0\tsen\\tder\t-\tsubject\tbody\n") == BusFrame::Fed::Invalid);      // an escape in the sender
    CHECK(fed("1-0\tsender\t-\tsubject\tbody\nmore") == BusFrame::Fed::Invalid);     // bytes after the end
    CHECK(fed("1-0\tsender\t-\t" + std::string(1024 * 1024 + 1, 's') + "\tbody\n") == BusFrame::Fed::Invalid);
    CHECK(fed("1-0\tsender\t-\tsubject\tbody\n") == BusFrame::Fed::Ok);
}

// No staging directory: a long body cannot be staged, said as such (the delivery comes again), never as invalid.
void noStaging() {
    BusFrame frame(-1);
    CHECK(frame.feed(kHead + std::string(kBusInlineBytes, 'a')) == BusFrame::Fed::Ok);
    CHECK(frame.feed("a") == BusFrame::Fed::Storage && !frame.problem().empty());
}
} // namespace

int main(int argc, char** argv) {
    const std::string group = argc > 1 ? argv[1] : "";
    if (group.empty() || group == "inline") inlineBody();
    if (group.empty() || group == "staged") stagedBody();
    if (group.empty() || group == "escapes") escapesAcrossChunks();
    if (group.empty() || group == "large") noSizeLimit();
    if (group.empty() || group == "cut") cutThenAgain();
    if (group.empty() || group == "invalid") invalid();
    if (group.empty() || group == "nostaging") noStaging();
    return failures == 0 ? 0 : 1;
}
