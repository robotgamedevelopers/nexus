#pragma once

#include "app/store/codec.h"
#include "app/sync/sync.h"
#include "app/window/composer.h"
#include "app/window/quoted_image_codec.h"
#include "core/platform/platform.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>

namespace nexus::app::engine {

// One local L6 window's session IDs, scoped by its paired installation's state
// directory. The file contains only unsent composer state.
class ComposerCheckpoint {
public:
    using Drafts = std::map<std::uint64_t, window::DraftState>;
    struct LeftOut {
        std::uint64_t session = 0;
        std::string line;
    };
    struct Snapshot {
        Drafts drafts;
        store::Bytes command_recovery;
        sync::CommandCheckpointRange commands;
        std::vector<LeftOut> left_out;
    };

    static constexpr std::size_t kMaxBytes = 64u * 1024u * 1024u;

    explicit ComposerCheckpoint(std::string path) : path_(std::move(path)) {}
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
        if (format != kFormat && format != kFormatWithCommands && format != kFormatWithHeld) {
            return {Code::invalid, 0, "unsupported composer checkpoint format"};
        }
        const auto count = reader.u32();
        Drafts restored;
        for (std::uint32_t i = 0; i < count && reader.ok(); ++i) {
            const auto id = reader.u64();
            window::DraftState draft;
            draft.text = reader.str();
            if (format == kFormatWithHeld) {
                draft.held_text = reader.str();
                if (!window::read_returned(reader, draft)) return {Code::invalid, 0, "invalid composer held text"};
            }
            draft.caret = static_cast<std::size_t>(std::min<std::uint64_t>(reader.u64(), draft.text.size()));
            draft.selection_anchor = static_cast<std::size_t>(std::min<std::uint64_t>(reader.u64(), draft.text.size()));
            const auto quotes = reader.u32();
            for (std::uint32_t q = 0; q < quotes && reader.ok(); ++q) draft.quoted_text_blocks.push_back(reader.str());
            const auto images = reader.u32();
            for (std::uint32_t q = 0; q < images && reader.ok(); ++q) {
                window::QuotedImageRef image;
                if (!window::read_quoted_image(reader, image)) {
                    return {Code::invalid, 0, "invalid composer image format"};
                }
                draft.quoted_images.push_back(std::move(image));
            }
            if (id == 0 || !restored.emplace(id, std::move(draft)).second) {
                return {Code::invalid, 0, "invalid composer session id"};
            }
        }
        auto recovery = format == kFormat ? store::Bytes{} : reader.bytes();
        if (!reader.ok() || !reader.done()) return {Code::invalid, 0, "invalid composer checkpoint contents"};
        snapshot = {std::move(restored), std::move(recovery), {}};
        read_left_out(snapshot.left_out);
        return {};
    }

    const std::string& path() const noexcept { return path_; }

    // A file that load() refused, under another name of its own beside it: never deleted, and never over an earlier one.
    // It never waits: while another window writes it, it stays.
    [[nodiscard]] core::platform::Status set_aside(std::string& now_at) {
        core::platform::Lock lock;
        if (auto status = core::platform::Lock::try_acquire(path_ + ".lock", lock); !status.ok()) return status;
        for (int n = 1; n < 10000; ++n) {
            const std::string name = path_ + ".unread-" + std::to_string(n);
            std::error_code error;
            if (std::filesystem::exists(std::filesystem::symlink_status(name, error))) continue;
            std::filesystem::rename(path_, name, error);
            if (error) return {core::platform::Code::os, error.value(), error.message()};
            now_at = name;
            return {};
        }
        return {core::platform::Code::os, 0, "too many files set aside"};
    }

    // From a checkpoint validated by WindowSync, or for a lineage the file has nothing of; while no write is on its way.
    void adopt_persisted_commands(sync::CommandCheckpointRange range) {
        std::lock_guard<std::mutex> lock(mu_);
        persisted_commands_ = range;
    }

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

    // The last write failed and none is on its way; `why` as a code, which unsent_words.star words. `times`: how many in
    // a row have.
    bool failing(std::string* why = nullptr, int* times = nullptr) {
        std::lock_guard<std::mutex> lock(mu_);
        if (writing_ || pending_ || last_write_.ok()) return false;
        if (why != nullptr) *why = last_write_.code == core::platform::Code::too_long ? "too-large" : "not-written";
        if (times != nullptr) *times = failures_;
        return true;
    }

    bool saved() {
        std::lock_guard<std::mutex> lock(mu_);
        return !writing_ && !pending_ && last_write_.ok();
    }

    bool retry_due() {
        std::lock_guard<std::mutex> lock(mu_);
        return !writing_ && !pending_ && !last_write_.ok() && std::chrono::steady_clock::now() >= retry_at_;
    }

private:
    static constexpr std::uint32_t kFormat = 0x3150434Eu;  // NCP1

    static constexpr std::uint32_t kFormatWithCommands = 0x3250434Eu;  // NCP2
    static constexpr std::uint32_t kFormatWithHeld = 0x3350434Eu;      // NCP3: each draft's held text, and the commands
    static constexpr std::uint32_t kLostFormat = 0x314C434Eu;          // NCL1: names left out of the draft, beside the file

