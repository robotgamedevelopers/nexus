#pragma once

#include "types.h"

#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::bus {

struct WakeScheduleSpec {
    std::uint64_t due_at_ms = 0;
    std::uint64_t every_ms = 0;
};

Status parse_wake_schedule(std::string_view at, std::string_view in, std::string_view every,
                           std::string_view key, std::uint64_t now_ms, WakeScheduleSpec& out);

ScheduleReceipt schedule_wake(BusState& state, const ScheduleRequest& req, std::uint64_t now_ms,
                              BusFault fault = BusFault::None);
Status cancel_wake(BusState& state, std::string_view actor_ai, std::string_view wake_id, std::string& summary_out);
std::vector<ScheduledWake> collect_due_wakes(const BusState& state, std::uint64_t now_ms);
std::uint64_t waiting_until_ms(const BusState& state, std::string_view ai_name);
// The board's disk floor: empty when a note may be posted on a volume with free_bytes of total_bytes free, else the
// refusal, naming the free space and what to do. Under kBoardFreeFloorPercent is refused; total 0 (unknown) is not.
// Pure: BusOptions::disk_space measures the disk.
std::string board_disk_refusal(std::uint64_t free_bytes, std::uint64_t total_bytes);
std::string format_scheduled_list(const BusState& state, std::string_view ai_name, std::uint64_t caller_session = 0);

// Board operations (put on, take off; atomic single-winner CAS via BusEngine).
bool board_can_see(const BoardNote& note, std::string_view ai_name);
bool board_can_take(const BoardNote& note, std::string_view ai_name);
BoardPostReceipt post_board_note(BusState& state, const BoardPostRequest& req, std::uint64_t now_ms);
Status read_board_note(const BusState& state, std::string_view ai_name, std::string_view note_id,
                       BoardNote& out, std::string& formatted_out);
BoardTakeReceipt take_board_note(BusState& state, std::string_view ai_name, std::string_view note_id,
                                 std::uint64_t now_ms);
void drop_old_taken_notes(BusState& state, std::uint64_t now_ms);
std::vector<BoardNote> list_visible_board_notes(const BusState& state, std::string_view ai_name, bool include_taken);
std::string format_board_text(const BusState& state, std::string_view ai_name, bool include_taken);

} // namespace nexus::app::bus
