#pragma once

#include "core/platform/platform.h"

#include <condition_variable>
#include <cstdio>
#include <iomanip>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>

namespace nexus::app::engine {

// The selected desktop conversation determines cue suppression. Choices take
// effect on the input frame. Only the writer touches the files after startup.
class ConversationQuiet {
    using Choices = std::map<std::string, bool>;
    using Status = core::platform::Status;
    using Code = core::platform::Code;

public:
    explicit ConversationQuiet(const std::string& home) : path_(home + "/session-quiet.txt") {
        std::string defaults;
        status_ = core::platform::read_file(home + "/quiet.txt", 64, defaults);
        if (!status_.ok() && status_.code != Code::not_found) return;
        while (!defaults.empty() && (defaults.back() == '\n' || defaults.back() == '\r')) defaults.pop_back();
        default_quiet_ = defaults == "on";
        status_ = read_choices(choices_);
    }

    ~ConversationQuiet() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            stopping_ = true;
        }
        wake_.notify_one();
        if (writer_.joinable()) writer_.join();
    }

    bool quiet(const std::string& key) const {
        const auto it = choices_.find(key);
        return it == choices_.end() ? default_quiet_ : it->second;
    }

    Status choose(const std::string& key, bool quiet) {
        if (!status_.ok()) return status_;
        if (key.empty() || key.find_first_of("\r\n") != std::string::npos)
            return {Code::invalid, 0, "Select a connected AI conversation to change its sound."};
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (!writer_.joinable()) writer_ = std::thread([this] { write_loop(); });
            pending_[key] = quiet;
        }
        wake_.notify_one();
        choices_[key] = quiet;
        return {};
    }

private:
    // v1 SoundChoices format. Preserve unrelated choices made by other windows.
    Status read_choices(Choices& out) const {
        std::string bytes;
        const auto status = core::platform::read_file(path_, kMaxBytes, bytes);
        if (status.code == Code::not_found) return {};
        if (!status.ok()) return status;
        std::istringstream rows(bytes);
        while (!(rows >> std::ws).eof()) {
            std::string key;
            bool quiet = false;
            if (!(rows >> std::quoted(key) >> quiet) || key.empty())
                return {Code::invalid, 0, "Could not read conversation sound settings."};
            out[key] = quiet;
        }
        return {};
    }

    Status write_changes(const Choices& changes) const {
        core::platform::Lock lock;
        if (auto st = core::platform::Lock::try_acquire(path_ + ".lock", lock); !st.ok()) return st;
        Choices merged;
        if (auto st = read_choices(merged); !st.ok()) return st;
        for (const auto& [key, quiet] : changes) {
            if (quiet == default_quiet_) merged.erase(key);
            else merged[key] = quiet;
        }
        std::ostringstream rows;
        for (const auto& [key, quiet] : merged) rows << std::quoted(key) << ' ' << quiet << '\n';
        const auto bytes = rows.str();
        if (bytes.size() > kMaxBytes) return {Code::invalid, 0, "Conversation sound settings too large."};
        return core::platform::durable_replace(path_, bytes.data(), bytes.size());
    }

    void write_loop() {
        for (;;) {
            Choices changes;
            {
                std::unique_lock<std::mutex> lock(mu_);
                wake_.wait(lock, [this] { return stopping_ || !pending_.empty(); });
                if (pending_.empty()) return;
                pending_.swap(changes);
            }
            const auto st = write_changes(changes);
            if (!st.ok()) std::fprintf(stderr, "nexus window: could not save conversation sound: %s\n", st.what.c_str());
        }
    }

    static constexpr std::size_t kMaxBytes = 4 * 1024 * 1024;
    std::string path_;
    bool default_quiet_ = false;
    Status status_;
    Choices choices_;
    std::mutex mu_;
    std::condition_variable wake_;
    Choices pending_;
    bool stopping_ = false;
    std::thread writer_;
};

}  // namespace nexus::app::engine
