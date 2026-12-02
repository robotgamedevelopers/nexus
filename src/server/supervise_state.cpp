// The intentional-stop marker in `<server dir>/supervise/` (server/supervise_state.h).

#include "server/supervise_state.h"

#include <atomic>
#include <cstdint>
#include <unistd.h>
#include <vector>

namespace nexus::server::supervision {

using store::Status;

namespace {

std::string uniqueSuffix() {
    static std::atomic<std::uint64_t> counter{0};
    return std::to_string(::getpid()) + "-" + std::to_string(++counter);
}

bool superviseDirExists(store::Fs& fs, const std::string& superviseDir) {
    std::vector<std::string> entries;
    return fs.list(superviseDir, entries).is_ok();
}

} // namespace

Status writeStoppedMarker(store::Fs& fs, const std::string& superviseDir) {
    const std::string tmp = superviseDir + "/" + kStoppedTmpPrefix + uniqueSuffix();
    Status s = fs.write_new(tmp, store::Bytes{'1', '\n'});
    if (s.is_ok()) {
        s = fs.rename(tmp, superviseDir + "/" + kStoppedFile);
    }
    if (!s.is_ok()) {
        (void)fs.remove(tmp);
        return s;
    }
    return fs.sync_dir(superviseDir);
}

Status clearStoppedMarker(store::Fs& fs, const std::string& superviseDir) {
    const Status s = fs.remove(superviseDir + "/" + kStoppedFile);
    if (s.code() == Status::Code::NotFound) {
        return Status::ok();
    }
    if (!s.is_ok()) {
        return s;
    }
    return fs.sync_dir(superviseDir);
}

bool hasStoppedMarker(store::Fs& fs, const std::string& superviseDir) {
    store::Bytes raw;
    return fs.read_all(superviseDir + "/" + kStoppedFile, raw).is_ok();
}

Status noteIntentionalStop(store::Fs& fs, const std::string& superviseDir) {
    if (!superviseDirExists(fs, superviseDir) || hasStoppedMarker(fs, superviseDir)) {
        return Status::ok();
    }
    return writeStoppedMarker(fs, superviseDir);
}

Status noteHandoverStart(store::Fs& fs, const std::string& superviseDir) {
    if (!superviseDirExists(fs, superviseDir)) {
        return Status::ok();
    }
    return clearStoppedMarker(fs, superviseDir);
}

bool stopHolds(bool stopped, bool handoverUnfinished) {
    return stopped && !handoverUnfinished;
}

void noteIntentionalStopAt(const std::string& superviseDir) {
    if (superviseDir.empty()) {
        return;
    }
    std::unique_ptr<store::Fs> fs = store::make_posix_fs();
    (void)noteIntentionalStop(*fs, superviseDir);
}

void noteIntentionalStop(const std::string& serverDir) {
    if (serverDir.empty()) {
        return;
    }
    noteIntentionalStopAt(serverDir + "/" + kSuperviseDir);
}

} // namespace nexus::server::supervision
