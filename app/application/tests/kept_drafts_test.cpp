#include "kept_drafts.h"

#include <cstdlib>
#include <filesystem>
#include <iostream>

using nexus::app::application::KeptDrafts;
namespace platform = nexus::core::platform;

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::cerr << "line " << __LINE__ << ": " << #expression << '\n'; \
        return 1; \
    } \
} while (false)

int main(int argc, char** argv) {
    CHECK(argc == 2);
    const auto dir = std::filesystem::path(argv[1]) /
        ("kept-drafts-test-" + std::to_string(platform::current_process_id()));
    CHECK(std::filesystem::create_directory(dir));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } cleanup{dir};

    const auto path = (dir / "kept-drafts.txt").string();
    const auto lock_path = (dir / "kept-drafts.lock").string();
    const std::string first("a\n\0b", 4);
    const std::string second = "second\n";
    std::string text;
    {
        KeptDrafts left(path);
        KeptDrafts right(path);
        CHECK(left.read("server", "alpha", text).ok() && text.empty());
        CHECK(right.read("server", "alpha", text).ok() && text.empty());
        CHECK(left.keep("server", "alpha", first).ok());
        CHECK(left.read("server", "alpha", text).ok() && text == first);
        CHECK(right.keep("server", "alpha", second).ok());
        CHECK(left.acknowledge("server", "alpha", text).ok());
        CHECK(right.keep("server", "beta", "other AI").ok());
        CHECK(right.keep("other-server", "alpha", "other server").ok());
    }
    KeptDrafts restarted(path);
    CHECK(restarted.read("server-alias", "alpha", text).ok() && text.empty());
    CHECK(restarted.read("other-server", "alpha", text).ok() && text == "other server");
    CHECK(restarted.read("server", "beta", text).ok() && text == "other AI");
    CHECK(restarted.read("server", "alpha", text).ok() && text == first + "\n\n" + second);
    CHECK(restarted.acknowledge("server", "alpha", text).ok());
    CHECK(restarted.read("server", "alpha", text).ok() && text.empty());

    platform::Lock lock;
    CHECK(platform::Lock::try_acquire(lock_path, lock).ok());
    CHECK(restarted.keep("server", "alpha", first).code == platform::Code::busy);
    lock.release();
    CHECK(restarted.keep("server", "alpha", first).ok());
    CHECK(restarted.keep("server", "alpha", first).ok());
    CHECK(restarted.read("server", "alpha", text).ok() && text == first);
    CHECK(restarted.keep("server", "bad ai", first).code == platform::Code::invalid);

    const std::string legacy = "nexus kept drafts 2\ndraft server alpha 3\na\nb\n";
    CHECK(platform::durable_replace(path, legacy.data(), legacy.size()).ok());
    CHECK(restarted.read("server", "alpha", text).ok() && text == "a\nb");
    const std::string truncated = legacy.substr(0, legacy.size() - 1);
    CHECK(platform::durable_replace(path, truncated.data(), truncated.size()).ok());
    CHECK(restarted.read("server", "alpha", text).code == platform::Code::invalid);
    CHECK(restarted.keep("server", "alpha", second).code == platform::Code::invalid);
    CHECK(platform::read_file(path, 1024, text).ok() && text == truncated);
    return 0;
}
