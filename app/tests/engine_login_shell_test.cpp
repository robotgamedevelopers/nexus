// The PATH a server takes when no shell started it (functional: shells of this test's own, real processes):
//   login_shell_path as a login shell, and with one whose startup never ends.
//   vendor_login: a provider's sign-in program gets that PATH, but for what its wall does not let it read.
#include "app/engine/shell_setup.h"
#include "app/engine/sign_in_runner.h"
#include "core/tests/check.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#if !defined(_WIN32)
#include <sys/stat.h>

namespace {

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;

std::string script(const fs::path& at, const std::string& text) {
    std::ofstream(at, std::ios::binary | std::ios::trunc) << text;
    ::chmod(at.c_str(), 0755);
    return at.string();
}

void test_the_login_shell() {
    const fs::path dir = fs::canonical(fs::current_path());
    std::atomic<bool> cancel{false};
    const auto login = script(dir / "login", "#!/bin/sh\n[ \"$1\" = -l ] || exit 3\nshift\nPATH=/of/the/login:$PATH\n"
                                             "export PATH\nexec /bin/sh \"$@\"\n");
    CHECK(engine::login_shell_path(login, dir.string(), "pat", cancel, 20000, true).compare(0, 14, "/of/the/login:") == 0);
    const auto tcsh = script(dir / "tcsh", "#!/bin/sh\n[ \"$1\" = -c ] || exit 1\nPATH=/of/tcsh:$PATH\nexport PATH\nexec /bin/sh \"$@\"\n");
    CHECK(engine::login_shell_path(tcsh, dir.string(), "pat", cancel, 20000, true).compare(0, 9, "/of/tcsh:") == 0);
    const auto hangs = script(dir / "hangs", "#!/bin/sh\nsleep 600\n");
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(engine::login_shell_path(hangs, dir.string(), "pat", cancel, 500, true).empty());
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(20));
}

void test_the_sign_in_program() {
    const auto login = engine::vendor_login(nexus::app::drivers::Harness::Codex, nexus::app::signin::LoginJob::How::Vendor,
                                            nexus::app::signin::LoginJob::Step::SignIn, false, "/usr/lib/codex/bin/codex", "/stage", "",
                                            {{"USER", "pat"}, {"PATH", "/home/pat/sdk/bin:/usr/local/bin:/usr/bin"}});
    CHECK(login.has_value());
    if (login) CHECK(login->env.at("PATH") == "/stage/bin:/usr/lib/codex/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin");
}

}  // namespace
#endif

int main() {
#if !defined(_WIN32)
    test_the_login_shell();
    test_the_sign_in_program();
#else
    CHECK(true);
#endif
    return check::finish("engine_login_shell_test");
}
