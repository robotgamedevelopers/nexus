// What the Android app reads at launch, apart from the activity it reads it from (main_android.cpp), so that it is
// tested without a device: the launch intent's extras taken as the command line the iOS app takes (main_ios.cpp), that
// command line read, and the app's directories from the ones the system gives a NativeActivity. Pure: no JNI, no
// files, no environment.
//
// The intent's extras are the arguments, each extra's key an option and its value the option's value, as
// `adb shell am start` gives them:
//
//   am start -n com.robotgamedevelopers.nexus/android.app.NativeActivity --es state /path/to/file.state [--ez lost true]
//   am start -n ... [--es server user@host] [--es server-command 'words'] [--es ssh-port 2222 | --ei ssh-port 2222]
//
// A key may also be written with the option's dashes (`--es --state FILE`).

#pragma once

#include <string>
#include <vector>

namespace nexus::android {

// One extra of the launch intent: its key, and its value as Java's String.valueOf gives it (an int extra's digits,
// a boolean's "true" or "false").
struct Extra {
    std::string key;
    std::string value;
};

// The extras as the arguments main_ios.cpp reads: `--state FILE`, `--lost`, `--server USER@HOST`,
// `--server-command WORDS` and `--ssh-port N`, in that order whatever order the extras came in. `lost` is a flag: its
// value "true" gives `--lost`, "false" nothing. False, with `why` naming the extra and what it takes, for a key that is
// none of these, a key given twice (with dashes and without), or `lost` that is neither "true" nor "false".
bool argsFromExtras(const std::vector<Extra>& extras, std::vector<std::string>* args, std::string* why);

// What the app was launched to do, read from the arguments as main_ios.cpp reads its own.
struct LaunchArgs {
    std::string state;              // --state FILE: show this server state file; empty: none
    std::string server;             // --server USER@HOST; empty: the config's, or the one the person gives
    std::string serverCommand;      // --server-command WORDS; empty: the config's, or nexus-server new
    int sshPort = 22;               // --ssh-port N
    bool lost = false;              // --lost: the state file as once the server is lost
};

// Reads `args`. False, with `why` saying what is wrong, for an option it does not know or one without its value, a port
// that is not a whole number from 1 to 65535, --lost without --state, or --state with --server or --server-command.
bool parseLaunchArgs(const std::vector<std::string>& args, LaunchArgs* out, std::string* why);

// Where the app keeps its files, from the activity's internal and external data paths (ANativeActivity's
// internalDataPath and externalDataPath, the app's filesDir and its external files directory).
struct AppDirs {
    std::string home;               // HOME for the client home (client_home.h): the app's files directory
    std::string noBackup;           // the device's ssh key and known hosts (inapp_ssh.h): noBackupFilesDir, `no_backup`
                                    // beside the files directory, which no backup ever copies
    std::string publicCopy;         // where the key's public line is copied for the person: in the external files
                                    // directory, which `adb pull` reads; empty when the system gave none
};

// The app's directories. False, with why, when the internal data path is missing, is not absolute, or has no
// directory above it for no_backup to stand in.
bool appDirs(const char* internalDataPath, const char* externalDataPath, AppDirs* out, std::string* why);

// The narrowest window, in the frame's logical pixels (Android's density-independent pixels), that takes the regular
// width's column (style.h kRegularWidthColumn), as an iPad's regular size class does: 600, Android's own line between a
// phone and a tablet (sw600dp).
constexpr float kRegularWidthDp = 600;

// Whether a window `width` logical pixels wide is regular width.
bool regularWidthAt(float width);

} // namespace nexus::android
