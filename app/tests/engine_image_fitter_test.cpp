// Pictures made to fit off the loop (app/engine/image_fitter.h). With no argument: the tool's arguments, what the
// scaler does with the tool's file, and the jobs, on stand-ins (no process, thread or clock). With "tool": this
// machine's own image tool behind the real wall, or, where it has none, that such a picture is refused, as in v1.
#include "app/drivers/png_scale.h"
#include "app/engine/image_fitter.h"
#include "app/engine/wall_enforcer.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>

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
    std::uint64_t now = 5'000;
    const auto fit = make_image_fitter(jobs, ImageFitterConfig{}, [&now] { return now; });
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
    // A read that never comes back: the prompt goes without it, and what the read gives after all goes nowhere.
    CHECK(ask() && jobs->snapshot_jobs().back().started_at_ms == now);
    now += kImageJobMs - 1;
    CHECK(jobs->check_deadlines(now) == 0 && jobs->check_deadlines(now + 1) == 1);
    (void)jobs->drain_completions();
    CHECK(got.size() == 3 && got[2].images.empty() && got[2].refused.size() == 1 &&
          got[2].refused[0] == "the files pasted with this prompt could not be read (out of time)");
    (void)jobs->run_next_manual_work();
    (void)jobs->drain_completions();
    CHECK(got.size() == 3);
    jobs->shutdown();
    CHECK(!ask());
    jobs.reset();
    CHECK(!ask() && got.size() == 3);
    fs::remove_all(room);
    std::printf("  PASS a_prompts_pictures_are_read_by_a_job\n");
}

#if defined(__APPLE__)
drivers::ImageBytes bytes_of(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return drivers::ImageBytes(std::istreambuf_iterator<char>(in), {});
}

