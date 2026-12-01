// The AI launcher's text (docs/launcher.md): JSON read and written as policy/nexus_policy.py's Python reads and writes
// it, and the few of Python's string rules the launcher's words depend on. The native launcher (launcher.h) and the
// reference say the same bytes because of these: the shared corpus (tests/launcher) checks it.
//
// Text is UTF-8, and a string read from JSON may hold a lone surrogate (an escape such as "\ud800"), kept as its
// three-byte form, as Python keeps it in a str.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::launcher {

// A JSON value as Python's json module holds it: an object keeps its keys in order (a repeated key keeps its first
// place and its last value), an integer of any size (its decimal text), a float (NaN and the infinities too).
struct Json {
    enum class Kind { Null, Bool, Int, Float, String, Array, Object };
    Kind kind = Kind::Null;
    bool boolean = false;
    double number = 0;
    std::string text;               // Int: decimal digits after an optional '-'; String: the string
    std::vector<std::string> keys;  // Object: its keys, in order
    std::vector<Json> items;        // Array: its items; Object: each key's value

    static Json string(std::string s);
    static Json integer(long long v);
    static Json flag(bool v);
    static Json array(std::vector<Json> v);
    static Json object();

    bool isString() const { return kind == Kind::String; }
    bool isObject() const { return kind == Kind::Object; }
    bool isArray() const { return kind == Kind::Array; }
    bool isBool() const { return kind == Kind::Bool; }
    // Python's truth: None, False, 0, 0.0, "", [] and {} are false.
    bool truthy() const;
    // An object's value for key, or null.
    const Json* get(std::string_view key) const;
    // Sets key: in its place when the object has it, else last.
    void set(const std::string& key, Json value);
    // Python's == between two values read from JSON.
    bool operator==(const Json& other) const;
};

// json.loads of a str: false when the text is not JSON (the launcher words that itself).
bool parseJson(std::string_view text, Json& out);
// json.loads of bytes: the encoding found from the first bytes (UTF-8, with or without its mark, UTF-16 or UTF-32),
// decoded with surrogates let through, then parsed.
bool parseJsonBytes(std::string_view bytes, Json& out);
// json.dumps with its default separators (", " and ": "); every character past ASCII escaped when asciiOnly.
std::string dumpJson(const Json& value, bool asciiOnly = true);
// json.dumps(..., sort_keys=True) of an object whose values are strings.
std::string dumpJsonSorted(const Json& value);
// repr() of a Python float.
std::string floatRepr(double x);

// Strict UTF-8 (no surrogates), as bytes.decode("utf-8").
bool validUtf8(std::string_view bytes);
// The code points of a launcher string (UTF-8, lone surrogates in their three-byte form).
std::vector<char32_t> codePoints(std::string_view s);
std::string fromCodePoints(const std::vector<char32_t>& points);
void appendUtf8(std::string& out, char32_t cp);
// str.isspace() of one character.
bool isSpace(char32_t c);
// str.strip(), str.splitlines(), s[:n] (n characters, not bytes), " ".join(s.splitlines()).
std::string strip(std::string_view s);
std::vector<std::string> splitLines(std::string_view s);
std::string prefix(std::string_view s, size_t characters);
std::string oneLine(std::string_view s);
// repr() of a str: in single quotes, or double when it holds a single quote and no double one.
std::string repr(std::string_view s);
// repr() of a list of str.
std::string repr(const std::vector<std::string>& list);
// The size in characters.
size_t characters(std::string_view s);

// os.path.normpath of a POSIX path.
std::string normpath(std::string_view path);
// str(pathlib.PurePosixPath(path)): repeated and trailing slashes and "." parts gone, two leading slashes kept.
std::string purePath(std::string_view path);

}  // namespace nexus::launcher
