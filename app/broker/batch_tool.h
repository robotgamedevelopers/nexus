// nexus application, layer A7: nexus_child_batch's MCP schema.
#pragma once

#include <stdexcept>
#include <string_view>

#include "app/broker/mcp_server.h"

namespace nexus::app::broker {

inline ToolSpec child_batch_tool_spec() {
    // v1 #2128 removed the 256-task submission cap. Its older tools.json and the 1.0.73 fixture
    // still advertise maxItems. Only concurrency is limited, so clients must be able to submit a queue.
    ToolSpec spec{
        "nexus_child_batch",
        "Dispatch and track a flat batch of Grok nexus-worker child sessions (depth 1) with automatic refill, "
        "per-child status, preserved results, and cancel.",
        {},
    };
    constexpr auto schema = R"({
      "type": "object",
      "properties": {
        "action": {
          "type": "string",
          "enum": ["submit", "status", "wait", "results", "cancel"]
        },
        "tasks": {
          "type": "array",
          "items": {
            "type": "object",
            "properties": {
              "id": {"type": "string", "maxLength": 128},
              "label": {"type": "string", "maxLength": 120},
              "prompt": {"type": "string", "maxLength": 64000},
              "host": {"type": "string", "maxLength": 64},
              "model": {"type": "string", "maxLength": 80},
              "effort": {"type": "string", "maxLength": 16}
            },
            "required": ["prompt"],
            "additionalProperties": false
          }
        },
        "batch_id": {"type": "string", "maxLength": 64},
        "task_id": {"type": "string", "maxLength": 128},
        "limit": {"type": "integer", "minimum": 1, "maximum": 1024},
        "timeoutSeconds": {"type": "number", "minimum": 1},
        "all": {"type": "boolean"},
        "includeResults": {"type": "boolean"}
      },
      "required": ["action"],
      "additionalProperties": false
    })";
    std::string why;
    if (!parse_json(schema, spec.input_schema, why)) {
        throw std::logic_error("Invalid nexus_child_batch input schema: " + why);
    }
    return spec;
}

// Help only, beside it: a Grok that writes this for nexus_bus_status is told the real one. A call of a tool that is not
// there would be refused, and Grok cancels running children on a refused call (v1 project_tools.py:1247-1252).
inline constexpr std::string_view kBoardHelp = "nexus_board";
inline ToolSpec board_help_tool_spec() {
    ToolSpec spec{std::string(kBoardHelp), "Help only. Use nexus_bus_status for boards.", JsonValue::make_object()};
    std::string why;
    (void)parse_json(R"({"type":"object","properties":{}})", spec.input_schema, why);
    return spec;
}

}  // namespace nexus::app::broker
