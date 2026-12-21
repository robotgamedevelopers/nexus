// Local window UI layer records, using the same format as the v1 migration.
#pragma once

#include <charconv>
#include <map>
#include <optional>

#include "app/broker/ui_tool.h"
#include "app/store/store.h"

namespace nexus::app::engine::ui_layer_store {

inline constexpr char kLayerKind[] = "client.ui_layer";
inline constexpr char kLayerKey[] = "overrides";
inline constexpr char kHistoryKind[] = "client.ui_history";
inline constexpr std::uint32_t kDefaultCanvas = 0x13161bffu;

inline std::optional<std::string> record_text(const store::Record& record) {
    store::SchemaVersion version;
    store::AdditiveRecordView view;
    if (!store::AdditiveRecordView::parse(record.value, version, view).is_ok()) return std::nullopt;
    return view.str(0);
}

inline bool load(const store::Store& store, std::string& layer_text, bool& layer_exists,
                 std::string& history_text, bool& history_exists, std::string& error) {
    if (const auto layer = store.get(kLayerKind, kLayerKey)) {
        const auto text = record_text(*layer);
        if (!text) {
            error = "the saved customization record is malformed";
            return false;
        }
        layer_text = *text;
        layer_exists = true;
    }
    std::map<std::uint64_t, std::string> entries;
    for (const auto& entry : store.list(kHistoryKind)) {
        std::uint64_t index = 0;
        const char* end = entry.key.data() + entry.key.size();
        const auto parsed = std::from_chars(entry.key.data(), end, index);
        auto text = record_text(entry);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !text ||
            !entries.emplace(index, std::move(*text)).second) {
            error = "the saved customization history is malformed";
            return false;
        }
    }
    for (const auto& entry : entries) {
        history_text += entry.second;
        if (history_text.empty() || history_text.back() != '\n') history_text.push_back('\n');
    }
    history_exists = !entries.empty();
    return true;
}

inline bool save(store::Store& store, const std::string& document, const std::string& history, std::string& error) {
    broker::JsonValue layer;
    const auto final_line_start = history.size() < 2 ? std::string::npos : history.rfind('\n', history.size() - 2);
    const auto line = history.substr(final_line_start == std::string::npos ? 0 : final_line_start + 1);
    if (!broker::parse_json(document, layer, error)) return false;
    const auto* settings = layer.find("settings");
    if (!settings || !settings->is_object() || line.empty()) {
        error = "invalid customization state";
        return false;
    }

    store::AdditiveRecordBuilder layer_record;
    layer_record.add_str(document).add_u64(layer.object_val.size());
    store::AdditiveRecordBuilder history_record;
    history_record.add_str(line.back() == '\n' ? line.substr(0, line.size() - 1) : line);
    const auto status = store.transact([&](store::Transaction& tx) {
        const auto entries = tx.list(kHistoryKind);
        const auto key = std::to_string(entries.size());
        auto st = tx.put_if_version(kHistoryKind, key, history_record.finish(), 0);
        if (!st.is_ok()) return st;
        return tx.put(kLayerKind, kLayerKey, layer_record.finish());
    });
    if (!status.is_ok()) error = status.message();
    return status.is_ok();
}

inline std::optional<std::uint32_t> canvas_rgba(const broker::JsonValue& theme) {
    const auto* palette = theme.find("ui_palette");
    const auto* color = palette ? palette->find("bg0") : nullptr;
    if (!color) {
        const auto* colors = theme.find("ui_colors");
        color = colors ? colors->find("background") : nullptr;
    }
    if (!color || !color->is_string()) return std::nullopt;
    const auto& hex = color->string_val;
    if ((hex.size() != 7 && hex.size() != 9) || hex[0] != '#') return std::nullopt;
    std::uint32_t rgba = 0;
    const char* end = hex.data() + hex.size();
    const auto parsed = std::from_chars(hex.data() + 1, end, rgba, 16);
    if (parsed.ec != std::errc{} || parsed.ptr != end) return std::nullopt;
    return hex.size() == 7 ? (rgba << 8u) | 0xffu : rgba;
}

}  // namespace nexus::app::engine::ui_layer_store
