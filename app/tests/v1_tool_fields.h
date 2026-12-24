#pragma once

// Every field v1.0.80 gave a tool is taken by v2, and by the code that acts on it. A row is one field with a call it
// matters to. The call is made three ways: with the field, without it, and with a field nobody has in its place. The
// three answers must differ: the first from the last, or the field is refused as unknown; from the second, or it is
// dropped on the way. A value the handler refuses will do: it is the handler that refuses it, by name.
#include "app/broker/json.h"

#include <cstdio>
#include <fstream>
#include <functional>
#include <iterator>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::test {

struct ToolField {
    const char* tool;
    const char* field;
    const char* call;   // the other arguments, a JSON object
    const char* value;  // the field's, JSON
    bool changes = true;  // false: the handler is another row's and answers alike; only that the field is known is checked
};

// The fields v1's schema has and this one lacks, or has with another type: "slots minutes ".
inline std::string fields_missing(const broker::JsonValue& schema, const broker::JsonValue& v1) {
    std::string missing;
    const broker::JsonValue* want = v1.find("properties");
    const broker::JsonValue* have = schema.find("properties");
    if (want == nullptr) return missing;
    for (const auto& field : want->object_val) {
        std::string type, ours;
        (void)field.second.get_string("type", type);
        const broker::JsonValue* mine = have != nullptr ? have->find(field.first) : nullptr;
        if (mine == nullptr || !mine->get_string("type", ours) || ours != type) missing += field.first + " ";
    }
    return missing;
}

inline std::string with_field(const char* call, const std::string& field, const char* value) {
    const std::string base(call);
    return base.substr(0, base.size() - 1) + (base == "{}" ? "" : ",") + "\"" + field + "\":" + value + "}";
}

// `ask` answers one call, numbers and ids left out. Returns how many rows failed; every failure is on stderr.
inline int check_tool_fields(const std::string& v1_tools_json, const std::vector<ToolField>& rows,
                             const std::vector<std::string>& tools,
                             const std::function<std::string(const std::string&, const std::string&)>& ask) {
    int failed = 0;
    const auto fail = [&failed](const std::string& what) {
        std::fprintf(stderr, "v1 tool fields: %s\n", what.c_str());
        ++failed;
    };
    std::set<std::pair<std::string, std::string>> covered;
    for (const ToolField& r : rows) {
        covered.insert({r.tool, r.field});
        const std::string given = ask(r.tool, with_field(r.call, r.field, r.value));
        const std::string unknown = ask(r.tool, with_field(r.call, "zz_no_such_field", r.value));
        const std::string without = r.changes ? ask(r.tool, r.call) : std::string();
        const std::string what = std::string(r.tool) + "." + r.field;
        if (given == unknown) fail(what + " is refused as a field nobody has: " + given.substr(0, 200));
        if (r.changes && given == without) fail(what + " changes nothing: " + given.substr(0, 200));
    }
    std::ifstream in(v1_tools_json, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    broker::JsonValue doc;
    std::string why;
    if (!broker::parse_json(text, doc, why)) {
        fail("v1's tools.json: " + why);
        return failed;
    }
    for (const std::string& tool : tools) {
        const broker::JsonValue* spec = doc.find(tool);
        const broker::JsonValue* schema = spec != nullptr ? spec->find("inputSchema") : nullptr;
        const broker::JsonValue* props = schema != nullptr ? schema->find("properties") : nullptr;
        if (props == nullptr) {
            fail(tool + " has no fields in v1's list");
            continue;
        }
        for (const auto& field : props->object_val) {
            if (covered.count({tool, field.first}) == 0) fail(tool + "." + field.first + " has no row");
        }
    }
    return failed;
}

}  // namespace nexus::app::test