void write_bytes(const fs::path& file, const drivers::ImageBytes& bytes) {
    std::ofstream(file, std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

// What a JPEG says of the way it is held (Exif tag 0x0112, big-endian as sips and this test write it); 0 when nothing.
int turned(const drivers::ImageBytes& jpeg) {
    const std::uint8_t tag[] = {0x01, 0x12, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00};
    const auto at = std::search(jpeg.begin(), jpeg.end(), std::begin(tag), std::end(tag));
    return jpeg.end() - at > 9 ? at[9] : 0;
}

// What people paste on a Mac, each as a prompt of its own, the way the engine has it done: its workers, sips, the wall.
// `keep`: a folder for what came out, to be looked at.
void a_macs_pictures(ImageFitterConfig config, const fs::path& room, const char* keep) {
    const fs::path in = room / "incoming/0123456789abcdef01234567";
    fs::remove_all(room);
    fs::create_directories(in);
    drivers::Rgba shot;
    shot.width = 3292;
    shot.height = 1176;
    shot.data.resize(std::size_t{4} * shot.width * shot.height);
    for (std::size_t y = 0; y < shot.height; ++y)
        for (std::size_t x = 0; x < shot.width; ++x)
            for (std::size_t c = 0; c < 4; ++c)
                shot.data[4 * (y * shot.width + x) + c] =
                    c == 3 ? 255 : std::uint8_t((x / 7 * 31 + y / 11 * 17) % 5 == 0 ? 30 + 40 * c : 240 - y / 8);
    write_bytes(in / "shot.png", drivers::encode_png(shot));
    const std::string sips = "/usr/bin/sips -s format ", from = " '" + (in / "shot.png").string() + "' --out '";
    CHECK(std::system((sips + "heic" + from + (in / "photo.heic").string() + "' >/dev/null 2>&1").c_str()) == 0);
    CHECK(std::system((sips + "jpeg" + from + (in / "phone.jpg").string() + "' >/dev/null 2>&1").c_str()) == 0);
    // As a phone held upright takes one: the picture on its side, and a word that says so.
    auto phone = bytes_of(in / "phone.jpg");
    const std::uint8_t exif[] = {0xff, 0xe1, 0, 34, 'E', 'x', 'i', 'f', 0, 0, 'M', 'M', 0, 42, 0, 0, 0, 8,
                                 0, 1, 0x01, 0x12, 0, 3, 0, 0, 0, 1, 0, 6, 0, 0, 0, 0, 0, 0};
    phone.insert(phone.begin() + 2, std::begin(exif), std::end(exif));
    write_bytes(in / "phone.jpg", phone);
    // Whole at its start, so of a known size, and nothing of a picture after it.
    for (const char* name : {"shot.png", "phone.jpg"}) {
        auto broken = bytes_of(in / name);
        for (std::size_t i = name[0] == 's' ? 41 : 700; i < broken.size(); ++i) broken[i] = std::uint8_t(i * 7 + 1);
        write_bytes(in / (std::string("broken-") + name), broken);
    }

    std::size_t walled = 0;
    config.wall = [&walled, wall = config.wall](const std::string& dir, std::vector<std::string>& argv,
                                                std::vector<std::string>& env, std::vector<int>& fds) {
        const auto done = wall(dir, argv, env, fds);
        CHECK(done.ok() && argv.front().find("sandbox-exec") != std::string::npos);
        ++walled;
        return done;
    };
    auto jobs = std::make_shared<AsyncJobCoordinator>();
    const auto fit = make_image_fitter(jobs, config, image_fitter_steady_ms);
    const auto give = [&](const std::string& name) {
        const std::string relative = "incoming/0123456789abcdef01234567/" + name;
        const auto original = bytes_of(room / relative);
        const auto changed = fs::last_write_time(room / relative);
        std::vector<drivers::PromptImages> got;
        const std::size_t before = walled;
        const auto began = image_fitter_steady_ms();
        CHECK(fit({relative + "\nlook", room.string()}, [&got](drivers::PromptImages images) { got.push_back(std::move(images)); }));
        while (got.empty() && image_fitter_steady_ms() - began < 55'000) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            (void)jobs->drain_completions();
        }
        const auto took = image_fitter_steady_ms() - began;
        CHECK(got.size() == 1);
        CHECK(bytes_of(room / relative) == original && fs::last_write_time(room / relative) == changed);
        std::printf("%s (%zu bytes): %zu given, sips run %zu times, %llu ms, the original unchanged\n", name.c_str(),
                    original.size(), got[0].images.size(), walled - before, static_cast<unsigned long long>(took));
        for (const auto& said : got[0].scaled) std::printf("  %s\n", said.c_str());
        for (const auto& why : got[0].refused) std::printf("  %s\n", why.c_str());
        for (const auto& image : got[0].images)
            if (keep != nullptr) write_bytes(fs::path(keep) / (name + "." + image.kind.substr(6)), image.bytes);
        return std::move(got[0]);
    };
    const auto png = give("shot.png");
    CHECK(png.images.size() == 1 && png.images[0].kind == "image/png" && png.images[0].width == 2000 &&
          png.images[0].height == 714 && png.scaled.size() == 1 && png.refused.empty() && walled == 1);
    // No harness takes one: the AI is given its path alone, and nothing is said, as in v1.
    const auto heic = give("photo.heic");
    CHECK(heic.images.empty() && heic.scaled.empty() && heic.refused.empty() && walled == 1);
    // Smaller, and it still says which way up it is.
    CHECK(turned(phone) == 6);
    const auto jpeg = give("phone.jpg");
    CHECK(jpeg.images.size() == 1 && jpeg.images[0].kind == "image/jpeg" && jpeg.images[0].width == 2000 &&
          jpeg.images[0].height == 714 && turned(jpeg.images[0].bytes) == 6 && jpeg.scaled.size() == 1 && walled == 2);
    const auto broken = give("broken-phone.jpg");
    CHECK(broken.images.empty() && broken.refused.size() == 1 && walled == 3);
    // sips makes a black picture of a PNG with nothing but its size left, and says that it is well: v1 gave it too.
    const auto black = give("broken-shot.png");
    CHECK(black.images.size() + black.refused.size() == 1 && walled == 4);
    CHECK(fs::is_empty(config.work_dir));   // no copy left
    jobs->shutdown();
    fs::remove_all(room);
}
#endif

int this_machines_tool([[maybe_unused]] const char* keep) {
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
#if defined(__APPLE__)
    a_macs_pictures(config, state.parent_path() / "macs-room", keep);
#endif
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "tool") return this_machines_tool(argc > 2 ? argv[2] : nullptr);
    the_tools_arguments();
    the_tool_sees_a_copy_and_leaves_nothing();
    a_prompts_pictures_are_read_by_a_job();
    std::printf("engine image fitter: all passed\n");
    return 0;
}
