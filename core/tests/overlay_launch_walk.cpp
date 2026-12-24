// A seeded walk over the real OverlaySettingsWait and OverlayHotkeyHolder (window/overlay_launch.h), for
// core/models/CoreOverlayLaunchTrace.tla. The walk is the application, the clock and the other programs. A run is one
// launch; many short ones would each need a trace, so a seed is one, from its first tick to STEPS records.
//
// --faulty-losesold: the system gives nothing at a re-registration, though the old hotkey is free.
#include <set>
#include <string>
#include <vector>

#include "walk.h"
#include "window/overlay_launch.h"

namespace {

namespace win = nexus::core::window;
using Took = win::OverlayHotkeyHolder::Took;

const char* name(Took took) {
    switch (took) {
        case Took::launched: return "launched";
        case Took::refused_first: return "refused_first";
        case Took::changed: return "changed";
        case Took::kept: return "kept";
        case Took::same: return "same";
    }
    return "?";
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    walk::Random rng(args.seed);
    std::set<std::string> taken;
    for (const char* key : {"A", "B"}) if (rng.below(3) == 0) taken.insert(key);

    win::OverlaySettingsWait wait;
    win::OverlayHotkeyHolder holder;
    std::string registered;  // the system's record of nexus's hotkey
    std::string from = "none";
    bool asked = false, up = false;
    int kept = 0;
    std::vector<std::string> records;
    const auto record = [&](const std::string& op, const std::string& key, const char* did) {
        std::string others;
        for (const auto& each : taken) others += (others.empty() ? "\"" : ", \"") + each + "\"";
        records.push_back("[op |-> \"" + op + "\", key |-> \"" + key + "\", asked |-> " + walk::boolean(asked) + ", from |-> \"" +
                          from + "\", wanted |-> \"" + (holder.wanted().code.empty() ? "none" : holder.wanted().code) +
                          "\", held |-> \"" + (holder.held() ? registered : "none") + "\", taken |-> {" + others +
                          "}, did |-> \"" + did + "\"]");
    };
    const auto take = [&](const std::string& op, const std::string& key, const char* whose) {
        int asks = 0;
        const bool had = holder.held();
        const Took took = holder.take({key, 1}, [&](const win::OverlayHotkey& want) {
            registered.clear();
            const bool withheld = ++asks == 2 && args.faulty == "losesold";
            if (withheld || taken.count(want.code) != 0) return false;
            registered = want.code;
            return true;
        });
        if (from == "none") from = whose;
        kept += took == Took::kept && had;
        record(op, key, name(took));
    };
    record("init", "none", "nothing");

    double now = 100;
    while (records.size() < static_cast<std::size_t>(args.steps) + 1) {
        switch (rng.below(8)) {
            case 0:
                if (!wait.ask(now)) break;
                asked = true;
                record("ask", "none", "nothing");
                break;
            case 1:
            case 2: {
                now += rng.below(4);
                if (asked && !up && from == "none" && now >= 100 + win::OverlaySettingsWait::kSeconds) {
                    // The wait counts from the ask, whose time the walk does not know better than the code does.
                    if (!wait.fall_back(now, false)) break;
                    up = true;
                    record("timeup", "none", "nothing");
                    take("fallback", "A", "shipped");
                }
                break;
            }
            case 3:
                if (rng.below(6) == 0 && wait.fall_back(now, true)) take("gone", "A", "shipped");
                break;
            case 4:
            case 5:
                if (!asked || (from == "none" && rng.below(3) != 0)) break;
                wait.configured();
                take("settings", rng.below(2) == 0 ? "A" : "B", "window");
                break;
            default: {
                const std::string key = rng.below(2) == 0 ? "A" : "B";
                if (taken.erase(key) == 0) {
                    if (holder.held() && registered == key) break;
                    taken.insert(key);
                }
                record("others", key, "nothing");
                break;
            }
        }
    }
    if (from == "none" || kept == 0) {
        std::fprintf(stderr, "overlay_launch_walk: seed %u never came by settings, or had no hotkey through a refused change\n", args.seed);
        return 1;
    }
    return walk::write(args.out, "CoreOverlayLaunchTraceData", records, "") ? 0 : 1;
}
