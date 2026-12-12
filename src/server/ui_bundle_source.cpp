#include "server/ui_bundle_source.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

namespace nexus::server {

namespace {
// The most a bundle is read: policy/native's LIMIT, the most `nexus-policy` reads.
constexpr std::uintmax_t kMaxBundleBytes = 2 * 1024 * 1024;
} // namespace

UiBundleSource::UiBundleSource(std::string path, Packaged packaged)
    : path_(std::move(path)), packaged_(std::move(packaged)) {}

bool UiBundleSource::refresh(std::string* why) {
    std::error_code ec;
    const bool present = !path_.empty() && std::filesystem::is_regular_file(path_, ec);
    std::uintmax_t size = 0;
    std::int64_t time = 0;
    if (present) {
        size = std::filesystem::file_size(path_, ec);
        if (!ec) time = static_cast<std::int64_t>(std::filesystem::last_write_time(path_, ec).time_since_epoch().count());
    }
    if (read_ && present == present_ && size == size_ && time == time_) return false;
    read_ = true;
    present_ = present;
    size_ = size;
    time_ = time;
    const std::string before = stamp();
    if (present) {
        if (size > kMaxBundleBytes) {
            if (why) *why = path_ + " is " + std::to_string(size) + " bytes, over the " +
                std::to_string(kMaxBundleBytes) + " a policy bundle may be; the windows keep the bundle they have";
            return false;
        }
        std::ifstream in(path_, std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (!in.good() && !in.eof()) {
            if (why) *why = "could not read " + path_ + "; the windows keep the bundle they have";
            return false;
        }
        if (!bytes.empty()) {
            bundle_ = sync::makeUiBundle(std::move(bytes));
            return bundle_->stamp != before;
        }
    }
    // No applied bundle: the client rules this build packages, as a window with no bundle file of its own runs.
    std::string packagedWhy;
    std::string bytes = packaged_ ? packaged_(packagedWhy) : std::string();
    if (bytes.empty()) {
        if (why && !packagedWhy.empty()) *why = "the packaged client rules: " + packagedWhy;
        return false;
    }
    bundle_ = sync::makeUiBundle(std::move(bytes));
    return bundle_->stamp != before;
}

} // namespace nexus::server
