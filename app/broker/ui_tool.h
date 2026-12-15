// nexus application, layer A7: nexus_ui, ported from v1 (src/server/ui_call.{h,cpp}, #1000-era "nexus_ui: the person's
// UI layer by talking with an AI, on every harness"; AGENTS.md "Changing the UI by talking to an AI").
//
// An AI changes how the person's window looks by talking with them, and the change is live at the window's next frame
// (Glenn, 2026-11-30: "We need to be able to customize just by talking to AIs, and this customization goes live right
// away."; 2026-12-05: "Configuration is not done by UI, or by slash commands, but by talking with your AI."). The broker
// answers the call on the person's own layer, never the shipped defaults, through a UiLayerHost: each change is checked
// by the window's own validator before it is kept, logged with who asked, which AI and when, and undoable; a locked rule
// (AGENTS.md) is readable and refused with the rule named. With no host this program has no window, and the call is
// refused saying so, as v1 did.
//
// The verbs and their words are v1's: show [key], history, set key value, unset key, undo; a change needs `who`, the
// person who asked; `value` is JSON when it parses as JSON, else the bare word as a string. The AI is the server-bound
// caller, never an argument.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "app/broker/json.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

// Where the call lands, said in every answer so the AI can tell the person which window changed: the machine's name and
// the layer's place on it (v1: the client home, ~/.nexus/client).
struct UiPlace {
    std::string host;
    std::string where;
};

// The layer the call is answered on. `request` is v1's uiLayerCall JSON:
//   {"verb":"show","key":"transcript_style.hide_mode"}  (key optional: every setting)
//   {"verb":"history"}
//   {"verb":"set","key":K,"value":V,"who":W,"ai":A,"time":T}, {"verb":"unset","key":K,...}, {"verb":"undo",...}
// and the answer is JSON: {"ok":true,...} or {"ok":false,"why":"..."}. A refused change keeps nothing.
class UiLayerHost {
public:
    virtual ~UiLayerHost() = default;
    virtual UiPlace place() const = 0;
    virtual std::string call(const std::string& request_json) = 0;
};

// One nexus_ui call from the server-bound `caller` at UTC time `time` (2026-12-05T12:00:00Z). `host` null: no window.
BrokerInfraResult handle_ui(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                            UiLayerHost* host, const std::string& time);

// UTC now as v1 wrote it in the layer's log, 2026-12-05T12:00:00Z.
std::string utc_now_iso8601();

// v2's layer: the v1 request answered with the window's own Starlark validator, game/views/theme.star apply_layer_op
// (its locked list, root keys and merged-theme checks), over the layer and history `load` reads; `save` is called only
// when the validator takes a change, with the whole new layer and history. History entries are theme.star's, with v1's
// "who", "ai" and "time" added, so undo stays theme.star's own.
class ThemeStarUiLayer final : public UiLayerHost {
public:
    // Runs `fn` of theme.star with `args_json` (a JSON array); false with `error` when the call itself failed.
    using StarCall = std::function<bool(const std::string& fn, const std::string& args_json, std::string& result_json,
                                        std::string& error)>;
    // The layer (a JSON object) and history (a JSON array); empty strings for none yet.
    using Load = std::function<bool(std::string& layer_json, std::string& history_json, std::string& error)>;
    using Save = std::function<bool(const std::string& layer_json, const std::string& history_json, std::string& error)>;
    using WallMsFn = std::function<std::uint64_t()>;

    ThemeStarUiLayer(UiPlace place, StarCall star, Load load, Save save, WallMsFn wall_ms = {});

    UiPlace place() const override { return place_; }
    std::string call(const std::string& request_json) override;

private:
    UiPlace place_;
    StarCall star_;
    Load load_;
    Save save_;
    WallMsFn wall_ms_;
};

}  // namespace nexus::app::broker
