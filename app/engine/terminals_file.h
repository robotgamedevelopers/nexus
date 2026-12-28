// The window's terminals, kept across launches in the window's own home: the tab's number, the terminal and the directory of
// each, in the strip's order (v1.0.80: the directories in src/tab_order.h SavedLayout and src/client_home_keep.h).
//
//   {"version": 1, "selected": "<tab>", "terminals": [["<tab>", "<terminal>", "<directory>"], ...]}
//
// Nothing a terminal shows or was sent is in it. A terminal's number names the server's run that had it.
#pragma once

#include "app/engine/window_terminals.h"
#include "app/starlark/json_lite.h"
#include "core/platform/platform.h"

#include <charconv>
#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace nexus::app::engine {

class TerminalsFile {
public:
    using Kept = WindowTerminals::Kept;
    explicit TerminalsFile(std::string path) : path_(std::move(path)) {}

    [[nodiscard]] core::platform::Status load(std::vector<Kept>& kept) {
        namespace cp = core::platform;
        std::string text;
        const auto status = cp::read_file(path_, kMaxBytes, text);
        if (status.code == cp::Code::not_found) return {};
        if (!status.ok()) return status;
        std::vector<Kept> read;
        if (!parse(text, read)) return {cp::Code::invalid, 0, path_ + " is not a list of terminals; deleting it resets it"};
        saved_ = kept = std::move(read);
        return {};
    }

    // Writes what changed, at most once a second: a directory changes with every cd. A disk that refuses it is not asked
    // again until the next change.
    [[nodiscard]] core::platform::Status save(const std::vector<Kept>& kept, double now_s) {
        if (now_s >= at_ && now_s < at_ + 1.0) return {};
        if (kept != saved_) at_ = now_s;
        return flush(kept);
    }

    // The same at once: the window ends, or another engine is to read it.
    [[nodiscard]] core::platform::Status flush(const std::vector<Kept>& kept) {
        if (kept == saved_) return {};
        saved_ = kept;
        namespace jl = starlark::detail;
        std::string rows, selected;
        for (const Kept& k : saved_) {
            const std::string tab = std::to_string(k.tab);
            if (k.selected) selected = tab;
            rows += (rows.empty() ? "[\"" : ",[\"") + tab + "\",\"" + std::to_string(k.terminal) + "\"," +
                    jl::json_escape(k.directory) + "]";
        }
        const std::string text = "{\"version\":1,\"selected\":\"" + selected + "\",\"terminals\":[" + rows + "]}\n";
        return core::platform::durable_replace(path_, text.data(), text.size());
    }

private:
    static constexpr std::size_t kMaxBytes = 16u * 1024u * 1024u;

    static bool number(const std::string* text, std::uint64_t& out) {
        if (text == nullptr) return false;
        const auto got = std::from_chars(text->data(), text->data() + text->size(), out);
        return got.ec == std::errc{} && got.ptr == text->data() + text->size();
    }

    static bool parse(const std::string& text, std::vector<Kept>& kept) {
        namespace jl = starlark::detail;
        jl::JsonValue value;
        std::string error;
        if (!jl::parse_json(text, value, error)) return false;
        const auto* object = value.as_object();
        if (object == nullptr || object->count("version") == 0 || object->count("terminals") == 0) return false;
        const auto* version = std::get_if<std::int64_t>(&object->at("version").data);
        const auto* rows = object->at("terminals").as_array();
        if (version == nullptr || *version != 1 || rows == nullptr) return false;
        const auto* selected = object->count("selected") != 0 ? object->at("selected").as_string() : nullptr;
        for (const auto& row : *rows) {
            const auto* fields = row.as_array();
            Kept k;
            if (fields == nullptr || fields->size() != 3 || !number((*fields)[0].as_string(), k.tab) ||
                !number((*fields)[1].as_string(), k.terminal) || (*fields)[2].as_string() == nullptr ||
                k.tab < WindowTerminals::kFirstTab) {
                return false;
            }
            for (const Kept& before : kept) {
                if (before.tab == k.tab) return false;
            }
            k.directory = *(*fields)[2].as_string();
            k.selected = selected != nullptr && *selected == std::to_string(k.tab);
            kept.push_back(std::move(k));
        }
        return true;
    }

    std::string path_;
    std::vector<Kept> saved_;
    double at_ = -2.0;
};

}  // namespace nexus::app::engine
