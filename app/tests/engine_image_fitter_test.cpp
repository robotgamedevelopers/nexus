// Pictures made to fit off the loop (app/engine/image_fitter.h). With no argument: the tool's arguments, what the
// scaler does with the tool's file, and the jobs, on stand-ins (no process, thread or clock). With "tool": this
// machine's own image tool behind the real wall, or, where it has none, that such a picture is refused, as in v1.
#include "app/drivers/png_scale.h"
#include "app/engine/image_fitter.h"
#include "app/engine/wall_enforcer.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace {

using namespace nexus::app::engine;
namespace drivers = nexus::app::drivers;
namespace platform = nexus::core::platform;
namespace fs = std::filesystem;

#define CHECK(x)                                                               \
    do {                                                                       \
        if (!(x)) {                                                            \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #x); \
            std::exit(1);                                                      \
        }                                                                      \
    } while (0)

drivers::ImageBytes png(std::uint32_t w, std::uint32_t h) {
    drivers::Rgba image;
    image.width = w;
    image.height = h;
    image.data.assign(std::size_t{4} * w * h, 255);
    return drivers::encode_png(image);
}

// A tool that writes the bytes given it as the file it was asked for, and remembers how it was run.
struct Tool final : WalledProcessBackend {
    std::vector<std::string> argv;
    std::string cwd, given;
    drivers::ImageBytes makes;
    int exits = 0;
    platform::Status execute(const WalledPreparedSpawn& run, const std::vector<std::pair<std::string, nexus::app::vault::SecretBytes>>&,
                             std::uint64_t, const std::atomic<bool>&, const WalledBackendCallbacks&,
                             WalledBackendOutcome& out) override {
        argv = run.argv;
        cwd = run.working_directory;
        std::string in = argv[argv.size() - 3];  // sips: in, --out, out
        std::ifstream f(in, std::ios::binary);
        given.assign(std::istreambuf_iterator<char>(f), {});
        std::ofstream(argv.back(), std::ios::binary)
            .write(reinterpret_cast<const char*>(makes.data()), static_cast<std::streamsize>(makes.size()));
        out.launched = true;
        out.exit_code = exits;
        return {};
    }
};

void the_tools_arguments() {
    using Argv = std::vector<std::string>;
    CHECK(image_tool_argv("/usr/bin/sips", "i.jpg", "o.jpg", 2000, "image/jpeg") ==
          Argv({"/usr/bin/sips", "-s", "format", "jpeg", "-s", "formatOptions", "85", "-Z", "2000", "i.jpg", "--out", "o.jpg"}));
    CHECK(image_tool_argv("/usr/bin/convert", "i.gif", "o.png", 700, "image/png") ==
          Argv({"/usr/bin/convert", "i.gif[0]", "-auto-orient", "-resize", "700x700>", "o.png"}));
    CHECK(find_image_tool([](const std::string& p) { return p == "/usr/local/bin/convert"; }) == "/usr/local/bin/convert");
    CHECK(find_image_tool([](const std::string&) { return false; }).empty());
    std::printf("  PASS the_tools_arguments\n");
}

void the_tool_sees_a_copy_and_leaves_nothing() {
#if !defined(_WIN32)
    const std::string work = (fs::current_path() / "work").string();
    auto tool = std::make_shared<Tool>();
    tool->makes = {0xff, 0xd8, 0xff, 1, 2, 3};
    const std::atomic<bool> go{false};
    bool refused = false;
    const ImageToolWall wall = [&refused](std::vector<std::string>& argv, std::vector<std::string>&, std::vector<int>&) {
        if (refused) return platform::Status{platform::Code::invalid, 0, "refused"};
        argv.insert(argv.begin(), "wall");
        return platform::Status{};
    };
    const auto scale = host_image_scaler("/usr/bin/sips", work, wall, tool, go);
    const drivers::ImageBytes jpeg{0xff, 0xd8, 0xff, 9};
    CHECK(scale(jpeg, "image/jpeg", 2000, "image/jpeg") == tool->makes);
    CHECK(tool->argv.front() == "wall" && tool->given == std::string(jpeg.begin(), jpeg.end()));
    CHECK(tool->cwd.rfind(work + "/run-", 0) == 0 && fs::is_empty(work));
    // A PNG to a PNG never reaches the tool.
    tool->argv.clear();
    CHECK(!scale(png(40, 20), "image/png", 10, "image/png").empty() && tool->argv.empty());
    tool->exits = 1;
    CHECK(scale(jpeg, "image/jpeg", 2000, "image/jpeg").empty());
    tool->exits = 0;
    refused = true;
    tool->argv.clear();
    CHECK(scale(jpeg, "image/jpeg", 2000, "image/jpeg").empty() && tool->argv.empty() && fs::is_empty(work));
#endif
    std::printf("  PASS the_tool_sees_a_copy_and_leaves_nothing\n");
}

