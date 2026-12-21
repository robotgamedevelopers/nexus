// Bridge the broker's session directory to the server's A2 session records.
#pragma once

#include "app/broker/session_directory.h"
#include "app/store/store.h"
#include "app/sync/prompt_outbox.h"
#include "app/sync/session_cursor.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::broker {

inline std::pair<bool, std::string> store_session_directory(
    store::Store& store, const std::vector<std::string>& ais,
    const CallerContext& caller, const JsonValue& args) {
    if (!caller.is_valid() || std::find(ais.begin(), ais.end(), caller.ai_name) == ais.end())
        return {false, "Invalid session caller."};
    SessionDirectory directory;
    directory.ais = ais;
    auto tx = store.begin();
    const auto source = tx->get(sync::kKindSessionCursor, caller.session_id);
    sync::SessionCursorRecord bound;
    if (!source || !sync::decode_session_cursor_record(source->value, bound) ||
        !bound.session_id || std::to_string(bound.session_id) != caller.session_id || bound.ai != caller.ai_name)
        return {false, "Invalid session caller."};
    const auto* action = args.find("action");
    const bool naming = action && action->is_string() && action->string_val == "name";

    // A rename needs only the caller. Keep both versions so a concurrent close,
    // ownership change or second rename cannot race the broker's validation.
    std::uint64_t cursor_version = 0, name_version = 0;
    std::string prior;
    auto load = [&](const store::Record& record) {
        sync::SessionCursorRecord cursor;
        if (!sync::decode_session_cursor_record(record.value, cursor) ||
            !cursor.session_id || record.key != std::to_string(cursor.session_id)) return;
        if (std::find(ais.begin(), ais.end(), cursor.ai) == ais.end()) return;
        const auto& key = record.key;
        DirectorySession row;
        row.id = cursor.session_id;
        row.ai = cursor.ai;
        const auto name = tx->get(sync::kKindSessionName, key);
        if (name) row.name.assign(name->value.begin(), name->value.end());
        if (naming) {
            cursor_version = record.version;
            name_version = name ? name->version : 0;
            prior = row.name;
            directory.sessions.push_back(std::move(row));
            return;
        }

        if (const auto agents = tx->get(sync::kKindSessionAgents, key)) {
            sync::SessionAgentsRecord decoded;
            if (sync::decode_session_agents_record(agents->value, decoded) && decoded.session_id == row.id) {
                row.model = std::move(decoded.parent_model);
                row.effort = std::move(decoded.parent_effort);
            }
        }
        if (row.model.empty()) {
            if (const auto meter = tx->get(sync::kKindSessionMeter, key)) {
                sync::SessionMeter decoded;
                if (sync::decode_session_meter_record(meter->value, decoded) && decoded.session_id == row.id)
                    row.model = std::move(decoded.model);
            }
        }
        // A2 has no harness title. The meter harness field identifies a provider.
        if (row.name.empty()) {
            if (const auto transcript = tx->get(sync::kKindSessionTranscript, key)) {
                std::uint64_t id = 0, turn = 0;
                std::vector<sync::SyncedTranscriptEntry> entries;
                if (sync::decode_synced_transcript(transcript->value, id, turn, entries) && id == row.id) {
                    for (const auto& entry : entries) {
                        if (entry.kind != sync::SyncedTranscriptKind::Person || entry.peer) continue;
                        auto title = session_directory_detail::short_name(entry.text);
                        if (!title.empty() && title.front() != '/') {
                            row.prompt_name = std::move(title);
                            break;
                        }
                    }
                }
            }
        }
        directory.sessions.push_back(std::move(row));
    };
    if (naming) {
        load(*source);
    } else {
        for (const auto& cursor : tx->list(sync::kKindSessionCursor)) load(cursor);
    }

    auto result = session_directory_action(directory, caller, args);
    if (!result.first || !naming) return result;
    if (directory.sessions.size() != 1 || directory.sessions.front().ai != caller.ai_name ||
        std::to_string(directory.sessions.front().id) != caller.session_id)
        return {false, "The calling session is unavailable."};
    const auto& updated = directory.sessions.front().name;
    if (updated == prior) return result;
    auto status = tx->expect_version(sync::kKindSessionCursor, caller.session_id, cursor_version);
    if (status.is_ok())
        status = tx->put_if_version(sync::kKindSessionName, caller.session_id,
                                    store::Bytes(updated.begin(), updated.end()), name_version);
    if (status.is_ok()) status = tx->commit();
    if (!status.is_ok()) return {false, "The name was not kept. Please retry."};
    return result;
}

}  // namespace nexus::app::broker
