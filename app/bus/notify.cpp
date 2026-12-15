#include "notify.h"

#include "presence.h"

#include <algorithm>
#include <iterator>
#include <set>

namespace nexus::app::bus {

namespace {

constexpr std::size_t kKinds = static_cast<std::size_t>(NoteKind::Count);

// What carry_notify_kinds leaves of one AI's kept names.
std::set<std::string> carried(const std::set<std::string>& kept) {
    std::set<std::string> out = kept;
    out.erase("human");
    if (out.erase(kind_name(NoteKind::Stopped)) > 0) {
        out.insert(kind_name(NoteKind::TurnEnded));
        out.insert(kind_name(NoteKind::SessionBroke));
        out.insert(kind_name(NoteKind::OffDuty));
    }
    return out;
}

KindsOff bits_of(const std::set<std::string>& names) {
    KindsOff off = 0;
    for (const auto& n : names) {
        if (const auto k = kind_named(n)) off |= bit(*k);
    }
    return off;
}

std::string trim(std::string_view s) {
    const auto first = s.find_first_not_of(' ');
    if (first == std::string_view::npos) return {};
    const auto last = s.find_last_not_of(' ');
    return std::string(s.substr(first, last - first + 1));
}

std::string shown(KindsOff off) {
    std::string on_list, off_list;
    for (std::size_t i = 0; i < kKinds; ++i) {
        const auto k = static_cast<NoteKind>(i);
        std::string& list = (off & bit(k)) != 0 ? off_list : on_list;
        list += std::string(list.empty() ? "" : ", ") + kind_name(k);
    }
    return "Friend notes you get: " + (on_list.empty() ? std::string("none") : on_list) + ".\nOff: " +
           (off_list.empty() ? std::string("none") : off_list) + ".";
}

} // namespace

std::string notify_kind_list() {
    std::string out;
    for (std::size_t i = 0; i < kKinds; ++i) out += std::string(i ? ", " : "") + kind_name(static_cast<NoteKind>(i));
    return out;
}

KindsOff notify_off(const BusState& state, std::string_view ai) {
    const auto it = state.notify_off.find(ascii_lower(ai));
    if (it == state.notify_off.end()) return 0;
    return bits_of(state.notify_carried ? it->second : carried(it->second));
}

bool carry_notify_kinds(BusState& state) {
    if (state.notify_carried) return false;
    for (auto it = state.notify_off.begin(); it != state.notify_off.end();) {
        it->second = carried(it->second);
        it = it->second.empty() ? state.notify_off.erase(it) : std::next(it);
    }
    state.notify_carried = true;
    return true;
}

NotifyAnswer notify_apply(BusState& state, std::string_view ai, std::string_view action) {
    NotifyAnswer ans;
    const std::string who = ascii_lower(ai);
    const std::string act = trim(action);
    if (act == "notify") {
        ans.off = notify_off(state, who);
        ans.text = shown(ans.off);
        return ans;
    }
    const bool on = act.rfind("notify on ", 0) == 0;
    const bool off = act.rfind("notify off ", 0) == 0;
    if (who.empty() || (!on && !off)) {
        ans.refused = true;
        ans.off = notify_off(state, who);
        ans.text = "notify takes: notify, notify on <kinds>, or notify off <kinds> (comma separated). The kinds: " +
                   notify_kind_list() + ".";
        return ans;
    }
    const std::string list = act.substr(on ? 10 : 11);
    KindsOff named = 0;
    for (std::size_t at = 0; at <= list.size();) {
        const std::size_t comma = std::min(list.find(',', at), list.size());
        const std::string kind = trim(std::string_view(list).substr(at, comma - at));
        const auto k = kind_named(kind);
        if (!k) {
            ans.refused = true;
            ans.off = notify_off(state, who);
            ans.text = "No kind named \"" + kind + "\". The kinds: " + notify_kind_list() + ".";
            return ans;
        }
        named |= bit(*k);
        at = comma + 1;
    }
    ans.changed = carry_notify_kinds(state);
    const KindsOff was = notify_off(state, who);
    const KindsOff next = on ? (was & ~named) : (was | named);
    if (next != was) {
        std::set<std::string> names;
        for (std::size_t i = 0; i < kKinds; ++i) {
            const auto k = static_cast<NoteKind>(i);
            if ((next & bit(k)) != 0) names.insert(kind_name(k));
        }
        if (names.empty()) state.notify_off.erase(who);
        else state.notify_off[who] = std::move(names);
        ans.changed = true;
    }
    ans.off = next;
    ans.text = shown(next);
    return ans;
}

} // namespace nexus::app::bus
