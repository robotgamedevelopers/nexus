#include "app/engine/image_fitter.h"

#include "app/engine/wall_enforcer.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <utility>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {
namespace {

constexpr const char* kSeat = "nexus-image-fit";
constexpr std::uint64_t kToolMs = 120'000;

std::uint64_t steady_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

const char* extension(const std::string& kind) {
    if (kind == "image/jpeg") return "jpg";
    if (kind == "image/gif") return "gif";
    if (kind == "image/webp") return "webp";
    return "png";
}

} // namespace

std::string find_image_tool(const std::function<bool(const std::string&)>& is_program) {
#if defined(__APPLE__)
    if (is_program("/usr/bin/sips")) return "/usr/bin/sips";
#endif
    for (const char* name : {"magick", "convert"}) {
        for (const char* dir : {"/usr/bin/", "/usr/local/bin/", "/opt/homebrew/bin/"}) {
            if (is_program(std::string(dir) + name)) return std::string(dir) + name;
        }
    }
    return {};
}

std::vector<std::string> image_tool_argv(const std::string& tool, const std::string& in, const std::string& out,
                                         std::uint32_t side, const std::string& to) {
    const bool jpeg = to == "image/jpeg";
    const std::string n = std::to_string(side);
    std::vector<std::string> argv{tool};
    const auto add = [&argv](std::initializer_list<std::string> more) { argv.insert(argv.end(), more); };
    if (tool.size() >= 5 && tool.compare(tool.size() - 5, 5, "/sips") == 0) {
        add({"-s", "format", jpeg ? "jpeg" : "png"});
        if (jpeg) add({"-s", "formatOptions", "85"});
        add({"-Z", n, in, "--out", out});
    } else {
        add({in + "[0]", "-auto-orient", "-resize", n + "x" + n + ">"});
        if (jpeg) add({"-quality", "85"});
        add({out});
    }
    return argv;
}

drivers::ImageScaler host_image_scaler(std::string tool, std::string work_dir, ImageToolWall wall,
                                       std::shared_ptr<WalledProcessBackend> backend,
                                       const std::atomic<bool>& cancel_requested) {
    auto png = drivers::png_scaler();
    return [tool = std::move(tool), work_dir = std::move(work_dir), wall = std::move(wall), backend = std::move(backend),
            png = std::move(png), &cancel_requested](const drivers::ImageBytes& bytes, const std::string& kind,
                                                     std::uint32_t side, const std::string& to) {
        namespace fs = std::filesystem;
        if (auto own = png(bytes, kind, side, to); !own.empty()) return own;
        drivers::ImageBytes none;
        if (tool.empty() || work_dir.empty() || !wall || !backend || cancel_requested.load()) return none;
#if defined(_WIN32)
        return none;
#else
        // The copy, never the AI's file, which the AI may change meanwhile, in a folder that is this run's alone.
        std::error_code ec;
        fs::create_directories(work_dir, ec);
        fs::permissions(work_dir, fs::perms::owner_all, ec);
        std::string dir = work_dir + "/run-XXXXXX";
        if (::mkdtemp(dir.data()) == nullptr) return none;
        struct Gone {
            const std::string& dir;
            ~Gone() {
                std::error_code ignored;
                fs::remove_all(dir, ignored);
            }
        } gone{dir};
        const std::string in = dir + "/in." + extension(kind);
        const std::string out = dir + "/out." + extension(to);
        std::FILE* f = std::fopen(in.c_str(), "wbx");
        if (f == nullptr) return none;
        const bool wrote = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
        if (std::fclose(f) != 0 || !wrote) return none;

        WalledPreparedSpawn run;
        run.argv = image_tool_argv(tool, in, out, side, to);
        run.base_environment = {"PATH=/usr/bin:/bin", "HOME=" + dir, "TMPDIR=" + dir};
        if (const auto walled = wall(run.argv, run.base_environment, run.preserve_fds); !walled.ok()) {
            std::fprintf(stderr, "nexus engine: a picture was not scaled: %s\n", walled.what.c_str());
            return none;
        }
        run.working_directory = dir;
        WalledBackendCallbacks callbacks;
        callbacks.now_ms = steady_ms;
        WalledBackendOutcome ended;
        const auto ran = backend->execute(run, {}, steady_ms() + kToolMs, cancel_requested, callbacks, ended);
        if (!ran.ok() || !ended.launched || ended.timed_out || ended.cancelled || ended.signaled || ended.exit_code != 0)
            return none;
        std::string made;
        if (!core::platform::read_file(out, drivers::kPasteBytes, made).ok()) return none;
        return drivers::ImageBytes(made.begin(), made.end());
#endif
    };
}

drivers::DriverSessionManager::ImageFitter make_image_fitter(std::weak_ptr<AsyncJobCoordinator> jobs,
                                                             ImageFitterConfig config) {
    return [jobs = std::move(jobs), config = std::move(config)](
               drivers::DriverSessionManager::PromptImagesJob job, std::function<void(drivers::PromptImages)> done) {
        const auto pool = jobs.lock();
        if (!pool) return false;
        auto result = std::make_shared<drivers::PromptImages>();
        AsyncJobSpec spec;
        spec.ai_name = kSeat;
        spec.conn = pool->ensure_connection(kImageFitConnection);
        spec.tool_name = "pictures of a prompt";
        spec.work = [job = std::move(job), config, result](const std::atomic<bool>& cancel) {
            *result = drivers::fit_prompt_images(
                drivers::read_prompt_images(job.prompt, job.cwd),
                host_image_scaler(config.tool, config.work_dir, config.wall, config.backend, cancel));
            return std::string("read");
        };
        // The worker's result is looked at only when the worker returned; a job ended otherwise gave nothing.
        spec.on_reply = [result, done](std::string how) {
            drivers::PromptImages images;
            if (how == "read") images = std::move(*result);
            else images.refused.push_back("the files pasted with this prompt could not be read (" + how + ")");
            done(std::move(images));
        };
        spec.make_error_reply = [](const std::string& error) { return "failed: " + error; };
        spec.make_cancel_reply = [] { return std::string("cancelled"); };
        spec.make_stop_reply = [] { return std::string("stopped"); };
        spec.make_timeout_reply = [] { return std::string("out of time"); };
        return pool->submit(std::move(spec)).ok();
    };
}

ImageFitterConfig host_image_fitter_config(const PlatformWallEnforcer& wall, const std::string& state_dir) {
    ImageFitterConfig config;
    config.tool = find_image_tool([](const std::string& path) {
#if defined(_WIN32)
        (void)path;
        return false;
#else
        struct stat st{};
        return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::access(path.c_str(), X_OK) == 0;
#endif
    });
    std::error_code ec;
    const auto real = std::filesystem::weakly_canonical(state_dir, ec);
    if (!ec) config.work_dir = (real / "work" / kSeat).string();
    config.wall = [&wall](std::vector<std::string>& argv, std::vector<std::string>& env, std::vector<int>& fds) {
        jobs::WallSpec spec;
        spec.profile_id = kSeat;  // its work directory, state_dir/work/<seat>, is all it can write; no network
        return wall.wrap_argv(spec, {}, argv, env, false, fds);
    };
    config.backend = make_os_walled_process_backend();
    return config;
}

} // namespace nexus::app::engine
