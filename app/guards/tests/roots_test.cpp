// The root rule (roots.h) against v1's own corpus, tests/wall/root-commands.txt, which every port of it answers, and
// v1's own further cases (drivers/rpc/test_roots.py). By spelling alone: no path is looked up on disk.
#include "roots.h"

#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace g = nexus::guards;

namespace {

int failed = 0, checked = 0;

void check(bool ok, const std::string& what) {
    ++checked;
    if (ok) return;
    ++failed;
    std::fprintf(stderr, "FAILED: %s\n", what.c_str());
}

const std::string kHome = "/home/person";
const std::string kAi = kHome + "/NexusWorkspaces/ai";

g::RealPath links(std::map<std::string, std::string> at) {
    return [at = std::move(at)](const std::string& p) -> std::optional<std::string> {
        const auto it = at.find(p);
        return it == at.end() ? std::nullopt : std::optional<std::string>(it->second);
    };
}

bool refuses(const std::string& line, const std::string& cwd, const g::RealPath& real) {
    const auto why = g::root_refusal(line, cwd, kAi, kHome, real);
    if (why.has_value()) check(why->compare(0, g::kRootRule.size(), g::kRootRule) == 0, "the rule's words begin: " + line);
    return why.has_value();
}

}  // namespace

int main() {
    const g::RealPath no_disk = links({});
    std::ifstream corpus(NEXUS_ROOT_CORPUS);
    int cases = 0;
    for (std::string row; std::getline(corpus, row);) {
        if (row.empty() || row[0] == '#') continue;
        const std::size_t one = row.find('\t'), two = row.find('\t', one + 1);
        const std::string verdict = row.substr(0, one), command = row.substr(two + 1);
        std::string cwd = row.substr(one + 1, two - one - 1);
        cwd = cwd == "AI" ? kAi : cwd == "SUB" ? kAi + "/work/bench" : cwd;
        ++cases;
        check(refuses(command, cwd, no_disk) == (verdict == "refuse"), row);
    }
    check(cases >= 60, "the corpus is read whole");

    const g::RealPath linked = links({{kAi + "/up", "/"}, {kAi + "/data", "/System/Volumes/Data" + kHome}});
    check(refuses("ls up", kAi, linked), "a link to the root");
    check(refuses("find data -name x", kAi, linked), "the firmlink");
    check(!refuses("ls src", kAi, linked), "a word that is nothing on disk");

    using Commands = std::vector<std::vector<std::string>>;
    check(g::root_rule_commands("cat <<'EOF' > f\nfind / -name x\nEOF\nls") == Commands{{"cat", ">", "f"}, {"ls"}},
          "a here-document's body is data");
    check(g::root_rule_commands("echo \"a / b\" && ls /tmp") == Commands{{"echo", "a / b"}, {"ls", "/tmp"}},
          "quotes keep a word whole");
    check(!refuses("awk '/[0-9]+/ {print}' f; sed -e 's/a/b/' f; awk -F / '{print $1}' f", kAi, no_disk),
          "a program's text is no path");
    check(refuses("awk -f / f", kAi, no_disk), "a program's file is one");
    // A line that goes ever deeper is read in no more time than its length, and one told to stop is refused.
    std::string deeper;
    for (int i = 0; i < 26000; ++i) deeper += "cd x;";
    check(!refuses(deeper, kAi, no_disk), "cd again and again");
    check(g::root_refusal("ls", kAi, kAi, kHome, no_disk, []() { return true; }).has_value(), "told to stop");
    // What a line that ends in the middle of something reads as.
    for (const char* cut : {"'", "\\", "<<", "<<'", "<<A", "<<A\n", "cat <<A\nA", "$(", ""}) (void)refuses(cut, kAi, no_disk);
    std::printf("roots_test: %d checks, %d failed\n", checked, failed);
    return failed == 0 ? 0 : 1;
}
