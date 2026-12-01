// Unit tests of the AI launcher's text (src/server/launcher_text.h, docs/launcher.md): JSON read and written as
// policy/nexus_policy.py's Python reads and writes it, and the few of Python's string and path rules the launcher's
// words depend on. Each expected value is what Python 3 gives for the same input. No files, no processes, no time.
#include "server/launcher_text.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {

using namespace nexus::launcher;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

std::string roundTrip(std::string_view text, bool asciiOnly = true) {
    Json j;
    if (!parseJson(text, j)) return "<not JSON>";
    return dumpJson(j, asciiOnly);
}

void json_reads_as_python_does() {
    // json.dumps(json.loads(text)).
    CHECK(roundTrip(R"({"b": 1, "a": [true, null, "x"]})") == R"({"b": 1, "a": [true, null, "x"]})");
    CHECK(roundTrip(R"({"k":1,"k":2,"j":3})") == R"({"k": 2, "j": 3})");  // first place, last value
    CHECK(roundTrip("123456789012345678901234567890") == "123456789012345678901234567890");
    CHECK(roundTrip("[NaN, Infinity, -Infinity, 1e400]") == "[NaN, Infinity, -Infinity, Infinity]");
    CHECK(roundTrip("[1.0, 1e16, 1e-5, 0.1, -0.0, 2.5]") == "[1.0, 1e+16, 1e-05, 0.1, -0.0, 2.5]");
    CHECK(roundTrip(R"("caf\u00e9 \u2603")") == R"("caf\u00e9 \u2603")");
    CHECK(roundTrip(R"("caf\u00e9")", false) == "\"caf\xc3\xa9\"");
    CHECK(roundTrip(R"("\ud83d\ude00")") == R"("\ud83d\ude00")");  // a pair, one character
    CHECK(roundTrip(R"("\ud800")") == R"("\ud800")");              // a lone surrogate kept
    CHECK(roundTrip(" \n{} \t") == "{}");
    // What json.loads refuses.
    for (const char* bad : {"", "{", "[1,]", "{\"a\":1,}", "1 2", "\"\x01\"", "'a'", "nan", "[01]", "{\"a\" 1}"})
        CHECK(roundTrip(bad) == "<not JSON>");
    // Bytes: the encoding found from the first bytes.
    Json j;
    CHECK(parseJsonBytes("\xef\xbb\xbf{\"a\": 1}", j) && dumpJson(j) == R"({"a": 1})");
    std::string utf16;  // {"a": 1} in UTF-16, little end first
    for (const char c : std::string("{\"a\": 1}")) utf16 += std::string{c, 0};
    CHECK(parseJsonBytes(utf16, j) && dumpJson(j) == R"({"a": 1})");
    CHECK(!parseJsonBytes("\xff{}", j));
}

void json_writes_as_python_does() {
    Json o = Json::object();
    o.set("z", Json::string("t\"\\\n\x7f"));
    o.set("a", Json::integer(-3));
    o.set("z", Json::flag(true));  // in its place
    CHECK(dumpJson(o) == R"({"z": true, "a": -3})");
    Json s = Json::object();
    s.set("model", Json::string("m"));
    s.set("effort", Json::string("high"));
    CHECK(dumpJsonSorted(s) == R"({"effort": "high", "model": "m"})");
    CHECK(dumpJson(Json::string("t\"\\\n\x7f\xe2\x98\x83")) == R"("t\"\\\n\u007f\u2603")");
    CHECK(dumpJson(Json::array({})) == "[]" && dumpJson(Json::object()) == "{}");
}

void floats_as_python_repr() {
    CHECK(floatRepr(1.0) == "1.0");
    CHECK(floatRepr(0.1) == "0.1");
    CHECK(floatRepr(1e16) == "1e+16");
    CHECK(floatRepr(1e15) == "1000000000000000.0");
    CHECK(floatRepr(1e-4) == "0.0001");
    CHECK(floatRepr(1e-5) == "1e-05");
    CHECK(floatRepr(1.5e300) == "1.5e+300");
    CHECK(floatRepr(-0.0) == "-0.0");
    CHECK(floatRepr(123456789.0) == "123456789.0");
    CHECK(floatRepr(5e-324) == "5e-324");
    CHECK(floatRepr(std::numeric_limits<double>::infinity()) == "inf");
    CHECK(floatRepr(std::nan("")) == "nan");
}

void truth_and_equality() {
    Json j;
    for (const char* f : {"null", "false", "0", "0.0", "\"\"", "[]", "{}"}) CHECK(parseJson(f, j) && !j.truthy());
    for (const char* t : {"true", "1", "-0.5", "\"x\"", "[0]", "{\"a\":0}"}) CHECK(parseJson(t, j) && j.truthy());
    Json a, b;
    CHECK(parseJson("1", a) && parseJson("1.0", b) && a == b);  // 1 == 1.0
    CHECK(parseJson("true", a) && parseJson("1", b) && a == b);  // True == 1
    CHECK(parseJson("{\"x\":[1]}", a) && parseJson("{\"x\":[1.0]}", b) && a == b);
    CHECK(parseJson("NaN", a) && !(a == a));
    CHECK(parseJson("\"1\"", a) && parseJson("1", b) && !(a == b));
}

void strings_as_python_does() {
    CHECK(strip(" \t\n x y \x1c\xc2\x85") == "x y");  // str.strip's whitespace includes U+001C and U+0085
    CHECK(splitLines("a\nb\r\nc\rd\x0b" "e\xe2\x80\xa8" "f\n") == (std::vector<std::string>{"a", "b", "c", "d", "e", "f"}));
    CHECK(oneLine("a\nb\r\nc") == "a b c");
    CHECK(prefix("\xe2\x98\x83\xe2\x98\x83x", 2) == "\xe2\x98\x83\xe2\x98\x83");  // characters, not bytes
    CHECK(characters("caf\xc3\xa9") == 4);
    CHECK(validUtf8("caf\xc3\xa9") && !validUtf8("\xff") && !validUtf8("\xed\xa0\x80"));  // no surrogates
    CHECK(repr("a") == "'a'");
    CHECK(repr("it's") == "\"it's\"");
    CHECK(repr("'\"") == "'\\'\"'");
    CHECK(repr("t\n\x01\\") == "'t\\n\\x01\\\\'");
    CHECK(repr("caf\xc3\xa9") == "'caf\xc3\xa9'");
    CHECK(repr(std::vector<std::string>{"git", "-C", "/h"}) == "['git', '-C', '/h']");
}

void paths_as_python_does() {
    CHECK(normpath("/a//b/./c/../d/") == "/a/b/d");
    CHECK(normpath("//a") == "//a");
    CHECK(normpath("///a") == "/a");
    CHECK(normpath("a/..") == ".");
    CHECK(normpath("../x") == "../x");
    CHECK(normpath("/..") == "/");
    CHECK(purePath("/a//b/./c/") == "/a/b/c");
    CHECK(purePath("a/../b") == "a/../b");  // PurePosixPath keeps ".."
    CHECK(purePath("//a/b") == "//a/b");
    CHECK(purePath("///a") == "/a");
    CHECK(purePath("") == ".");
    CHECK(purePath("./x") == "x");
}

}  // namespace

int main() {
    json_reads_as_python_does();
    json_writes_as_python_does();
    floats_as_python_repr();
    truth_and_equality();
    strings_as_python_does();
    paths_as_python_does();
    if (failures) {
        std::fprintf(stderr, "launcher_text_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("launcher_text_test: ok\n");
    return 0;
}
