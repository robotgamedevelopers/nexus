#include "fs.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace nexus::app::store {

Status AppendFile::check_disk_blocks(const std::string& path, std::uint64_t available_blocks,
                                     std::uint64_t block_bytes, std::uint64_t data_bytes,
                                     std::uint64_t scratch_bytes) {
    if (block_bytes == 0) return Status::ok();
    const auto blocks_for = [block_bytes](std::uint64_t bytes) {
        return bytes / block_bytes + (bytes % block_bytes != 0);
    };
    const auto data_blocks = blocks_for(data_bytes);
    // Data and scratch are allocated separately. Leave one block for file metadata.
    if (available_blocks > data_blocks && available_blocks - data_blocks > blocks_for(scratch_bytes)) {
        return Status::ok();
    }
    return Status::refused("Not enough free disk space for the store at " + path +
                           ". Nothing was written for this operation. Free space and retry.");
}

namespace {

class WholeReadFile final : public ReadFile {
public:
    explicit WholeReadFile(Bytes data) : data_(std::move(data)) {}
    std::uint64_t size() const override { return data_.size(); }
    Status read_at(std::uint64_t offset, std::uint8_t* buf, std::size_t cap, std::size_t& got) override {
        got = 0;
        if (offset >= data_.size()) return Status::ok();
        got = static_cast<std::size_t>(std::min<std::uint64_t>(cap, data_.size() - offset));
        if (got != 0) std::memcpy(buf, data_.data() + offset, got);
        return Status::ok();
    }

private:
    Bytes data_;
};

} // namespace

Status Fs::write_new_streamed(const std::string& path, const PieceProducer& produce) {
    Bytes whole;
    const Status made = produce([&whole](ByteSpan piece) {
        whole.insert(whole.end(), piece.begin(), piece.end());
        return Status::ok();
    });
    if (!made.is_ok()) return made;
    return write_new(path, whole);
}

Status Fs::open_read(const std::string& path, std::unique_ptr<ReadFile>& out) {
    out.reset();
    Bytes whole;
    const Status rs = read_whole(path, whole);
    if (!rs.is_ok()) return rs;
    out = std::make_unique<WholeReadFile>(std::move(whole));
    return Status::ok();
}

} // namespace nexus::app::store
