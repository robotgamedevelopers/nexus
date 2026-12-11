#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace cairn {

struct TimePoint {
    int64_t sec = 0;
    int32_t nsec = 0;
    bool zero = true;

    bool is_zero() const { return zero; }
    int compare(const TimePoint& o) const {
        if (sec != o.sec) return sec < o.sec ? -1 : 1;
        if (nsec != o.nsec) return nsec < o.nsec ? -1 : 1;
        return 0;
    }
};

using ClockFn = std::function<TimePoint()>;

TimePoint system_utc_now();
TimePoint current_utc_now();
void set_clock_for_test(ClockFn fn);
void reset_clock_for_test();

std::string format_rfc3339_nano(const TimePoint& t);
bool parse_rfc3339_nano(std::string_view s, TimePoint& out);

// UTF-8 and Unicode classification helpers.
bool decode_utf8(std::string_view s, size_t pos, uint32_t& cp, size_t& len);
void encode_utf8(uint32_t cp, std::string& out);
int bad_utf8(std::string_view s);
bool valid_utf8(std::string_view s);

bool is_unicode_space(uint32_t cp);
bool is_unicode_control(uint32_t cp);
bool is_unicode_letter(uint32_t cp);
bool is_unicode_digit(uint32_t cp);
uint32_t to_lower_unicode(uint32_t cp);

// Output formatting helpers.
std::string esc(std::string_view s);
std::string field(std::string_view s);
std::string dash(std::string_view s);
std::string quote_go(std::string_view s);
std::string shell_join(const std::vector<std::string>& words);
std::string command_remedy(const std::string& verb, const std::vector<std::string>& words);
std::string line_cmd(const std::string& name, int n);

void say(std::ostream& w, const std::string& head, const std::string& why, const std::string& remedy);
int refused(std::ostream& w, const std::string& verb, const std::string& why, const std::string& remedy);
void more_line(std::ostream& w, const std::string& head, const std::string& kind, int shown, int total, const std::string& flag);

std::string lf(std::string_view s);
std::string truncate_utf8(std::string_view s, size_t max_bytes);
std::string trim_space(std::string_view s);
std::string trim_left(std::string_view s, char c);
std::string trim_char(std::string_view s, char c);
std::vector<std::string> split_lines(std::string_view s);
std::vector<std::string> split_fields_ws(std::string_view s);
bool starts_with(std::string_view s, std::string_view prefix);
bool ends_with(std::string_view s, std::string_view suffix);

// Path helpers (POSIX slash semantics matching Go path / filepath on Unix).
std::string path_join(std::string_view a, std::string_view b);
std::string path_join3(std::string_view a, std::string_view b, std::string_view c);
std::string path_dir(std::string_view p);
std::string path_base(std::string_view p);
std::string path_clean(std::string_view p);
bool path_is_abs(std::string_view p);
bool fs_valid_path(std::string_view name);

// Go path.Match compatible glob matcher.
bool path_match(std::string_view pattern, std::string_view name, bool& bad_pattern);
bool bad_glob(std::string_view pattern);

// Minimal strict JSON value, parser, and serializer.
struct JsonValue {
    enum Type { Null, Bool, Int, Double, String, Array, Object } type = Null;
    bool bval = false;
    int64_t ival = 0;
    double dval = 0.0;
    std::string sval;
    std::vector<JsonValue> arr;
    std::map<std::string, JsonValue> obj;
};

bool json_parse(std::string_view raw, JsonValue& out, std::string& err);
std::string json_escape(std::string_view s);
std::string json_object(const std::vector<std::pair<std::string, std::string>>& kvs);

// POSIX filesystem helpers.
bool is_regular_file(const std::string& path);
bool is_directory(const std::string& path);
bool path_exists(const std::string& path);
bool read_file_all(const std::string& path, std::string& out, std::string& err, size_t max_bytes = 0, bool* over_cap = nullptr);
bool sync_dir(const std::string& dir, std::string& err);
bool mkdir_synced(const std::string& dir, std::string& err);
bool write_new_file(const std::string& name, const std::string& data, bool& existed, std::string& err);
bool append_line_synced(const std::string& name, const std::string& line, std::string& err);

// Flag parser matching Go's flag.FlagSet + parse() in main.go.
struct FlagSpec {
    enum Kind { String, Int, Bool, Multi } kind;
    std::string name;
    std::string usage;
    std::string* sval = nullptr;
    int* ival = nullptr;
    bool* bval = nullptr;
    std::vector<std::string>* mval = nullptr;
    bool given = false;
};

class FlagParser {
public:
    void add_string(const std::string& name, std::string* dst, const std::string& def, const std::string& usage);
    void add_int(const std::string& name, int* dst, int def, const std::string& usage);
    void add_bool(const std::string& name, bool* dst, bool def, const std::string& usage);
    void add_multi(const std::string& name, std::vector<std::string>* dst, const std::string& usage);

    // Returns -1 on success, 0 if -h/--help printed, 2 on refusal.
    int parse(const std::string& verb, const std::vector<std::string>& args,
              std::ostream& stdout_os, std::ostream& stderr_os,
              const std::function<void(std::ostream&, const std::string&)>& help_fn);

    bool given(const std::string& name) const;
    const std::vector<std::string>& positionals() const { return pos_; }

private:
    std::vector<FlagSpec> specs_;
    std::vector<std::string> pos_;
    FlagSpec* find(const std::string& name);
    const FlagSpec* find(const std::string& name) const;
};

}  // namespace cairn
