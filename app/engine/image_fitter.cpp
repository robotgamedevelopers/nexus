#include "app/engine/image_fitter.h"

#include "app/engine/wall_enforcer.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <utility>

#if !defined(_WIN32)
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {
namespace {

// No AI can have this name (a name starts with no '.': app/bus/addressing.cpp valid_ai_name).
constexpr std::string_view kRun = ".picture-";
constexpr const char* kSeat = ".pictures";

const char* extension(const std::string& kind) {
    if (kind == "image/jpeg") return "jpg";
    if (kind == "image/gif") return "gif";
    if (kind == "image/webp") return "webp";
    return "png";
}

struct Descriptors {
    std::vector<int> fds;
    ~Descriptors() {
#if !defined(_WIN32)
        for (const int fd : fds) (void)::close(fd);
#endif
    }
};

} // namespace

std::uint64_t image_fitter_steady_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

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

drivers::ImageScaler host_image_scaler(const ImageFitterConfig& config, std::uint64_t deadline_steady_ms,
                                       const std::atomic<bool>& cancel_requested) {
    const auto png = drivers::png_scaler([deadline_steady_ms, &cancel_requested] {
        return cancel_requested.load() || image_fitter_steady_ms() >= deadline_steady_ms;
    });
    const auto tool = [config, deadline_steady_ms, &cancel_requested](const drivers::ImageBytes& bytes, const std::string& kind,
                                                                      std::uint32_t side, const std::string& to) {
        namespace fs = std::filesystem;
        drivers::ImageBytes none;
        if (config.tool.empty() || config.work_dir.empty() || !config.wall || !config.backend) return none;
#if defined(_WIN32)
        (void)bytes, (void)kind, (void)side, (void)to, (void)deadline_steady_ms, (void)cancel_requested;
        return none;
#else
        if (cancel_requested.load() || image_fitter_steady_ms() >= deadline_steady_ms) return none;
        // The copy, never the AI's file, which the AI may change meanwhile, in a folder that is this run's alone.
        std::error_code ec;
        fs::create_directories(config.work_dir, ec);
        std::string dir = config.work_dir + "/" + std::string(kRun) + "XXXXXX";
        if (::mkdtemp(dir.data()) == nullptr) return none;
        struct Gone {
            const std::string& dir;
            ~Gone() {
                std::error_code ignored;
                fs::remove_all(dir, ignored);
                // And the tmp folder the wall made for this run's seat.
                fs::remove_all(fs::path(dir).parent_path().parent_path() / "tmp" / fs::path(dir).filename(), ignored);
            }
        } gone{dir};
        const std::string in = dir + "/in." + extension(kind);
        const std::string out = dir + "/out." + extension(to);
        const int fd = ::open(in.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0) return none;
        std::size_t put = 0;
        while (put < bytes.size()) {
            const ssize_t n = ::write(fd, bytes.data() + put, bytes.size() - put);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            put += static_cast<std::size_t>(n);
        }
        if (::close(fd) != 0 || put != bytes.size()) return none;

        WalledPreparedSpawn run;
        run.argv = image_tool_argv(config.tool, in, out, side, to);
        run.base_environment = {"PATH=/usr/bin:/bin", "HOME=" + dir, "TMPDIR=" + dir};
        Descriptors kept;
        const auto walled = config.wall(dir, run.argv, run.base_environment, run.preserve_fds);
        kept.fds = run.preserve_fds;
        if (!walled.ok()) {
            std::fprintf(stderr, "nexus engine: a picture was not scaled: %s\n", walled.what.c_str());
            return none;
        }
        run.working_directory = dir;
        WalledBackendCallbacks callbacks;
        callbacks.now_ms = image_fitter_steady_ms;
        WalledBackendOutcome ended;
        const auto ran = config.backend->execute(run, {}, deadline_steady_ms, cancel_requested, callbacks, ended);
        if (!ran.ok() || !ended.launched || ended.timed_out || ended.cancelled || ended.signaled || ended.exit_code != 0)
            return none;
        std::string made;
        if (!core::platform::read_file(out, drivers::kPasteBytes, made).ok()) return none;
        return drivers::ImageBytes(made.begin(), made.end());
#endif
    };
    return [png, tool](const drivers::ImageBytes& bytes, const std::string& kind, std::uint32_t side, const std::string& to) {
        auto made = tool(bytes, kind, side, to);
        return made.empty() ? png(bytes, kind, side, to) : made;
    };
}

drivers::DriverSessionManager::ImageFitter make_image_fitter(std::weak_ptr<AsyncJobCoordinator> jobs,
                                                             ImageFitterConfig config, std::function<std::uint64_t()> now_ms) {
    return [jobs = std::move(jobs), config = std::move(config), now_ms = std::move(now_ms)](
               drivers::DriverSessionManager::PromptImagesJob job, std::function<void(drivers::PromptImages)> done) {
        const auto pool = jobs.lock();
        if (!pool) return false;
        auto result = std::make_shared<drivers::PromptImages>();
        AsyncJobSpec spec;
        spec.ai_name = kSeat;
        spec.conn = pool->ensure_connection(kImageFitConnection);
        spec.tool_name = "pictures of a prompt";
        spec.started_at_ms = now_ms();
        spec.deadline_ms = spec.started_at_ms + kImageJobMs;
        spec.work = [job = std::move(job), config, result](const std::atomic<bool>& cancel) {
            const std::uint64_t deadline = image_fitter_steady_ms() + kImageFitMs;
            const drivers::StopFn stop = [&cancel, deadline] {
                return cancel.load() || image_fitter_steady_ms() >= deadline;
            };
            *result = drivers::fit_prompt_images(drivers::read_prompt_images(job.prompt, job.cwd, stop),
                                                 drivers::image_loader(job.cwd),
                                                 host_image_scaler(config, deadline, cancel), stop);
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
    if (!ec) config.work_dir = (real / "work").string();
    for (const char* place : {"work", "tmp"}) {
        std::error_code gone;
        for (std::filesystem::directory_iterator it(real / place, gone), end; !gone && it != end; it.increment(gone)) {
            const std::string name = it->path().filename().string();
            std::error_code ignored;
            if (name.compare(0, kRun.size(), kRun) == 0) std::filesystem::remove_all(it->path(), ignored);
        }
    }
    config.wall = [&wall](const std::string& dir, std::vector<std::string>& argv,
                                                         std::vector<std::string>& env, std::vector<int>& fds) {
        // A seat of this run's own: its folder and its tmp are all it can write; no network.
        jobs::WallSpec spec;
        spec.profile_id = std::filesystem::path(dir).filename().string();
        return wall.wrap_argv(spec, dir, argv, env, false, fds);
    };
    config.backend = make_os_walled_process_backend();
    return config;
}

} // namespace nexus::app::engine
