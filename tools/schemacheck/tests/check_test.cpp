// Unit tests of schemacheck. No clock, socket, or network: files are local, patterns are data.
#include "check.h"
#include "json_value.h"
#include "re2_syntax.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

int failures = 0;

void fail(const char* file, int line, const std::string& message) {
    std::fprintf(stderr, "%s:%d: %s\n", file, line, message.c_str());
    ++failures;
}

#define CHECK(cond)                                                                     \
    do {                                                                                \
        if (!(cond)) fail(__FILE__, __LINE__, std::string("CHECK failed: ") + #cond); \
    } while (0)

const char* kLookahead =
    R"json(^(?!(?:run|worker|dash)(?: |$))[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$)json";

nexus::schemacheck::Tool tool(std::string source, std::string name, std::string schema) {
    nexus::schemacheck::Tool out;
    out.source = std::move(source);
    out.listing = "l";
    out.name = std::move(name);
    out.input_schema = std::move(schema);
    return out;
}

std::string quoteJson(const std::string& text) {
    std::string out = "\"";
    for (unsigned char c : text) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            default: out.push_back(static_cast<char>(c)); break;
        }
    }
    out.push_back('"');
    return out;
}

std::string sprintSchema(const std::string& pattern) {
    return std::string(
               R"json({"type":"object","properties":{"action":{"type":"string","pattern":)json") +
           quoteJson(pattern) +
           R"json(},"args":{"type":"array","items":{"type":"string"},"maxItems":64}},"required":["action"],"additionalProperties":false})json";
}

void oneProblem(const std::vector<std::string>& problems, const std::vector<std::string>& want) {
    if (problems.empty()) {
        fail(__FILE__, __LINE__, "no problem found");
        return;
    }
    std::string all;
    for (const std::string& problem : problems) {
        if (!all.empty()) all.push_back('\n');
        all += problem;
    }
    for (const std::string& needle : want) {
        if (all.find(needle) == std::string::npos) {
            fail(__FILE__, __LINE__, "problems do not name " + needle + "\n" + all);
        }
    }
}

void testEmma() {
    const auto problems = nexus::schemacheck::checkTools({tool("rpc", "nexus_sprint", sprintSchema(kLookahead))});
    oneProblem(problems, {"rpc nexus_sprint", "/properties/action/pattern", "RE2", "(?!"});
    oneProblem(problems, {"Go MCP SDK"});
}

void testFixed() {
    const auto problems = nexus::schemacheck::checkTools(
        {tool("rpc", "nexus_sprint",
              sprintSchema(R"json(^[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$)json"))});
    if (!problems.empty()) {
        std::string all;
        for (const auto& problem : problems) all += problem + "\n";
        fail(__FILE__, __LINE__, "refused:\n" + all);
    }
}

