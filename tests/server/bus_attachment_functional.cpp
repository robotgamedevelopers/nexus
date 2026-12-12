// Exercise the real server-side incoming tree, including retry after staging and symlinked workspaces.
#include "server/bus_attachment.h"
#include "server/bus_listener.h"
#include "server/sha256.h"
#include "store/codec.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using namespace nexus::server;

namespace {
int failures = 0;
#define CHECK(test) do { if (!(test)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #test); ++failures; } } while (false)

std::string readFile(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void filtered(const fs::path& server) {
    fs::create_directory(server);
    const std::string address = "127.0.0.1:6379", recipient = "ai", stream = "bus:ai";
    const fs::path archive = server / "bus-filtered";
    BusMessage msg{"999-1", "writer", "990-0", "a subject\nwith a second line", "short"};
    const auto pathFor = [&](const std::string& endpoint, const std::string& inbox, const std::string& lane = "bus:ai") {
        return archive / sha256Hex(endpoint + '\0' + inbox + '\0' + lane + '\0' + msg.id) / "envelope.bin";
    };
    const auto retain = [&](const std::string& endpoint, const std::string& inbox, std::string& why,
                            const std::string& lane = "bus:ai") {
        // Each call opens a fresh server-state handle to cover process restart before the ACK.
        const int fd = ::open(server.c_str(), O_DIRECTORY | O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        const bool ok = retainFilteredBus(fd, endpoint, inbox, lane, msg, why);
        ::close(fd);
        return ok;
    };
    const auto checkEnvelope = [&](const fs::path& name, const std::string& endpoint, const std::string& inbox) {
        const auto bytes = readFile(name);
        CHECK(bytes.starts_with("NBUS\1"));
        if (bytes.size() < 5) return;
        nexus::store::Reader reader({reinterpret_cast<const std::uint8_t*>(bytes.data() + 5), bytes.size() - 5});
        CHECK(reader.str() == endpoint && reader.str() == inbox && reader.str() == msg.id && reader.str() == msg.from);
        CHECK(reader.str() == msg.replyTo && reader.str() == msg.subject && reader.str() == msg.body);
        CHECK(reader.ok() && reader.done());
        struct stat st{};
        CHECK(::stat(archive.c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);
        CHECK(::stat(name.parent_path().c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);
        CHECK(::stat(name.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    };
    std::string why;
    fs::create_directory(archive);
    fs::permissions(archive, fs::perms::owner_all | fs::perms::group_read);
    CHECK(!retain(address, recipient, why) && !why.empty() && fs::is_empty(archive));
    fs::permissions(archive, fs::perms::owner_all);
    CHECK(retain(address, recipient, why));
    const auto first = pathFor(address, recipient);
    checkEnvelope(first, address, recipient);
    struct stat before{}, after{};
    CHECK(::stat(first.c_str(), &before) == 0);
    CHECK(retain(address, recipient, why));
    CHECK(::stat(first.c_str(), &after) == 0 && before.st_ino == after.st_ino);
    CHECK(std::distance(fs::directory_iterator(archive), fs::directory_iterator()) == 1);
    msg.body = std::string(8192, 'z') + std::string("\0\n\t", 3);
    CHECK(!retain(address, recipient, why) && !why.empty()); // an immutable receipt cannot replace earlier mail
    const std::string other = "127.0.0.1:6380";
    CHECK(retain(other, recipient, why));
    checkEnvelope(pathFor(other, recipient), other, recipient);
    CHECK(retain(address, "other", why));
    checkEnvelope(pathFor(address, "other"), address, "other");
    // The same id on another stream to the same inbox is another message: retained beside the first, never over it
    // (sync::BusLane).
    const std::string lane = "nb:from:cy:to:ai";
    const int dirFd = ::open(server.c_str(), O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    CHECK(dirFd >= 0 && !filteredBusRetained(dirFd, address, recipient, lane, msg.id));
    CHECK(retain(address, recipient, why, lane));
    checkEnvelope(pathFor(address, recipient, lane), address, recipient);
    CHECK(filteredBusRetained(dirFd, address, recipient, lane, msg.id) &&
          filteredBusRetained(dirFd, address, recipient, stream, msg.id));
    // An envelope retained before 2026-12-12, under (address, recipient, id): still found on the inbox's own stream,
    // bare or prefixed, so its replay stays filtered; on no other stream.
    const auto legacy = archive / sha256Hex(address + '\0' + "old" + '\0' + msg.id);
    fs::create_directory(legacy);
    std::ofstream(legacy / "envelope.bin") << "NBUS\1";
    CHECK(filteredBusRetained(dirFd, address, "old", "bus:old", msg.id));
    CHECK(filteredBusRetained(dirFd, address, "old", "bus:nexus/old", msg.id));
    CHECK(!filteredBusRetained(dirFd, address, "old", lane, msg.id));
    CHECK(!filteredBusRetained(dirFd, "127.0.0.1:6380", "old", "bus:old", msg.id));
    if (dirFd >= 0) ::close(dirFd);
    fs::permissions(first, fs::perms::owner_read | fs::perms::owner_write | fs::perms::others_read);
    msg.body = "short";
    CHECK(!retain(address, recipient, why) && !why.empty());
}

// One name for each Redis, however it is dialled (canonicalBusAddress), and a lane per (Redis, stream) (busLane). Pure:
// this machine's own addresses are the test's, never read from the interfaces.
void lanes() {
    const std::vector<std::string> self{"100.76.29.55", "fd7a:115c:a1e0::1"};
    // The Studio's bus Redis, dialled as loopback by some hooks and by its tailnet address by others: one name.
    CHECK(canonicalBusAddress("127.0.0.1:6379", self) == "127.0.0.1:6379");
    CHECK(canonicalBusAddress("100.76.29.55:6379", self) == "127.0.0.1:6379");
    for (const char* dialled : {"localhost:6379", "LOCALHOST:6379", "127.0.0.2:6379", "[::1]:6379", "::1",
                                "redis://127.0.0.1:6379", "redis://bus@100.76.29.55:6379", "127.0.0.1:06379",
                                "127.0.0.1", "[fd7a:115c:a1e0::1]:6379"})
        CHECK(canonicalBusAddress(dialled, self) == "127.0.0.1:6379");
    // Another port is another server; another machine's address keeps its name.
    CHECK(canonicalBusAddress("127.0.0.1:6380", self) == "127.0.0.1:6380");
    CHECK(canonicalBusAddress("100.76.29.55:6379") == "100.76.29.55:6379");
    CHECK(canonicalBusAddress("100.64.0.9:6379", self) == "100.64.0.9:6379");
    CHECK(canonicalBusAddress("127.0.0.1.example:6379", self) == "127.0.0.1.example:6379");
    // A lane: 32 hex digits of SHA-256(address NUL stream); legacy only on the inbox's own stream, bare or prefixed.
    CHECK(busInboxStream("ada", false) == "bus:ada" && busInboxStream("ada", true) == "bus:nexus/ada");
    const auto own = busLane("127.0.0.1:6379", "ada", "bus:ada");
    CHECK(own.token == sha256Hex(std::string("127.0.0.1:6379") + '\0' + "bus:ada").substr(0, 32) && own.legacy);
    CHECK(busLane("127.0.0.1:6379", "ada", "bus:nexus/ada").legacy);
    const auto lane = busLane("127.0.0.1:6379", "ada", "nb:from:bo:to:ada");
    CHECK(!lane.legacy && lane.token.size() == 32 && lane.token != own.token);
    CHECK(!busLane("127.0.0.1:6379", "ada", "bus:bo").legacy);
    CHECK(busLane("127.0.0.1:6380", "ada", "bus:ada").token != own.token);
    CHECK(busLane(canonicalBusAddress("100.76.29.55:6379", self), "ada", "bus:ada").token == own.token);
}

void run(const fs::path& workspace) {
    BusBody out;
    std::string why;
    // Count bytes at the exact boundary, including multibyte UTF-8 and trailing newlines.
    std::string text(4093, 'a');
    text += "中";
    const std::string redis = "127.0.0.1:6379";
    CHECK(prepareBusBody({}, redis, "ai", "bus:ai", "124-0", text, out, why));
    CHECK(out.displayBody == text && out.promptBody == text);
    CHECK(!fs::exists(workspace / "incoming"));
    text += '\n';
    const auto deliver = [&](const fs::path& dir, const std::string& who, const std::string& id) {
        return prepareBusBody(dir.string(), redis, who, "bus:" + who, id, text, out, why);
    };
    CHECK(deliver(workspace, "ai", "124-0"));
    if (out.promptBody.empty()) return;
    const auto first = out.promptBody;
    CHECK(out.displayBody == "[message.txt (4097 bytes)]");
    CHECK(first.starts_with("incoming/") && fs::path(first).filename() == "message.txt");
    CHECK(readFile(workspace / first) == text);
    struct stat st{};
    CHECK(::stat((workspace / first).c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(deliver(workspace, "ai", "124-0") && out.promptBody == first);
    CHECK(deliver(workspace, "other", "124-0") && out.promptBody != first);
    CHECK(deliver(workspace, "ai", "124-1") && out.promptBody != first);
    // A retry reconciles a partial left behind by an interrupted write and never consumes modified bytes.
    const auto partial = (workspace / first).parent_path() / ".message.partial";
    fs::remove(workspace / first);
    std::ofstream(partial) << "partial";
    CHECK(deliver(workspace, "ai", "124-0") && out.promptBody == first);
    CHECK(!fs::exists(partial) && readFile(workspace / first) == text);
    std::ofstream(workspace / first) << "a file modified by its owner";
    CHECK(!deliver(workspace, "ai", "124-0") && !why.empty() && out.promptBody.empty());
    CHECK(readFile(workspace / first) == "a file modified by its owner");
    const auto outside = workspace.parent_path() / "outside";
    fs::create_directory(outside);
    const auto targets = workspace.parent_path() / "link-workspace";
    fs::create_directory_symlink(outside, targets);
    CHECK(!deliver(targets, "ai", "123-0") && !why.empty());
    CHECK(!deliver(workspace / ".." / "outside", "ai", "123-0"));
    const auto other = workspace.parent_path() / "other";
    fs::create_directory(other);
    fs::create_directory_symlink(outside, other / "incoming");
    CHECK(!deliver(other, "ai", "123-0"));
    fs::remove(workspace / first);
    fs::create_symlink(outside / "absent.txt", workspace / first);
    CHECK(!deliver(workspace, "ai", "124-0"));
    CHECK(fs::is_empty(outside));
    // No message is refused for its size (owner, 2026-11-30): a body past the 32 MiB the bus once refused is a file.
    const std::size_t big = 32 * 1024 * 1024 + 1;
    CHECK(prepareBusBody(workspace.string(), redis, "ai", "bus:ai", "124-2", std::string(big, 'a'), out, why));
    CHECK(!out.promptBody.empty() && fs::file_size(workspace / out.promptBody) == big);

    // Two streams to one inbox mint the same id (two senders' lanes): each body is staged in a folder of its own, and
    // a replay of each after a restart (prepared again from nothing in memory) is given its own body, never the
    // other's. Plant: key the folder by (recipient, id) and the second is refused as "differs", or shown the first's.
    const std::string fromBo(5000, 'b'), fromCy(5000, 'c');
    BusBody bo, cy;
    CHECK(prepareBusBody(workspace.string(), redis, "ai", "nb:from:bo:to:ai", "130-0", fromBo, bo, why));
    CHECK(prepareBusBody(workspace.string(), redis, "ai", "nb:from:cy:to:ai", "130-0", fromCy, cy, why));
    CHECK(!bo.promptBody.empty() && !cy.promptBody.empty() && bo.promptBody != cy.promptBody);
    CHECK(readFile(workspace / bo.promptBody) == fromBo && readFile(workspace / cy.promptBody) == fromCy);
    BusBody again;
    CHECK(prepareBusBody(workspace.string(), redis, "ai", "nb:from:cy:to:ai", "130-0", fromCy, again, why) &&
          again.promptBody == cy.promptBody);
    CHECK(prepareBusBody(workspace.string(), redis, "ai", "nb:from:bo:to:ai", "130-0", fromBo, again, why) &&
          again.promptBody == bo.promptBody);
    CHECK(readFile(workspace / bo.promptBody) == fromBo && readFile(workspace / cy.promptBody) == fromCy);
    // Another Redis is another lane too.
    CHECK(prepareBusBody(workspace.string(), "127.0.0.1:6380", "ai", "nb:from:bo:to:ai", "130-0", fromCy, again, why) &&
          again.promptBody != bo.promptBody && readFile(workspace / again.promptBody) == fromCy);
    // A body staged before 2026-12-12 under (recipient, id): its replay on the inbox's own stream, bare or prefixed,
    // reuses it (the file an earlier prompt named); on another stream the same id is another message.
    const auto legacy = workspace / "incoming" / ("bus-" + sha256Hex(std::string("ai") + '\0' + "131-0"));
    fs::create_directory(legacy);
    std::ofstream(legacy / "message.txt", std::ios::binary) << fromBo;
    for (const char* own : {"bus:ai", "bus:nexus/ai"}) {
        CHECK(prepareBusBody(workspace.string(), redis, "ai", own, "131-0", fromBo, again, why));
        CHECK(again.promptBody == "incoming/" + legacy.filename().string() + "/message.txt");
    }
    CHECK(prepareBusBody(workspace.string(), redis, "ai", "nb:from:cy:to:ai", "131-0", fromCy, again, why) &&
          again.promptBody.find(legacy.filename().string()) == std::string::npos &&
          readFile(workspace / again.promptBody) == fromCy);
}
// A body staged as it arrived (BusMessage::bodyFile, server/bus_frame.h) is put in place from its file, a buffer at a
// time: as the AI's attachment, and as the filtered envelope's last field, byte for byte as one held in memory would be.
void staged(const fs::path& temp) {
    std::string text;
    for (std::size_t i = 0; i < 300 * 1024; ++i) text.push_back(static_cast<char>(i * 7 % 251));
    const auto path = temp / "staged-body";
    { std::ofstream(path, std::ios::binary) << text; }
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    CHECK(fd >= 0);
    fs::remove(path);
    BusMessage msg{"125-0", "writer", "", "a subject", ""};
    msg.bodyFile = std::make_shared<const BusBodyFile>(fd, text.size());
    CHECK(msg.bodySize() == text.size());

    const auto workspace = temp / "staged-workspace";
    fs::create_directory(workspace);
    BusBody out;
    std::string why;
    CHECK(prepareBusBody(workspace.string(), "127.0.0.1:6379", "ai", "bus:ai", msg, out, why));
    CHECK(out.displayBody == "[message.txt (" + std::to_string(text.size()) + " bytes)]");
    CHECK(!out.promptBody.empty() && readFile(workspace / out.promptBody) == text);
    const auto first = out.promptBody;
    CHECK(prepareBusBody(workspace.string(), "127.0.0.1:6379", "ai", "bus:ai", msg, out, why) &&
          out.promptBody == first); // a replay: the same file
    std::string loaded;
    CHECK(loadBusBody(msg, loaded, why) && loaded == text);
    loaded.clear();
    CHECK(!loadBusBody(msg, loaded, why, kMaxSprintBodyBytes) && loaded.empty() &&
          why.find("limit") != std::string::npos);

    const auto server = temp / "staged-server";
    fs::create_directory(server);
    const int dir = ::open(server.c_str(), O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    CHECK(dir >= 0 && retainFilteredBus(dir, "127.0.0.1:6379", "ai", "bus:ai", msg, why));
    if (dir >= 0) ::close(dir);
    const auto envelope = server / "bus-filtered" /
                          sha256Hex(std::string("127.0.0.1:6379") + '\0' + "ai" + '\0' + "bus:ai" + '\0' + msg.id) /
                          "envelope.bin";
    const auto bytes = readFile(envelope);
    CHECK(bytes.starts_with("NBUS\1"));
    if (bytes.size() < 5) return;
    nexus::store::Reader reader({reinterpret_cast<const std::uint8_t*>(bytes.data() + 5), bytes.size() - 5});
    CHECK(reader.str() == "127.0.0.1:6379" && reader.str() == "ai" && reader.str() == msg.id && reader.str() == msg.from);
    CHECK(reader.str() == msg.replyTo && reader.str() == msg.subject && reader.str() == text);
    CHECK(reader.ok() && reader.done());
}
} // namespace

int main() {
    auto pattern = (fs::temp_directory_path() / "nexus-bus-attachment-XXXXXX").string();
    if (!::mkdtemp(pattern.data())) return 1;
    const auto temp = fs::canonical(pattern);
    const auto workspace = temp / "workspace";
    fs::create_directory(workspace);
    run(workspace);
    filtered(temp / "server");
    lanes();
    staged(temp);
    fs::remove_all(temp);
    return failures == 0 ? 0 : 1;
}
