#pragma once

#include "app/tests/desktop_test_harness.h"

#include <charconv>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <system_error>

inline std::uint64_t day_id(nexus::app::test::Desktop &d, const std::string &seat) {
    const auto primary = d.window_sync()->get("roster", "primary:ai-" + seat);
    if (!primary)
        throw std::runtime_error("no primary session in the window roster for " + seat);
    const std::string value(primary->value.begin(), primary->value.end());
    std::uint64_t id = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), id);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || id == 0) {
        throw std::runtime_error("invalid primary session in the window roster for " + seat);
    }
    return id;
}

inline void day_submit(nexus::app::test::Desktop &d, const std::string &seat, const std::string &prompt, bool settle = true) {
    namespace ci = nexus::core::interface;
    using nexus::app::test::require;

    const auto sid = day_id(d, seat);
    auto tab = d.tab("ai-" + seat);
    if (tab.session_id != sid) {
        require(d.shell().select_session(tab.tab_id, sid, 0).is_ok(), "select the primary session");
        tab = d.tab("ai-" + seat);
    }
    d.select(tab);
    require(d.selected_session() == sid, "the primary session owns composer focus");

    const auto &initial = d.shell().draft_for_session(sid);
    require(initial.text.empty(), "day_submit needs an empty typed draft");
    const std::string held_before = initial.held_text;
    ci::Input text;
    text.kind = ci::InputKind::text;
    text.text = prompt;
    d.window().route_input(text);
    require(d.shell().draft_for_session(sid).text == prompt, "the selected composer received the prompt");

    const auto before = d.window_sync()->command_checkpoint_range().last_sequence;
    ci::Input enter;
    enter.kind = ci::InputKind::key_down;
    enter.key_sym = 13;
    d.window().route_input(enter);
    // An ordinary prompt can move into the held bubble on the first Enter. A
    // slash command can coexist with held text and must never release it here.
    const auto &first_press = d.shell().draft_for_session(sid);
    if (d.window_sync()->command_checkpoint_range().last_sequence == before && first_press.text.empty() &&
        !first_press.held_text.empty() && first_press.held_text != held_before) {
        d.window().route_input(enter);
    }
    const auto sent = d.window_sync()->command_checkpoint_range().last_sequence;
    const auto &submitted = d.shell().draft_for_session(sid);
    require(sent == before + 1 && submitted.text.empty(), "the window queued exactly one submission");
    const std::string held_after = submitted.held_text;
    require(d.window().flush_composer_checkpoint_for_test().ok(), "flush the submitted composer checkpoint");
    if (!settle)
        return;
    require(d.pump_until([&] { return d.window_sync()->acked_command_watermark() >= sent; }),
            "the server acknowledged the window submission");
    const auto &settled = d.shell().draft_for_session(sid);
    require(settled.text.empty() && settled.held_text == held_after, "the submission did not return to the composer");
}

inline std::string day_view(nexus::app::test::Desktop &d, std::uint64_t id) {
    const auto *transcript = d.transcript(id);
    if (!transcript)
        return {};
    std::string text;
    for (const auto &entry : transcript->rendered_entries()) {
        if (entry.text.empty())
            continue;
        if (!text.empty() && !entry.continues)
            text += '\n';
        text += entry.text;
    }
    return text;
}