void testRe2() {
    const char* bad[] = {
        "(?<=a)b", "(?<!a)b", "(?>a+)b", "(a)\\1", "a++b", "(?=a)",
        "{2}", "{1,2}", "{1001}", "a|{2}", "(?i)*", "(?i-)", "(?-)", "(?--i)",
        "\\\xc3\xa9", ("a\\\xc3\xa9" "b"), "[\\\xc3\xa9]", "\\x\xc3\xa9", "\\x4\xc3\xa9", "(?\xc3\xa9)",
        "[\\b]", "[\\1]", "[\\2]", "[\\7]", "\\1", "\\7",
        "\\Q\\E*", "\\Q\\E+", "\\Q\\E?", "\\Q\\E{2}",
        "a{1,999999}", "((a{0}){600}){2}", "[a-\\w]", "[a-\\p{L}]",
        "[[::]]", "[[:foo:]]", "\\p{Old_Hungarian}", "\\p{^}", "(?P<>a)",
    };
    for (const char* pattern : bad) {
        if (nexus::schemacheck::re2Refusal(pattern).empty()) fail(__FILE__, __LINE__, std::string("RE2 took ") + pattern);
    }
    const char* good[] = {
        R"json(^\d+-\d+$)json", R"json(^[A-Za-z0-9._-]{1,64}$)json", "(?i)abc", "^(?:a|b)$",
        R"json((?P<verb>[a-z]+))json", R"json(\p{Ll})json", "{", "{foo}", "(?i-m:a)", "(?i-i)",
        "\xc3\xa9", "[\\w-.]", "[\\d-z]", "[[:alpha:]-z]", "[\\p{L}-z]",
        "\\p{Thai}", "\\p{^Greek}", "\\P{^Greek}", "\\p{Lowercase_Letter}", "\\p{lowercase-letter}",
        "\\p{ASCII}", "\\p{Assigned}", "\\p{Any}", "\\p{LC}", "\\pl",
        "x(?i)*", "a*(?i)*", "a\\Q\\E*", "\\Qa\\E*", "\\Qab\\E*",
        "(?)", "\\12", "[\\12]", "(?P<1a>x)", "(?<1a>x)",
        "\\x{0000041}", "\\x{0000000041}", "a{01}{2}", "((a{600}){0}){2}",
    };
    for (const char* pattern : good) {
        const std::string why = nexus::schemacheck::re2Refusal(pattern);
        if (!why.empty()) fail(__FILE__, __LINE__, std::string("RE2 refused ") + pattern + ": " + why);
    }
}

void testPatternProperties() {
    const auto problems = nexus::schemacheck::checkSchema(
        "rpc", R"json({"type":"object","patternProperties":{"(?!x)":{"type":"string"}}})json");
    oneProblem(problems, {R"json(/patternProperties "(?!x)": Go's regexp (RE2) refuses it)json"});
}

void testPropertyNamedPattern() {
    const auto problems = nexus::schemacheck::checkSchema(
        "rpc",
        R"json({"type":"object","properties":{"pattern":{"type":"string","description":"(?!not a pattern)"}},"required":["pattern"]})json");
    if (!problems.empty()) {
        std::string all;
        for (const auto& problem : problems) all += problem + "\n";
        fail(__FILE__, __LINE__, "refused:\n" + all);
    }
}

void testMeta() {
    const char* schemas[] = {
        R"json({"type":"object","required":"action"})json",
        R"json({"type":"object","properties":{"a":{"type":"strng"}}})json",
        R"json({"type":"object","properties":{"a":{"minLength":-1}}})json",
        R"json({"type":"object","properties":{"a":{"enum":"not-array"}}})json",
    };
    for (const char* schema : schemas) {
        oneProblem(nexus::schemacheck::checkSchema("rpc", schema), {"2020-12 metaschema"});
    }
    const char* good_enums[] = {
        R"json({"type":"object","properties":{"a":{"type":"string","enum":[]}}})json",
        R"json({"type":"object","properties":{"a":{"type":"string","enum":["x","x"]}}})json",
        R"json({"type":"object","properties":{"a":{"type":"integer","enum":[1,1]}}})json",
    };
    for (const char* schema : good_enums) {
        const auto problems = nexus::schemacheck::checkSchema("rpc", schema);
        if (!problems.empty()) {
            std::string all;
            for (const auto& problem : problems) all += problem + "\n";
            fail(__FILE__, __LINE__, "2020-12 enum refused:\n" + all);
        }
    }
}

void testSubset() {
    oneProblem(nexus::schemacheck::checkSchema(
                   "rpc", R"json({"type":"object","properties":{"a":{"anyOf":[{"type":"string"}]}}})json"),
               {"/properties/a/anyOf: keyword \"anyOf\""});
    const char* draft =
        R"json({"type":"object","$schema":"http://json-schema.org/draft-07/schema#","properties":{"m":{"type":"object","propertyNames":{"type":"string"}}}})json";
    const auto claude = nexus::schemacheck::checkSchema("claude", draft);
    if (!claude.empty()) {
        std::string all;
        for (const auto& problem : claude) all += problem + "\n";
        fail(__FILE__, __LINE__, "claude refused:\n" + all);
    }
    oneProblem(nexus::schemacheck::checkSchema("rpc", draft), {"keyword \"$schema\"", "keyword \"propertyNames\""});
}