void a_prompts_pictures_are_read_by_a_job() {
    const fs::path room = fs::canonical(fs::current_path()) / "room";
    const std::string name = "incoming/0123456789abcdef01234567/a.png";
    fs::remove_all(room);
    fs::create_directories((room / name).parent_path());
    const auto bytes = png(2400, 1200);
    std::ofstream(room / name, std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    auto jobs = std::make_shared<AsyncJobCoordinator>(/*manual_executor=*/true);
    const auto fit = make_image_fitter(jobs, ImageFitterConfig{});
    std::vector<drivers::PromptImages> got;
    const auto ask = [&] {
        return fit({name + "\nlook", room.string()}, [&got](drivers::PromptImages images) { got.push_back(std::move(images)); });
    };
    CHECK(ask() && got.empty());
    CHECK(jobs->run_next_manual_work());
    CHECK(got.empty());  // answered on the loop, never on the worker
    (void)jobs->drain_completions();
    CHECK(got.size() == 1 && got[0].images.size() == 1 && got[0].images[0].width == 2000 && got[0].scaled.size() == 1);
    CHECK(ask());
    CHECK(jobs->cancel_job(jobs->snapshot_jobs().back().job_id));
    (void)jobs->drain_completions();
    CHECK(got.size() == 2 && got[1].images.empty() && got[1].refused.size() == 1);
    jobs->shutdown();
    CHECK(!ask());
    jobs.reset();
    CHECK(!ask() && got.size() == 2);
    fs::remove_all(room);
    std::printf("  PASS a_prompts_pictures_are_read_by_a_job\n");
}

int this_machines_tool() {
    const fs::path state = fs::canonical(fs::current_path()) / "state";
    fs::create_directories(state);
    fs::permissions(state, fs::perms::owner_all);
    const PlatformWallEnforcer wall(state.string(), NEXUS_WALL_EXEC_BIN);
    const ImageFitterConfig config = host_image_fitter_config(wall, state.string());
    const std::atomic<bool> go{false};
    const auto scale = host_image_scaler(config.tool, config.work_dir, config.wall, config.backend, go);
    const auto made = scale(png(1200, 600), "image/png", 300, "image/jpeg");
    std::string kind;
    std::uint32_t w = 0, h = 0;
    bool known = false;
    if (config.tool.empty()) {
        CHECK(made.empty());
        std::printf("this machine has no image tool: refused, as in v1\n");
        return 0;
    }
    CHECK(drivers::image_kind_and_extent(made, kind, w, h, known) && kind == "image/jpeg" && w == 300 && h == 150);
    const auto back = scale(made, "image/jpeg", 100, "image/jpeg");
    CHECK(drivers::image_kind_and_extent(back, kind, w, h, known) && w == 100 && h == 50);
    std::printf("%s made a 1200 x 600 PNG a 300 x 150 JPEG behind the wall\n", config.tool.c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "tool") return this_machines_tool();
    the_tools_arguments();
    the_tool_sees_a_copy_and_leaves_nothing();
    a_prompts_pictures_are_read_by_a_job();
    std::printf("engine image fitter: all passed\n");
    return 0;
}
