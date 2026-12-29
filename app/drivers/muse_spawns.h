#pragma once

// A Muse AI's sub-agent spawn calls, as the Muse adapter reads them (adapters.cpp): which child a failed spawn plainly
// made, so it is no running child, and whether this host owes the AI the stuck line (models/MuseSpawns.tla). Ported
// from v1's drivers/rpc/nexus_rpc/backends.py MuseAgents._spawned and spawn_slots.py SpawnSlots (stuck, conflicted),
// main at e83970d9a (#2149).
//
// Aurora, 2026-12-21: after Muse resumed her session from an older checkpoint, its sub-agent id counter went back, and
// each spawn whose reused id collided with an owner Muse still held was admitted and then failed with Muse's
// admission conflict (kMuseAdmissionConflict). Each left its subagent item accepted, with no update and no end: a
// running child for ever (32 showed), and one of the root's slots held for good.
//
// Muse's stream gives no sure tie from a failed subagent_spawn call to its child's item: the item carries no call id.
// So each open call keeps the items first reported (item/started, a subagent's) while it was open whose agentPath is
// main/<its task_name>/<n>, and a call that fails stalls the one such item, when it still reads accepted or starting.
// A stalled child is hidden, not ended: the adapter still knows it, and leaves it out of the count it writes; a change
// of its controlStatus brings it back, and Muse sending its item again unchanged does not. A call is tied, and its
// failure stalls nothing, when it could take another call's child for its own: another call of its task_name is open,
// or a call of that name answered on this host may yet report its child's item late. The second is counted per name
// (owing): the calls of that name answered (or dropped at their turn's end) on this host, less the distinct
// main/<name>/<n> items first reported on it; a call makes at most one, so with the two equal no item of that name is
// still to come, and the entry goes. Two differences from v1, both deliberate and both held by the model: v1 tied
// calls of one turn only, so a child's item that came late in the next turn joined a later call of its name and its
// failure hid a healthy child (the third thing #2149's last read recorded; WMuseSpawnsCrossed); and v1 tied a call to
// every earlier call of its name in the turn, where this ties it only while an item of that name may still come, so a
// call after one answered with its own item is not tied, and an AI that spawns again after each conflict has each
// failed child hidden. This rests on Muse reporting a spawn's item before the call's answer, the order of its recorded
// successful spawn (fixtures/muse-1.4.25-subagent-wait.json); for a failed one that order is constructed, in v1's
// tests and these, never recorded. An item that comes after its call's answer is never hidden by it (the stall timer,
// another row's, stands for it), and its name stays tied until it comes.
//
// The stuck line: the first spawn on this host that fails with the conflict owes the AI one line (stop spawning, ask
// the person for a fresh session), which the session manager steers into a turn it has open (stuck_sent). It is said
// when Muse takes the steer (stuck_said); a turn that refuses it, having ended, leaves it owed to the next
// (stuck_refused), as v1's muse_say. Nothing else owes it. A new host has a new adapter, and so a new tracker: a line still owed is lost with its host.
//
// Nothing here does I/O, keeps time or writes a word the person or the AI sees.

#include "json.h"

#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

// A failed sub-agent tool call naming a child Muse no longer knows (v1 spawn_slots.MISSING): the child is gone,
// not ended. Reads target_missing as v1's _says_missing does: a whole value of the answer's JSON (its status, code or
// reason), never a part of one, or, with words (a failure's reason, which is Muse's own text), a word of a text that
// is no JSON. `child` takes the call's subagent_id. Only a failed non-spawn sub-agent tool call says anything: a spawn
// names no child of its own, and any other tool's output is the AI's own work.
bool muse_disowned_child(std::string_view method, const JsonValue& item, std::string* child);

// Muse's failure of a spawn it admitted and could not start (v1 spawn_slots.CONFLICT).
inline constexpr std::string_view kMuseAdmissionConflict =
    "owner attempt predecessor conflicts with the durable admission";

// Whether `item`, on `method`, is a subagent_spawn tool call that failed with Muse's admission conflict: read in its
// failureReason, else (none given) its visibleOutput. Only a failed spawn: an answer that succeeded may quote the words
// (a child's summary), and any other tool's output is the AI's own work, so neither says anything of the session.
bool muse_spawn_conflicted(std::string_view method, const JsonValue& item);

