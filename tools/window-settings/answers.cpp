// What v1.0.80's window says to a change of one setting (record.sh): each line of the cases file is a key and a value in
// JSON, a tab between them; each line written is "ok", or why the window refuses it. The change is v1's own nexus_ui
// (src/ui_layer.h) over an empty layer, so the answer is its window's own validator's.
//
//   window_settings_answers <cases> <out> <first> <step>      every <step>th line from <first>; in a directory of its own
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#include "pr/json.h"
#include "ui_layer.h"

int main(int argc, char** argv) {
    if (argc != 5) return 2;
    std::ifstream in(argv[1]);
    std::ofstream out(argv[2]);
    const long first = std::atol(argv[3]), step = std::atol(argv[4]);
    long n = 0;
    for (std::string line; std::getline(in, line); ++n) {
        if (n % step != first) continue;
        const auto tab = line.find('\t');
        if (tab == line.npos) return 3;
        std::filesystem::remove("ui-layer.json");
        std::filesystem::remove("ui-layer-history.jsonl");
        const auto answer = nexus::uiLayerCall(".", R"({"verb":"set","who":"p","ai":"a","time":"2026-12-24T12:00:00Z","key":)" +
                                                        line.substr(0, tab) + ",\"value\":" + line.substr(tab + 1) + "}");
        std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
        if (!prJsonParse(doc.get(), {answer.data(), answer.size()}, nullptr)) return 4;
        const bool ok = prJsonKind(doc.get(), prJsonMember(doc.get(), 0, {"ok", 2})) == PrJsonKind_True;
        const auto why = prJsonString(doc.get(), prJsonMember(doc.get(), 0, {"why", 3}));
        std::string text = ok ? "ok" : std::string(why.data, why.size);
        for (char& c : text)
            if (c == '\n' || c == '\t') c = ' ';
        out << n << '\t' << text << '\n';
    }
    return 0;
}
