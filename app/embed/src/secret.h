#pragma once

// Secret bytes (wiped on free, kept out of core dumps where the OS allows), the random bearer, the log redactor and
// the session's private directory (created 0700, wiped at stop).

#include "status.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::embed {

using app::drivers::Status;

class SecretBytes {
public:
    SecretBytes() = default;
    SecretBytes(const std::uint8_t* p, std::size_t n);
    ~SecretBytes();
    SecretBytes(const SecretBytes&) = delete;
    SecretBytes& operator=(const SecretBytes&) = delete;
    SecretBytes(SecretBytes&& o) noexcept;
    SecretBytes& operator=(SecretBytes&& o) noexcept;

    const std::uint8_t* data() const { return data_; }
    std::size_t size() const { return size_; }
    std::string_view view() const { return {reinterpret_cast<const char*>(data_), size_}; }
    void wipe();

private:
    std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t mapped_ = 0;
};

void secure_zero(void* p, std::size_t n);

// n random bytes from the OS (getentropy), as lower-case hex.
Status random_hex(std::size_t n, std::string& out);

// Replaces every occurrence of each needle, and of its base64 and hex forms, with "[redacted]".
class Redactor {
public:
    void add(std::string_view secret);
    void clear();
    std::string redact(std::string_view text) const;
    bool contains_secret(std::string_view text) const;

private:
    std::vector<std::string> needles_;
};

// mkdir -p for parents (0700 for what it creates), then the leaf exactly 0700, owned by this user.
Status make_private_dir(const std::string& path);
// Removes a directory tree without following symlinks, zeroing regular files before unlinking them.
Status wipe_tree(const std::string& path);
// wipe_tree until the directory is gone (a name created during a walk is caught by the next), at most `passes` walks.
Status wipe_until_gone(const std::string& path, int passes = 20);
// Writes bytes to dir/relpath, 0600, O_NOFOLLOW, refusing '..'.
Status write_private_file(const std::string& dir, const std::string& relpath, const std::uint8_t* p, std::size_t n);

} // namespace nexus::embed
