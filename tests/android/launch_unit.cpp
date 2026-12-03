// What the Android app reads at launch (src/android_launch.h), with no device: the launch intent's extras taken as the
// iOS app's arguments, the arguments read with every refusal, and the app's directories from the activity's paths. Run
// through qemu's user mode like every Android test (cmake/android.cmake). No time, no files, no network.
//
// Usage: android_launch_unit [CASE]   (no CASE: every case)

#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "android_launch.h"

namespace {

using nexus::android::AppDirs;
using nexus::android::Extra;
using nexus::android::LaunchArgs;

int failures = 0;

void expect(bool ok, const char* what, const std::string& detail = {}) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "  failed: %s%s%s\n", what, detail.empty() ? "" : ": ", detail.c_str());
}

std::string joined(const std::vector<std::string>& args) {
    std::string s;
    for (const auto& a : args) s += (s.empty() ? "" : " ") + a;
    return s;
}

// The extras become the arguments in the iOS app's order, whatever order the intent holds them in.
void extrasInOrder() {
    std::vector<std::string> args;
    std::string why;
    const bool ok = nexus::android::argsFromExtras(
        {{"ssh-port", "2222"}, {"server-command", "nexus-mock new"}, {"server", "me@studio"}}, &args, &why);
    expect(ok, "three extras are taken", why);
    expect(joined(args) == "--server me@studio --server-command nexus-mock new --ssh-port 2222", "their order",
        joined(args));
    args = {"left over"};
    expect(nexus::android::argsFromExtras({}, &args, &why) && args.empty(), "no extras, no arguments", joined(args));
}

// A key may carry the option's dashes, and a value is kept whole, spaces and all.
void extrasWithDashes() {
    std::vector<std::string> args;
    std::string why;
    const bool ok = nexus::android::argsFromExtras({{"--state", "/data/local/tmp/a b.state"}}, &args, &why);
    expect(ok && args.size() == 2 && args[0] == "--state" && args[1] == "/data/local/tmp/a b.state",
        "--state with dashes, its value whole", joined(args));
}

// lost is a flag: true gives --lost, false nothing, anything else is refused.
void lostIsAFlag() {
    std::vector<std::string> args;
    std::string why;
    expect(nexus::android::argsFromExtras({{"lost", "true"}, {"state", "s"}}, &args, &why) &&
        joined(args) == "--state s --lost", "lost true", joined(args));
    expect(nexus::android::argsFromExtras({{"lost", "false"}, {"state", "s"}}, &args, &why) &&
        joined(args) == "--state s", "lost false", joined(args));
    why.clear();
    expect(!nexus::android::argsFromExtras({{"lost", "yes"}}, &args, &why) && why.find("flag") != std::string::npos,
        "lost yes refused, saying it is a flag", why);
}

// An extra nexus does not take is refused by name, never dropped; so is one given twice.
void unknownAndTwiceRefused() {
    std::vector<std::string> args;
    std::string why;
    expect(!nexus::android::argsFromExtras({{"state", "s"}, {"tab", "2"}}, &args, &why) &&
        why.find("`tab`") != std::string::npos, "an unknown extra is refused by name", why);
    why.clear();
    expect(!nexus::android::argsFromExtras({{"state", "a"}, {"--state", "b"}}, &args, &why) &&
        why.find("twice") != std::string::npos, "state given twice is refused", why);
}

// The arguments as main_ios.cpp reads them.
void argumentsRead() {
    LaunchArgs read;
    std::string why;
    expect(nexus::android::parseLaunchArgs({}, &read, &why) && read.state.empty() && read.server.empty() &&
        read.sshPort == 22 && !read.lost, "no arguments: the defaults", why);
    expect(nexus::android::parseLaunchArgs({"--server", "me@studio", "--server-command", "nexus-mock new",
        "--ssh-port", "65535"}, &read, &why) && read.server == "me@studio" && read.serverCommand == "nexus-mock new" &&
        read.sshPort == 65535, "server, command and port", why);
    expect(nexus::android::parseLaunchArgs({"--state", "/x.state", "--lost"}, &read, &why) && read.state == "/x.state" &&
        read.lost, "state and lost", why);
}