class MuseSpawns {
public:
    // Which calls are tied: Count is this driver; the others are the drivers before it, for the walk's faults
    // (models/MuseSpawns.tla Ties): Turn, v1's at #2149; Open, #2149's third round; None, its second.
    enum class Ties { Count, Turn, Open, None };
    enum class Stuck { No, Owed, Sent, Said };

    // The walk's faults (models/witnesses/WMuseSpawns*.cfg). Production uses the defaults.
    struct Faults {
        Ties ties = Ties::Count;
        bool every_conflict = false;  // owe the stuck line again at every such failure (WMuseSpawnsTwice)
        bool owed_at_start = false;   // owe it at the host's start, with no failure seen (WMuseSpawnsUnseen)
        bool said_when_written = false;  // said once written, whatever Muse answers (WMuseSpawnsUntaken)
    };

    // An open spawn call: its task name ("" when it gave none the driver can use: then it ties and stalls nothing),
    // and the items of its window, in the order first seen.
    struct Call {
        std::string task;
        std::set<std::string> items;
    };

    MuseSpawns() = default;
    explicit MuseSpawns(Faults faults);

    // A sub-agent item the adapter counts: `first`, the adapter's first sight of it on this host; `started`, it came
    // as a subagent's item/started (only then is it a spawn's item: it joins windows and is counted, as in v1);
    // `path`, its agentPath; `status`, its controlStatus ("" when it gave none). Returns whether the stalled set
    // changed.
    bool child_seen(const std::string& id, std::string_view path, bool first, bool started, std::string_view status);
    // A sub-agent item the adapter no longer counts. Returns whether it was stalled.
    bool child_gone(const std::string& id);
    // A child Muse disowned (muse_disowned_child): it leaves the counted holders for gone: hidden from the labels
    // and from the count (models/SpawnSlots.tla Disown; v1 spawn_slots.disowned drops it from both readouts).
    // Returns whether it was counted; a child never counted is no holder, so nothing is owed for it. A live sighting
    // (child_seen) holds it again, as v1 re-adds a holder on any non-ended item; only a new host clears gone (a new
    // tracker; the boot sweep closed every child, as v1's Restart after muse_sweep).
    bool disown(const std::string& id);
    bool is_gone(const std::string& id) const { return gone_.count(id) != 0; }
    // Any item that is no sub-agent's: a subagent_spawn tool call's start or answer. Returns whether the stalled set
    // changed.
    bool call_seen(std::string_view method, const JsonValue& item);
    // The turn's end (turn/completed): every open call is dropped, its task name pending; the turn's names forgotten.
    void turn_ended();

    bool is_stalled(const std::string& id) const { return stalled_.count(id) != 0; }

    Stuck stuck() const { return stuck_; }
    // The session manager wrote the owed line into a turn; then Muse's answer: taken (not said again on this host), or
    // refused (owed again).
    void stuck_sent();
    void stuck_said();
    void stuck_refused();

    const std::set<std::string>& waiting() const { return waiting_; }
    const std::set<std::string>& stalled() const { return stalled_; }
    const std::set<std::string>& gone() const { return gone_; }
    const std::map<std::string, Call>& calls() const { return calls_; }
    const std::set<std::string>& tied() const { return tied_; }
    const std::map<std::string, long>& owing() const { return owing_; }
    const std::set<std::string>& named() const { return named_; }

private:
    bool tie(const std::string& task) const;
    void owe(const std::string& task, long by);

    Faults faults_;
    std::map<std::string, std::string> status_;  // a counted item: its controlStatus as last read
    std::set<std::string> waiting_;              // counted items whose status is accepted or starting
    std::set<std::string> stalled_;              // counted items a failed call stalled
    std::set<std::string> gone_;                 // disowned items: hidden, counted nowhere (never shown; an end frees nothing)
    std::map<std::string, Call> calls_;          // open subagent_spawn calls, by item id
    std::set<std::string> tied_;                 // open calls whose failure stalls nothing
    std::map<std::string, long> owing_;          // task name: its calls answered less its items seen, when not 0
    std::set<std::string> named_;                // task names of this turn's calls, open or answered
    Stuck stuck_ = Stuck::No;
};

} // namespace nexus::app::drivers