void testShape() {
    oneProblem(nexus::schemacheck::checkSchema("rpc", R"json({"type":"string"})json"), {"not \"object\""});
    oneProblem(nexus::schemacheck::checkSchema("rpc", R"json({"type":"object","properties":{},"required":["x"]})json"),
               {"\"x\" is not among its properties"});
    oneProblem(nexus::schemacheck::checkTools({tool("rpc", "nexus sprint", R"json({"type":"object"})json")}), {"name"});
    oneProblem(nexus::schemacheck::checkTools({tool("rpc", std::string(47, 'a'), R"json({"type":"object"})json")}),
               {"name"});
    oneProblem(nexus::schemacheck::checkTools({tool("rpc", "a", R"json({"type":"object"})json"),
                                               tool("rpc", "a", R"json({"type":"object"})json")}),
               {"listed twice"});
    oneProblem(nexus::schemacheck::checkTools({tool("grok", "a", R"json({"type":"object"})json")}), {"source \"grok\""});
}

void writeFile(const std::string& path, const std::string& body) {
    std::ofstream out(path, std::ios::binary);
    out << body;
    CHECK(out.good());
}

void testRun() {
    char tmpl[] = "/tmp/schemacheck-XXXXXX";
    if (mkdtemp(tmpl) == nullptr) {
        fail(__FILE__, __LINE__, "mkdtemp failed");
        return;
    }
    const std::string dir = tmpl;
    const std::string good = dir + "/good.json";
    const std::string bad = dir + "/bad.json";
    const std::string empty = dir + "/empty.json";
    auto dump = [](const nexus::schemacheck::Tool& item) {
        return std::string("{\"tools\":[") + "{\"source\":\"" + item.source + "\",\"listing\":\"" + item.listing +
               "\",\"name\":\"" + item.name + "\",\"inputSchema\":" + item.input_schema + "}]}\n";
    };
    writeFile(good, dump(tool("rpc", "nexus_sprint", sprintSchema(R"json(^[a-z]+$)json"))));
    writeFile(bad, dump(tool("rpc", "nexus_sprint", sprintSchema(kLookahead))));
    writeFile(empty, "{\"tools\":[]}\n");
    std::string out;
    std::string err;
    CHECK(nexus::schemacheck::run({good}, out, err) == 0);
    err.clear();
    CHECK(nexus::schemacheck::run({good, bad}, out, err) == 1);
    CHECK(err.find("RE2") != std::string::npos);
    err.clear();
    CHECK(nexus::schemacheck::run({empty}, out, err) == 2);
    CHECK(err.find("empty") != std::string::npos);
    err.clear();
    CHECK(nexus::schemacheck::run({}, out, err) == 2);
    std::remove(good.c_str());
    std::remove(bad.c_str());
    std::remove(empty.c_str());
    rmdir(dir.c_str());
}

