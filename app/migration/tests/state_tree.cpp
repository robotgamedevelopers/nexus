// Stop after mkdir but before publishing each component. Retry against the
// partially created tree, recording every successful parent flush.
#include "../../common/durable_tree.h"

#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using nexus::app::common::publish_state_tree;
using nexus::core::platform::Code;
using nexus::core::platform::Status;

int main(int argc, char** argv) {
    const bool trace = argc == 4 || argc == 5;
    const bool skip_existing = argc == 5 && std::string(argv[4]) == "--faulty-existing";
    std::ofstream out;
    if (trace) {
        out.open(argv[3]);
        out << "---- MODULE StateTreeData ----\nTrace == <<\n";
    }
    for (int cut = 1; cut <= 3; ++cut) {
        const fs::path top = "tree-" + std::to_string(cut);
        const auto target = top / "nested" / "state";
        if (fs::exists(top)) return 1;
        int calls = 0;
        std::vector<std::string> flushed;
        const auto publish = [&](const std::string& path) -> Status {
            if (++calls == cut) {
                if (!fs::create_directory(path)) return {Code::os, 0, "mkdir failed"};
                return {Code::os, 0, "cut before parent flush"};
            }
            if (skip_existing && fs::exists(path)) return {};
            auto st = nexus::core::platform::durable_make_directory(path);
            if (st.ok()) flushed.push_back(path);
            return st;
        };
        auto interrupted = publish_state_tree(target, publish);
        const bool stopped = interrupted.what == "cut before parent flush" && calls == cut;
        const bool resumed = stopped && publish_state_tree(target, publish).ok();
        const bool ordered = flushed == std::vector<std::string>{
            top.u8string(), (top / "nested").u8string(), target.u8string()};
        fs::remove_all(top);
        if (trace) {
            out << (cut == 1 ? "" : ",\n") << "[cut |-> " << cut << ", stopped |-> "
                << (stopped ? "TRUE" : "FALSE") << ", resumed |-> " << (resumed ? "TRUE" : "FALSE")
                << ", ordered |-> " << (ordered ? "TRUE" : "FALSE") << "]";
        } else if (!stopped || !resumed || !ordered) {
            std::fprintf(stderr, "state directory retry failed at component %d\n", cut);
            return 1;
        }
    }
    if (trace) {
        out << "\n>>\n====\n";
        out.close();
        if (!out) return 1;
    }
    std::printf("state tree records 3\n");
    return 0;
}
