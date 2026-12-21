// v1 parity, PORTS row 47 (v1.0.58, main PR #1206): one-symbol inline math draws as its character anywhere in a text
// step. Drives v2's transcript (app/window/transcript.h parse_transcript_markdown, the reply's drawn blocks) with the
// cases in tests/fixtures/v1-parity/row-47 and compares each case's drawn text, the blocks' rendered_text joined by a
// line feed, with its .want file. Expected to fail on v2 at 2542e007f (cases 02-06, 12, 13, 17): see the fixture README.
#include "transcript.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifndef ROW47_FIXTURE_DIR
#error "ROW47_FIXTURE_DIR must name tests/fixtures/v1-parity/row-47"
#endif

namespace {

std::string slurp(const std::string& path, bool& ok) {
    std::ifstream in(path, std::ios::binary);
    ok = static_cast<bool>(in);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::size_t at = 0;
    for (std::size_t next; (next = s.find(sep, at)) != std::string::npos; at = next + 1) out.push_back(s.substr(at, next - at));
    out.push_back(s.substr(at));
    return out;
}

std::string drawn(const std::string& markdown, bool from_person) {
    std::string out;
    for (const auto& block : nexus::app::window::parse_transcript_markdown(47, markdown, from_person, false)) {
        if (!out.empty()) out += '\n';
        out += block.rendered_text;
    }
    return out;
}

// "exact": the drawn text is the .want file's bytes. "contains": each non-empty line of .want is in the drawn text, or,
// written "!x", x is not (for cases whose v1 output also strips markup that is another row's: **, backticks, fences).
bool matches(const std::string& check, const std::string& got, const std::string& want) {
    if (check == "exact") return got == want;
    for (const auto& line : split(want, '\n')) {
        if (line.empty()) continue;
        const bool absent = line[0] == '!';
        const bool found = got.find(absent ? line.substr(1) : line) != std::string::npos;
        if (found == absent) return false;
    }
    return true;
}

}  // namespace

int main() {
    const std::string dir = ROW47_FIXTURE_DIR;
    bool ok = false;
    const std::string table = slurp(dir + "/cases.tsv", ok);
    if (!ok) {
        std::fprintf(stderr, "row 47: no fixture table at %s/cases.tsv\n", dir.c_str());
        return 2;
    }
    int cases = 0, failures = 0, surprises = 0;
    const auto rows = split(table, '\n');
    for (std::size_t i = 1; i < rows.size(); ++i) {    // row 0 is the header
        if (rows[i].empty()) continue;
        const auto f = split(rows[i], '\t');
        if (f.size() != 5) {
            std::fprintf(stderr, "row 47: malformed fixture row %zu\n", i);
            return 2;
        }
        const std::string& id = f[0];
        bool in_ok = false, want_ok = false;
        const std::string input = slurp(dir + "/cases/" + id + ".in", in_ok);
        const std::string want = slurp(dir + "/cases/" + id + ".want", want_ok);
        if (!in_ok || !want_ok) {
            std::fprintf(stderr, "row 47: case %s lacks its .in or .want\n", id.c_str());
            return 2;
        }
        ++cases;
        const std::string got = drawn(input, f[1] == "1");
        const bool pass = matches(f[3], got, want);
        if (!pass) ++failures;
        if ((pass ? "pass" : "fail") != f[4]) ++surprises;
        std::printf("%s %s [%s, %s] got \"%s\"%s%s%s\n", pass ? "PASS" : "FAIL", id.c_str(), f[2].c_str(), f[3].c_str(),
                    got.c_str(), pass ? "" : " want \"", pass ? "" : want.c_str(), pass ? "" : "\"");
    }
    // Section 4.4.10. Exercise delimiter scanning independently of the historical fixture table.
    const auto check = [&](const char* name, const char* input, const char* want,
                           bool person = false, const char* mode = "exact") {
        ++cases;
        const auto got = drawn(input, person);
        if (matches(mode, got, want)) return;
        ++failures;
        std::fprintf(stderr, "FAIL %s [%s] got \"%s\" want \"%s\"\n", name, mode, got.c_str(), want);
    };
    check("adjacent aliases", R"(a$\le$$\leq$b$\geq$$\ge$c$\ne$$\neq$d)", "a≤≤b≥≥c≠≠d");
    check("case sensitive arrows", R"($\rightarrow$ $\Rightarrow$ $\RIGHTARROW$ $\gets$)", R"(→ ⇒ $\RIGHTARROW$ ←)");
    check("whole commands only", R"($\leqq$ $ \geq$ $\neq $ $\getsX$ $\gets)", R"($\leqq$ $ \geq$ $\neq $ $\getsX$ $\gets)");
    check("currency interleaved", R"($2.50$\leq$$5 and $12 $\geq$ $9.99)", "$2.50≤$5 and $12 ≥ $9.99");
    check("person aliases", R"($\gets$ $\neq$ $\leq$)", R"($\gets$ $\neq$ $\leq$)", true);
    check("code between symbols", R"($\leq$ `$\gets$` $\neq$)", "≤\n$\\gets$\n!←\n≠", false, "contains");
    check("after fence", "```\n$\\geq$\n```\n$\\gets$", "$\\geq$\n!≥\n←", false, "contains");
    std::printf("row 47 inline math: %d of %d cases pass; %d differ from the fixture's v2_today column\n",
                cases - failures, cases, surprises);
    return cases > 0 && failures == 0 ? 0 : 1;
}