    [[nodiscard]] core::platform::Status write(const Snapshot& snapshot) {
        using core::platform::Code;
        // Loading and failed chips are left out. A later window would otherwise read them as ready and empty.
        Drafts kept;
        std::vector<LeftOut> left_out;
        for (const auto& [id, draft] : snapshot.drafts) {
            if (id == 0) continue;
            auto saved = window::draft_as_saved(draft);
            for (auto& line : saved.left_out) left_out.push_back(LeftOut{id, std::move(line)});
            if (!window::composer::unsent(saved.draft)) continue;
            kept.emplace(id, std::move(saved.draft));
        }
        const bool held = std::any_of(kept.begin(), kept.end(),
                                      [](const auto& draft) { return !draft.second.held_text.empty() || !draft.second.returned.empty(); });
        // The oldest format that holds it all, so that a window put back to an older build still reads it.
        const auto format = held ? kFormatWithHeld : snapshot.command_recovery.empty() ? kFormat : kFormatWithCommands;
        store::Writer writer;
        writer.u32(format);
        writer.u32(0);
        std::uint32_t count = 0;
        for (const auto& [id, draft] : kept) {
            writer.u64(id);
            writer.str(draft.text);
            if (held) {
                writer.str(draft.held_text);
                window::write_returned(writer, draft);
            }
            writer.u64(draft.caret);
            writer.u64(draft.selection_anchor);
            writer.u32(static_cast<std::uint32_t>(draft.quoted_text_blocks.size()));
            for (const auto& quote : draft.quoted_text_blocks) writer.str(quote);
            writer.u32(static_cast<std::uint32_t>(draft.quoted_images.size()));
            for (const auto& image : draft.quoted_images) window::write_quoted_image(writer, image);
            if (writer.out().size() > kMaxBytes - 4u) return {Code::too_long, 0, "composer checkpoint too large"};
            ++count;
        }
        if (snapshot.command_recovery.size() > kMaxBytes - 8u ||
            writer.out().size() > kMaxBytes - 8u - snapshot.command_recovery.size()) {
            return {Code::too_long, 0, "composer checkpoint commands exceed file limit"};
        }
        if (format != kFormat) writer.bytes(snapshot.command_recovery);
        store::put_u32(writer.out().data() + 4, count);
        const auto crc = store::crc32c(store::ByteSpan(writer.out()));
        writer.u32(crc);

        core::platform::Lock lock;
        if (auto status = core::platform::Lock::try_acquire(path_ + ".lock", lock); !status.ok()) return status;
        auto status = core::platform::durable_replace(path_, writer.out().data(), writer.out().size());
        if (!status.ok()) {
            // It may have replaced the file and failed only then (its directory could not be synced). A window that starts now
            // reads what is there, so that is what the file has, whatever the write said.
            std::string there;
            if (core::platform::read_file(path_, kMaxBytes, there).ok() && there.size() == writer.out().size() &&
                std::equal(there.begin(), there.end(), writer.out().begin(),
                           [](char a, std::uint8_t b) { return static_cast<std::uint8_t>(a) == b; })) {
            std::fprintf(stderr, "nexus window: composer checkpoint: written, but: %s\n", status.what.c_str());
                status = {};
            }
        }
        if (!status.ok()) return status;
        return write_left_out(left_out);
    }

    // Names of chips the draft file does not hold. An older window never opens this file. The next one says them once.
    [[nodiscard]] core::platform::Status write_left_out(const std::vector<LeftOut>& left_out) {
        const std::string side = path_ + ".lost";
        if (left_out.empty()) {
            std::error_code error;
            std::filesystem::remove(side, error);
            return {};
        }
        store::Writer side_writer;
        side_writer.u32(kLostFormat);
        side_writer.u32(static_cast<std::uint32_t>(left_out.size()));
        for (const auto& lost : left_out) {
            side_writer.u64(lost.session);
            side_writer.str(lost.line);
        }
        side_writer.u32(store::crc32c(store::ByteSpan(side_writer.out())));
        return core::platform::durable_replace(side, side_writer.out().data(), side_writer.out().size());
    }

    void read_left_out(std::vector<LeftOut>& out) {
        out.clear();
        std::string data;
        if (!core::platform::read_file(path_ + ".lost", kMaxBytes, data).ok()) return;
        const store::ByteSpan bytes(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
        if (bytes.size() < 4) return;
        const auto payload = bytes.subspan(0, bytes.size() - 4);
        if (store::crc32c(payload) != store::get_u32(bytes.data() + payload.size())) return;
        store::Reader reader(payload);
        if (reader.u32() != kLostFormat) return;
        const auto count = reader.u32();
        if (!reader.ok() || count > 4096u) return;
        std::vector<LeftOut> lines;
        for (std::uint32_t i = 0; i < count; ++i) {
            LeftOut lost;
            lost.session = reader.u64();
            lost.line = reader.str();
            if (!reader.ok()) return;
            lines.push_back(std::move(lost));
        }
        if (!reader.ok() || !reader.done()) return;
        out = std::move(lines);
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
                else retry_at_ = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                failures_ = status.ok() ? 0 : failures_ + 1;
                last_write_ = std::move(status);
                writing_ = false;
            }
            wake_.notify_all();
        }
    }

    std::string path_;
    std::mutex mu_;
    std::condition_variable wake_;
    std::optional<Snapshot> pending_;
    sync::CommandCheckpointRange persisted_commands_;
    core::platform::Status last_write_;
    std::chrono::steady_clock::time_point retry_at_;
    int failures_ = 0;
    bool writing_ = false;
    bool stopping_ = false;
    std::thread writer_;
};

}  // namespace nexus::app::engine
