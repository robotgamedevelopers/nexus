// Exercise the real broker copy with a deterministic interruption at each publication boundary.
#include "app/broker/confined_io.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace fs = std::filesystem;
namespace {
unsigned stop_at;
unsigned seen;
bool data_synced;
bool publication_synced;
std::string mutation;
const std::string payload(40000, 'N');
std::string read_file(const fs::path& name) {
    std::ifstream f(name, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
}

namespace nexus::app::broker {
// Intercept the real barriers in this test executable only. A skipped flush
// returns success so publication proceeds and TLC sees the missing event.
bool copy_skip_flush(bool publication) {
    return mutation == (publication ? "--faulty-no_publication_sync" : "--faulty-early_rename");
}
void copy_flushed(bool publication) {
    if (publication) publication_synced = true;
    else data_synced = true;
}
bool copy_interrupted(unsigned step) {
    seen = step;
    return stop_at == step;
}
}

int main(int argc, char** argv) {
    using nexus::app::broker::confined_commit_copy_from;
    const fs::path root = fs::absolute("broker-copy-fixture");
    if (!fs::create_directory(root)) return 1;
    struct Cleanup {
        fs::path dir;
        ~Cleanup() { fs::remove_all(dir); }
    } cleanup{root};
    const auto source = root / "stage";
    fs::create_directory(root / "nested");
    const auto dest = root / "nested" / "file";
    if (!(std::ofstream(source, std::ios::binary) << payload)) return 1;
    std::string why;
    // A reader already holding the previous file must retain its complete snapshot.
    std::ofstream(dest) << "old";
#ifdef _WIN32
    // A reader sharing writes but not deletion blocks the final rename. Check cleanup
    // before retrying below with a reader that permits replacement.
    HANDLE blocking_reader = CreateFileW(dest.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (blocking_reader == INVALID_HANDLE_VALUE) return 1;
    bool was_published = true;
    const bool copied = confined_commit_copy_from(source.string(), root.string(), "nested/file", why, &was_published);
    CloseHandle(blocking_reader);
    if (copied || was_published || why.find("cannot publish") == std::string::npos || read_file(dest) != "old") {
        std::cerr << "expected clean Windows rename refusal: " << why << '\n';
        return 1;
    }
    for (const auto& entry : fs::directory_iterator(dest.parent_path())) {
        if (entry.path().filename() != dest.filename()) {
            std::cerr << "unexpected sibling after Windows rename refusal: " << entry.path() << '\n';
            return 1;
        }
    }
    why.clear();
    HANDLE reader = CreateFileW(dest.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (reader == INVALID_HANDLE_VALUE) return 1;
    char snapshot[4] = {};
    DWORD bytes = 0;
    const bool retained = confined_commit_copy_from(source.string(), root.string(), "nested/file", why) &&
        ReadFile(reader, snapshot, sizeof(snapshot), &bytes, nullptr) && bytes == 3 &&
        std::string(snapshot, bytes) == "old" && read_file(dest) == payload;
    CloseHandle(reader);
    if (!retained) {
        std::cerr << "previous Windows snapshot not retained: " << why << '\n';
        return 1;
    }
    const fs::path stream(dest.wstring() + L":extra");
    // Volumes without named streams cannot create this fixture.
    if (std::ofstream(stream) << "keep") {
        if (confined_commit_copy_from(source.string(), root.string(), "nested/file", why) ||
            read_file(stream) != "keep" || read_file(dest) != payload) return 1;
    }
#else
    struct stat before {}, after {};
    if (::chmod(dest.c_str(), 0640) != 0 || ::stat(dest.c_str(), &before) != 0) return 1;
    bool replaced = true;
    if (::chmod(dest.c_str(), 01640) != 0 ||
        confined_commit_copy_from(source.string(), root.string(), "nested/file", why, &replaced) ||
        replaced || read_file(dest) != "old" || why.find("special mode") == std::string::npos) return 1;
    if (::chmod(dest.c_str(), 0640) != 0) return 1;
    std::ifstream reader(dest);
    if (!confined_commit_copy_from(source.string(), root.string(), "nested/file", why) ||
        std::string(std::istreambuf_iterator<char>(reader), std::istreambuf_iterator<char>()) != "old") {
        std::cerr << "previous snapshot modified in place: " << why << '\n';
        return 1;
    }
    if (::stat(dest.c_str(), &after) != 0 || (after.st_mode & 0777) != 0640 ||
        before.st_uid != after.st_uid || before.st_gid != after.st_gid) return 1;
#endif
    mutation = argc == 5 ? argv[4] : "";
    std::vector<std::string> records;
    for (bool existing : {false, true}) {
        for (unsigned step = 1; step <= 5; ++step) {
            fs::remove(dest);
            if (existing) std::ofstream(dest) << "old";
            stop_at = step;
            seen = 0;
            data_synced = publication_synced = false;
            bool replaced_at_stop = false;
            if (confined_commit_copy_from(source.string(), root.string(), "nested/file", why, &replaced_at_stop) ||
                seen != step || replaced_at_stop != (step >= 4)) {
                std::cerr << "missed interruption " << step << ": " << why << '\n';
                return 1;
            }
            // Recreate the old in-place first write on the fixture. Classify what actually
            // reached the destination, including a prefix that is neither old nor complete.
            const bool truncate = mutation == "--faulty-truncate" && step == 2;
            if (truncate && !(std::ofstream(dest, std::ios::binary) << payload.substr(0, 16384))) return 1;
            const bool published = fs::exists(dest) && read_file(dest) == payload;
            const bool original = existing ? read_file(dest) == "old" : !fs::exists(dest);
            if (truncate ? (original || published) : (step < 4 ? !original : !published)) return 1;
            if (mutation.empty() && (data_synced != (step >= 3) || publication_synced != (step == 5))) {
                std::cerr << "missing or reordered flush at step " << step << '\n';
                return 1;
            }
            records.push_back("[step |-> " + std::to_string(step) + ", visible |-> " +
                              (original ? "0" : published ? "1" : "2") +
                              ", dataSynced |-> " + (data_synced ? "TRUE" : "FALSE") +
                              ", publicationSynced |-> " + (publication_synced ? "TRUE" : "FALSE") + "]");
            stop_at = 0;
            if (!confined_commit_copy_from(source.string(), root.string(), "nested/file", why) ||
                read_file(dest) != payload) return 1;
        }
    }
    if (argc >= 4) {
        std::ofstream out(argv[3]);
        out << "---- MODULE BrokerCopyData ----\nTrace == <<\n";
        for (std::size_t i = 0; i < records.size(); ++i) out << (i ? ",\n" : "") << records[i];
        out << "\n>>\n====\n";
        if (!out.flush()) return 1;
    }
    std::cout << "records " << records.size() << '\n';
    return 0;
}
