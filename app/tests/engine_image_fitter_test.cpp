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

#if !defined(_WIN32)
#include <fcntl.h>
#endif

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

#if !defined(_WIN32)
int open_descriptors() {
    int n = 0;
    for (int fd = 0; fd < 512; ++fd) n += ::fcntl(fd, F_GETFD) != -1 ? 1 : 0;
    return n;
}
#endif

void the_tool_sees_a_copy_and_leaves_nothing() {
#if !defined(_WIN32)
    ImageFitterConfig config;
    config.tool = "/usr/bin/sips";
    config.work_dir = (fs::current_path() / "work").string();
    auto tool = std::make_shared<Tool>();
    tool->makes = {0xff, 0xd8, 0xff, 1, 2, 3};
    config.backend = tool;
    const std::atomic<bool> go{false};
    bool refused = false;
    std::string walled;
    config.wall = [&](const std::string& dir, std::vector<std::string>& argv, std::vector<std::string>&, std::vector<int>& fds) {
        walled = dir;
        fds.push_back(::open("/dev/null", O_RDONLY));  // as Linux's wall gives its plan: the caller's to close
        if (refused) return platform::Status{platform::Code::invalid, 0, "refused"};
        argv.insert(argv.begin(), "wall");
        return platform::Status{};
    };
    const int before = open_descriptors();
    const auto later = image_fitter_steady_ms() + 60'000;
    const auto scale = host_image_scaler(config, later, go);
    const drivers::ImageBytes jpeg{0xff, 0xd8, 0xff, 9};
    CHECK(scale(jpeg, "image/jpeg", 2000, "image/jpeg") == tool->makes);
    CHECK(tool->argv.front() == "wall" && tool->given == std::string(jpeg.begin(), jpeg.end()));
    // Its folder is this run's alone, and what the wall lets it write; no AI can have that folder's name.
    CHECK(tool->cwd == walled && walled.rfind(config.work_dir + "/.picture-", 0) == 0 && fs::is_empty(config.work_dir));
    const std::string first = walled;
    // The tool first, for a PNG too; what it cannot take is made smaller here.
    tool->argv.clear();
    CHECK(scale(png(40, 20), "image/png", 10, "image/png") == tool->makes && !tool->argv.empty() && walled != first);
    tool->exits = 1;
    CHECK(scale(jpeg, "image/jpeg", 2000, "image/jpeg").empty());
    const auto own = scale(png(40, 20), "image/png", 10, "image/png");
    CHECK(!own.empty() && own != tool->makes);
    tool->exits = 0;
    refused = true;
    CHECK(scale(jpeg, "image/jpeg", 2000, "image/jpeg").empty() && fs::is_empty(config.work_dir));
    CHECK(open_descriptors() == before);
    // Out of time, or cancelled: nothing is begun.
    refused = false;
    tool->argv.clear();
    const std::atomic<bool> cancelled{true};
    CHECK(host_image_scaler(config, later, cancelled)(jpeg, "image/jpeg", 9, "image/jpeg").empty());
    CHECK(host_image_scaler(config, 0, go)(png(40, 20), "image/png", 10, "image/png").empty() && tool->argv.empty());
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
    const auto scale = host_image_scaler(config, image_fitter_steady_ms() + 60'000, go);
    const auto made = scale(png(1200, 600), "image/png", 300, "image/jpeg");
    CHECK(!fs::exists(state / "tmp") || fs::is_empty(state / "tmp"));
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
    // A camera's size, as a whole prompt is fitted.
    drivers::Rgba huge;
    huge.width = 8000;
    huge.height = 6000;
    huge.data.resize(std::size_t{4} * huge.width * huge.height);
    for (std::size_t i = 0; i < huge.data.size(); ++i) huge.data[i] = i % 4 == 3 ? 255 : std::uint8_t((i / 4 % 8000) / 32 + i % 4);
    drivers::PromptImages read;
    read.images.push_back({"incoming/x/huge.png", "image/png", drivers::encode_png(huge), huge.width, huge.height});
    // Eight thousand blocks a megabyte that give nothing, then the end: neither the tool nor nexus may spend a minute on it.
    drivers::ImageBytes hostile = png(1, 1);
    const std::uint8_t empty_blocks[] = {0x02, 0x08, 0x20, 0x80, 0x00};
    drivers::ImageBytes idat{0x78, 0x01};
    while (idat.size() < (std::size_t{30} << 20)) idat.insert(idat.end(), std::begin(empty_blocks), std::end(empty_blocks));
    hostile.resize(33);  // the signature and IHDR
    const auto be32 = [&hostile](std::uint32_t v) {
        for (int k = 24; k >= 0; k -= 8) hostile.push_back(std::uint8_t(v >> k));
    };
    be32(std::uint32_t(idat.size()));
    for (const char c : {'I', 'D', 'A', 'T'}) hostile.push_back(std::uint8_t(c));
    hostile.insert(hostile.end(), idat.begin(), idat.end());
    be32(0);
    read.images.push_back({"incoming/x/hostile.png", "image/png", std::move(hostile), 1, 1});
    const auto began = image_fitter_steady_ms();
    const auto fitted = drivers::fit_prompt_images(std::move(read), [](drivers::PromptImage&) { return true; }, scale);
    const auto took = image_fitter_steady_ms() - began;
    CHECK(!fitted.images.empty() && fitted.images[0].width == 2000 && fitted.images[0].height == 1500);
    CHECK(took < 40'000);
    std::printf("8000 x 6000 became %u x %u (%s, %zu bytes), a hostile PNG of 30 MB was %s, in %llu ms\n",
                fitted.images[0].width, fitted.images[0].height, fitted.images[0].kind.c_str(), fitted.images[0].bytes.size(),
                fitted.images.size() == 1 ? "refused" : "made smaller", static_cast<unsigned long long>(took));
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
