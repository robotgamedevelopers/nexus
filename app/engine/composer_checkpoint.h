#pragma once

#include "app/store/codec.h"
#include "app/sync/sync.h"
#include "app/window/transcript.h"
#include "core/platform/platform.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

namespace nexus::app::engine {

// One local L6 window's session IDs, scoped by its paired installation's state
// directory. The file contains only unsent composer state.
class ComposerCheckpoint {
public:
    using Drafts = std::map<std::uint64_t, window::DraftState>;
    struct Snapshot {
        Drafts drafts;
        store::Bytes command_recovery;
        sync::CommandCheckpointRange commands;
    };

    static constexpr std::size_t kMaxBytes = 64u * 1024u * 1024u;

    // The retry clock: the window passes its engine's clock (engine_clock.h), so a test's injected time decides
    // when a failed write is retried. Default: the steady clock.
    using Now = std::function<std::chrono::steady_clock::time_point()>;

    explicit ComposerCheckpoint(std::string path, Now now = [] { return std::chrono::steady_clock::now(); })
        : path_(std::move(path)), now_(std::move(now)) {}
    ComposerCheckpoint(const ComposerCheckpoint&) = delete;
    ComposerCheckpoint& operator=(const ComposerCheckpoint&) = delete;

    ~ComposerCheckpoint() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            stopping_ = true;
        }
        wake_.notify_one();
        if (writer_.joinable()) writer_.join();
    }

    [[nodiscard]] core::platform::Status load(Snapshot& snapshot) {
        using core::platform::Code;
        std::string data;
        auto read = core::platform::read_file(path_, kMaxBytes, data);
        if (read.code == Code::not_found) return {};
        if (!read.ok()) return read;
        const store::ByteSpan bytes(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
        if (bytes.size() < 4) return {Code::invalid, 0, "composer checkpoint truncated"};
        const auto payload = bytes.subspan(0, bytes.size() - 4);
        if (store::crc32c(payload) != store::get_u32(bytes.data() + payload.size())) {
            return {Code::invalid, 0, "composer checkpoint checksum mismatch"};
        }
        store::Reader reader(payload);
        const auto format = reader.u32();
        if (format != kFormat && format != kFormatWithCommands) {
            return {Code::invalid, 0, "unsupported composer checkpoint format"};
        }
        const auto count = reader.u32();
        Drafts restored;
        for (std::uint32_t i = 0; i < count && reader.ok(); ++i) {
            const auto id = reader.u64();
            window::DraftState draft;
            draft.text = reader.str();
            draft.caret = static_cast<std::size_t>(std::min<std::uint64_t>(reader.u64(), draft.text.size()));
            draft.selection_anchor = static_cast<std::size_t>(std::min<std::uint64_t>(reader.u64(), draft.text.size()));
            const auto quotes = reader.u32();
            for (std::uint32_t q = 0; q < quotes && reader.ok(); ++q) draft.quoted_text_blocks.push_back(reader.str());
            const auto images = reader.u32();
            for (std::uint32_t q = 0; q < images && reader.ok(); ++q) {
                window::QuotedImageRef image;
                image.path = reader.str();
                image.blob_id = reader.str();
                image.alt = reader.str();
                const auto image_format = reader.u8();
                if (image_format > static_cast<std::uint8_t>(window::ImageFormat::Webp)) {
                    return {Code::invalid, 0, "invalid composer image format"};
                }
                image.header.format = static_cast<window::ImageFormat>(image_format);
                image.header.width_px = reader.u32();
                image.header.height_px = reader.u32();
                image.original_bytes = reader.bytes();
                draft.quoted_images.push_back(std::move(image));
            }
            if (id == 0 || !restored.emplace(id, std::move(draft)).second) {
                return {Code::invalid, 0, "invalid composer session id"};
            }
        }
        auto recovery = format == kFormatWithCommands ? reader.bytes() : store::Bytes{};
        if (!reader.ok() || !reader.done()) return {Code::invalid, 0, "invalid composer checkpoint contents"};
        snapshot = {std::move(restored), std::move(recovery), {}};
        return {};
    }

    // Called before starting the writer, from a checkpoint validated by WindowSync.
    void adopt_persisted_commands(sync::CommandCheckpointRange range) { persisted_commands_ = range; }

    void save(Snapshot snapshot) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            pending_ = std::move(snapshot);
            if (!writer_.joinable()) writer_ = std::thread([this] { write_loop(); });
        }
        wake_.notify_one();
    }

    core::platform::Status flush() {
        std::unique_lock<std::mutex> lock(mu_);
        wake_.wait(lock, [this] { return !writing_ && !pending_.has_value(); });
        return last_write_;
    }

    sync::CommandCheckpointRange persisted_commands() {
        std::lock_guard<std::mutex> lock(mu_);
        return persisted_commands_;
    }

    bool retry_due() {
        std::lock_guard<std::mutex> lock(mu_);
        return !writing_ && !pending_ && !last_write_.ok() && now_() >= retry_at_;
    }

