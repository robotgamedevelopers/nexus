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
#include <mutex>
#include <string>
#include <utility>
#include <vector>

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

// Decode the versioned UI layer document. A missing document has empty settings. Dashboard scripts and styles
// can only come from the trusted client profile.
bool decode_ui_layer(const std::string& text, bool exists, JsonValue& settings, std::string& why);

// v2's layer: v1's layer (policy/native/src/ui_layer.rs, lib.rs ui_call) answered over the store, with the window's own
// Starlark rules (scripts/views/window_settings.star) as the validator. The layer and its log are kept as v1 kept them, as text:
// the layer document {"settings":{...},"version":1} (pretty, keys sorted) and the log one compact JSON line per change
// (n, time, who, ai, verb, key, before, after, undoes), so a migrated v1 layer and log are read as they are. Each change
// is planned as v1 planned it (undo takes back the last set or unset still in effect and is itself logged), refused when
// check_locked names the key locked, or window_applies says the window has nothing that reads it yet, checked with
// check_layer over the whole candidate layer, and only then saved. Answers are v1's JSON, keys sorted, numbers in their shortest round-trip form.
class ThemeStarUiLayer final : public UiLayerHost {
public:
    // Runs `fn` of window_settings.star with `args_json` (a JSON array); false with `error` when the call itself failed.
    using StarCall = std::function<bool(const std::string& fn, const std::string& args_json, std::string& result_json,
                                        std::string& error)>;
    // The layer document's text and the log's text; `*_exists` false when there is none yet (v1: no file).
    using Load = std::function<bool(std::string& layer_text, bool& layer_exists, std::string& history_text,
                                    bool& history_exists, std::string& error)>;
    // Called only when a change is taken: the whole new layer document and the whole log with its new line.
    using Save = std::function<bool(const std::string& layer_text, const std::string& history_text, std::string& error)>;

    ThemeStarUiLayer(UiPlace place, StarCall star, Load load, Save save);

    UiPlace place() const override { return place_; }
    std::string call(const std::string& request_json) override;

private:
    std::mutex call_mutex_;
    UiPlace place_;
    StarCall star_;
    Load load_;
    Save save_;
};

// The root keys theme.star's ALLOWED_ROOT_KEYS lets a layer set, and its LOCKED_KEYS with their reasons, as theme.star
// has them (theme.star has no function that returns them; app_ui_tool_test fails when these drift from it).
const std::vector<std::string>& theme_star_settable_roots();
const std::vector<std::pair<std::string, std::string>>& theme_star_locked_rules();

// JSON as v1 (serde_json) writes it: object keys sorted, numbers in their shortest round-trip form; compact, or pretty
// with two spaces.
std::string ui_json(const JsonValue& value, bool pretty = false);

}  // namespace nexus::app::broker
