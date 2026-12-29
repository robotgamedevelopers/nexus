// nexus application, layer A7: nexus_child_batch's MCP schema.
#pragma once

#include <stdexcept>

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

}  // namespace nexus::app::broker