private:
    static constexpr std::uint32_t kFormat = 0x3150434Eu;  // NCP1

    static constexpr std::uint32_t kFormatWithCommands = 0x3250434Eu;  // NCP2

    [[nodiscard]] core::platform::Status write(const Snapshot& snapshot) {
        using core::platform::Code;
        store::Writer writer;
        writer.u32(snapshot.command_recovery.empty() ? kFormat : kFormatWithCommands);
        writer.u32(0);
        std::uint32_t count = 0;
        for (const auto& [id, draft] : snapshot.drafts) {
            if (id == 0 || (draft.text.empty() && draft.quoted_images.empty() && draft.quoted_text_blocks.empty())) {
                continue;
            }
            writer.u64(id);
            writer.str(draft.text);
            writer.u64(draft.caret);
            writer.u64(draft.selection_anchor);
            writer.u32(static_cast<std::uint32_t>(draft.quoted_text_blocks.size()));
            for (const auto& quote : draft.quoted_text_blocks) writer.str(quote);
            writer.u32(static_cast<std::uint32_t>(draft.quoted_images.size()));
            for (const auto& image : draft.quoted_images) {
                writer.str(image.path);
                writer.str(image.blob_id);
                writer.str(image.alt);
                writer.u8(static_cast<std::uint8_t>(image.header.format));
                writer.u32(image.header.width_px);
                writer.u32(image.header.height_px);
                writer.bytes(store::ByteSpan(image.original_bytes));
            }
            if (writer.out().size() > kMaxBytes - 4u) return {Code::too_long, 0, "composer checkpoint too large"};
            ++count;
        }
        if (snapshot.command_recovery.size() > kMaxBytes - 8u ||
            (!snapshot.command_recovery.empty() &&
             writer.out().size() > kMaxBytes - 8u - snapshot.command_recovery.size())) {
            return {Code::too_long, 0, "composer checkpoint commands exceed file limit"};
        }
        if (!snapshot.command_recovery.empty()) writer.bytes(snapshot.command_recovery);
        store::put_u32(writer.out().data() + 4, count);
        const auto crc = store::crc32c(store::ByteSpan(writer.out()));
        writer.u32(crc);

        core::platform::Lock lock;
        if (auto status = core::platform::Lock::try_acquire(path_ + ".lock", lock); !status.ok()) return status;
        return core::platform::durable_replace(path_, writer.out().data(), writer.out().size());
    }

    void write_loop() {
        for (;;) {
            Snapshot snapshot;
            {
                std::unique_lock<std::mutex> lock(mu_);
                wake_.wait(lock, [this] { return stopping_ || pending_.has_value(); });
                if (!pending_) return;
                snapshot = std::move(*pending_);
                pending_.reset();
                writing_ = true;
            }
            auto status = write(snapshot);
            for (int retry = 0; status.code == core::platform::Code::busy && retry < 8; ++retry) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                status = write(snapshot);
            }
            if (!status.ok()) {
                std::fprintf(stderr, "nexus window: composer checkpoint: %s\n", status.what.c_str());
            }
            {
                std::lock_guard<std::mutex> lock(mu_);
                if (status.ok()) persisted_commands_ = snapshot.commands;
                else retry_at_ = now_() + std::chrono::seconds(1);
                last_write_ = std::move(status);
                writing_ = false;
            }
            wake_.notify_all();
        }
    }

    std::string path_;
    Now now_;
    std::mutex mu_;
    std::condition_variable wake_;
    std::optional<Snapshot> pending_;
    sync::CommandCheckpointRange persisted_commands_;
    core::platform::Status last_write_;
    std::chrono::steady_clock::time_point retry_at_;
    bool writing_ = false;
    bool stopping_ = false;
    std::thread writer_;
};

}  // namespace nexus::app::engine