void testRealSchemas() {
#ifdef NEXUS_REPO_ROOT
    const std::string path = std::string(NEXUS_REPO_ROOT) + "/drivers/rpc/nexus_rpc/tools.json";
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        fail(__FILE__, __LINE__, "cannot read " + path);
        return;
    }
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    nexus::schemacheck::Json root;
    std::string error;
    if (!nexus::schemacheck::parseJson(data, root, error)) {
        fail(__FILE__, __LINE__, error);
        return;
    }
    CHECK(root.kind == nexus::schemacheck::JsonKind::Object);
    for (const auto& entry : root.object) {
        const nexus::schemacheck::Json* schema = entry.second.field("inputSchema");
        if (schema == nullptr) {
            fail(__FILE__, __LINE__, entry.first + " has no inputSchema");
            continue;
        }
        const auto problems = nexus::schemacheck::checkSchema("rpc", schema->raw);
        if (!problems.empty()) {
            std::string all = entry.first + "\n";
            for (const auto& problem : problems) all += problem + "\n";
            fail(__FILE__, __LINE__, all);
        }
    }
    const std::string named = nexus::schemacheck::re2Refusal(R"json(^(?P<verb>[a-z][a-z-]{0,31})$)json");
    if (!named.empty()) fail(__FILE__, __LINE__, named);
    if (!nexus::schemacheck::re2Refusal(R"json(^\p{Ll}[a-z-]{0,31}$)json").empty()) {
        fail(__FILE__, __LINE__, "unicode property refused");
    }
#else
    fail(__FILE__, __LINE__, "NEXUS_REPO_ROOT is not set");
#endif
}

}  // namespace

int main() {
    testEmma();
    testFixed();
    testRe2();
    testPatternProperties();
    testPropertyNamedPattern();
    testMeta();
    testSubset();
    testShape();
    {
        std::string ok600(600, '[');
        ok600.append(600, ']');
        nexus::schemacheck::Json parsed;
        std::string err;
        CHECK(nexus::schemacheck::parseJson(ok600, parsed, err));

        std::string ok10000(10000, '[');
        ok10000.append(10000, ']');
        CHECK(nexus::schemacheck::parseJson(ok10000, parsed, err));

        std::string too_deep(10001, '[');
        too_deep.append(10001, ']');
        CHECK(!nexus::schemacheck::parseJson(too_deep, parsed, err));
        CHECK(err.find("deep") != std::string::npos);
    }
    {
        char tmpl[] = "/tmp/schemacheck-edge-XXXXXX";
        if (mkdtemp(tmpl) == nullptr) {
            fail(__FILE__, __LINE__, "mkdtemp failed");
        } else {
            const std::string dir = tmpl;
            const std::string deep_dump = dir + "/deep.json";
            const std::string ovf_dump = dir + "/ovf.json";
            const std::string under_dump = dir + "/under.json";
            // Valid schema nested >512 JSON levels deep inside the dump wrapper.
            std::string deep_items = R"json({"type":"string"})json";
            for (int d = 0; d < 255; ++d) {
                deep_items = std::string(R"json({"type":"array","items":)json") + deep_items + "}";
            }
            const std::string deep_valid_dump =
                std::string(R"json({"tools":[{"source":"rpc","listing":"l","name":"deep_tool","inputSchema":{"type":"object","properties":{"a":)json") +
                deep_items + R"json(}}}]})json";
            writeFile(deep_dump, deep_valid_dump);
            writeFile(ovf_dump,
                      R"json({"tools":[{"source":"rpc","listing":"l","name":"bad_num","inputSchema":{"type":"object","properties":{"a":{"type":"number","minimum":1e400}}}}]})json");
            writeFile(under_dump,
                      R"json({"tools":[{"source":"rpc","listing":"l","name":"small_num","inputSchema":{"type":"object","properties":{"a":{"type":"number","minimum":1e-400}}}}]})json");

            std::string out, err;
            CHECK(nexus::schemacheck::run({deep_dump}, out, err) == 0);
            out.clear(); err.clear();
            CHECK(nexus::schemacheck::run({ovf_dump}, out, err) == 1);
            CHECK(err.find("rpc bad_num") != std::string::npos);
            out.clear(); err.clear();
            CHECK(nexus::schemacheck::run({under_dump}, out, err) == 0);

            std::remove(deep_dump.c_str());
            std::remove(ovf_dump.c_str());
            std::remove(under_dump.c_str());
            rmdir(dir.c_str());
        }
    }
    testRun();
    testRealSchemas();
    if (failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::printf("schemacheck_test: ok\n");
    return 0;
}