// Every refusal says why.
void argumentsRefused() {
    const std::vector<std::pair<std::vector<std::string>, const char*>> cases{
        {{"--ssh-port", "0"}, "--ssh-port"},
        {{"--ssh-port", "65536"}, "--ssh-port"},
        {{"--ssh-port", "22x"}, "--ssh-port"},
        {{"--ssh-port", "-1"}, "--ssh-port"},
        {{"--ssh-port", ""}, "--ssh-port"},
        {{"--ssh-port", "000022"}, "--ssh-port"},
        {{"--server"}, "takes a value"},
        {{"--lost"}, "--lost needs --state"},
        {{"--state", "s", "--server", "h"}, "without --server"},
        {{"--state", "s", "--server-command", "w"}, "without --server"},
        {{"--state", ""}, "takes a file"},
        {{"--tab", "1"}, "not an option"},
    };
    for (const auto& [args, says] : cases) {
        LaunchArgs read;
        std::string why;
        const bool ok = nexus::android::parseLaunchArgs(args, &read, &why);
        expect(!ok && why.find(says) != std::string::npos, ("refused: " + joined(args)).c_str(), why);
    }
}

// The app's directories: HOME is the files directory, no_backup its sibling, the public line in the external one.
void directories() {
    AppDirs dirs;
    std::string why;
    expect(nexus::android::appDirs("/data/user/0/com.robotgamedevelopers.nexus/files",
        "/storage/emulated/0/Android/data/com.robotgamedevelopers.nexus/files/", &dirs, &why), "the system's paths", why);
    expect(dirs.home == "/data/user/0/com.robotgamedevelopers.nexus/files", "home", dirs.home);
    expect(dirs.noBackup == "/data/user/0/com.robotgamedevelopers.nexus/no_backup", "no_backup", dirs.noBackup);
    expect(dirs.publicCopy ==
        "/storage/emulated/0/Android/data/com.robotgamedevelopers.nexus/files/nexus-ssh-key.pub", "public copy",
        dirs.publicCopy);
    expect(nexus::android::appDirs("/data/data/p/files/", nullptr, &dirs, &why) && dirs.home == "/data/data/p/files" &&
        dirs.noBackup == "/data/data/p/no_backup" && dirs.publicCopy.empty(), "a trailing slash, and no external path",
        dirs.noBackup);
}

void directoriesRefused() {
    AppDirs dirs;
    for (const char* path : {static_cast<const char*>(nullptr), "", "files", "/files", "data/user/0/p/files"}) {
        std::string why;
        expect(!nexus::android::appDirs(path, "/ext", &dirs, &why) && !why.empty(),
            (std::string("refused: ") + (path ? path : "null")).c_str(), why);
    }
}

// The activity's own extras (NexusActivity.java) are checked and give no argument; a value it does not know is refused.
void activityExtras() {
    std::vector<std::string> args;
    std::string why;
    expect(nexus::android::argsFromExtras({{"orientation", "portrait"}, {"hide-bars", "navigation"}, {"state", "s"}},
        &args, &why) && joined(args) == "--state s", "orientation and hide-bars give no argument", joined(args) + why);
    expect(nexus::android::argsFromExtras({{"orientation", "landscape"}, {"hide-bars", "all"}}, &args, &why) &&
        args.empty(), "landscape and all", joined(args) + why);
    why.clear();
    expect(!nexus::android::argsFromExtras({{"orientation", "sideways"}}, &args, &why) &&
        why.find("portrait or landscape") != std::string::npos, "an orientation it does not know is refused", why);
    why.clear();
    expect(!nexus::android::argsFromExtras({{"hide-bars", "status"}}, &args, &why) &&
        why.find("navigation or all") != std::string::npos, "a hide-bars it does not know is refused", why);
}

} // namespace

int main(int argc, char** argv) {
    const std::vector<std::pair<const char*, std::function<void()>>> cases{
        {"extrasInOrder", extrasInOrder},
        {"extrasWithDashes", extrasWithDashes},
        {"lostIsAFlag", lostIsAFlag},
        {"unknownAndTwiceRefused", unknownAndTwiceRefused},
        {"argumentsRead", argumentsRead},
        {"argumentsRefused", argumentsRefused},
        {"directories", directories},
        {"directoriesRefused", directoriesRefused},
        {"activityExtras", activityExtras},
    };
    int ran = 0;
    for (const auto& [name, run] : cases) {
        if (argc > 1 && std::strcmp(argv[1], name) != 0) continue;
        const int before = failures;
        run();
        ++ran;
        std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
    }
    if (ran == 0) {
        std::fprintf(stderr, "android_launch_unit: no case named %s\n", argc > 1 ? argv[1] : "");
        return 1;
    }
    return failures == 0 ? 0 : 1;
}
