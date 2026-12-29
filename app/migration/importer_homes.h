// The vendor CLIs' own homes (docs/design/import-decisions.md, kind 5): what of <v1>/harness/<provider>/<account>/ goes to
// which AI's <to>/harness/<provider>/<ai>/, and which conversation each session goes on in. Worked out once here, for the
// kind that copies the files (importer_homes.cpp) and the one that writes the sessions (importer_sessions.cpp).
#pragma once

#include "importer.h"
#include "v1_types.h"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::migration {

// The name a vendor CLI gives the folder it files a working directory's conversations under: Claude's (v1.0.80
// drivers/claude/src/session-title.ts:37 projectFolder), and Grok's (percent-encoded:
// drivers/rpc/fixtures/grok-1.0.92-goal-pause.json).
[[nodiscard]] std::string claude_folder(std::string_view dir);
[[nodiscard]] std::string grok_folder(std::string_view dir);

// The home of an AI's harness on an account, relative to v2's state directory (the paths of drivers/rooms.h harness_home): the
// AI's first home for the account it starts on, `first` (first_accounts below), and for every other account one of that account's
// own. Claude's is one for all: it is given its account's token at each start, and none is in its home. The one place here that names it.
[[nodiscard]] std::string v2_harness_home(std::string_view provider, std::string_view ai, std::string_view account, std::string_view first);
// The directory v2 starts a session's harness in, by which Claude and Grok file its conversation: the one place here that
// says it.
[[nodiscard]] std::string v2_start_dir(std::string_view provider, const std::string& home, const std::string& to_root,
                                       const std::string& project_dir);

// Whether a file of that name is a sign-in, or may be one: never copied, wherever it is. More names say so among the
// settings (`setting`) than among a conversation's own files, where one left out would be missed.
[[nodiscard]] bool sign_in_file(std::string_view name, bool setting);

// Whether a session goes on in v1's own conversation at its first turn, or why it starts afresh (v1.0.80
// src/server/supervisor.cpp:2183-2212, for the first three).
enum class HomeResume : std::uint8_t {
    None,            // v1 had no conversation to go on in
    Resume,
    OtherAccount,    // it belongs to another account than the session's
    NoAccount,       // v1 did not record whose it is
    OtherDirectory,  // it was held in another directory than the session's instance has now
    NotFound,        // its files are not in the account's home
    V1Running,       // v1 is still running: its homes are read only by the import at the switch
};

struct HomeSession {
    HomeResume resume = HomeResume::None;
    std::string dir;  // the directory v2 runs it in; empty: <to>/work/<ai>
};

// One file to carry. Its place depends on --to where its folder is named for a directory under it.
struct HomeFile {
    std::string from;  // relative to v1's directory
    std::string ai;
    std::string home;  // the AI's home it goes to (v2_harness_home)
    std::string head;  // relative to --to
    enum class Folder : std::uint8_t { None, Claude, Grok } folder = Folder::None;
    std::string dir;   // what the folder is named for; empty: <to>/work/<ai>
    std::string tail;
    bool setting = false;  // the person's settings, not a conversation
    bool link = false;     // a link, or a file with a second name, in a conversation's directory: carried, and not stamped
    bool tree = false;     // a whole directory of a conversation's: taken as it is, with nothing in it looked at
    std::vector<std::uint64_t> sessions;  // else, whose conversation it is of

    [[nodiscard]] std::string to(const std::string& to_root) const;
};

struct HomesPlan {
    std::map<std::uint64_t, HomeSession> sessions;
    std::vector<HomeFile> files;
    std::size_t sign_ins = 0;  // files left for their name
    std::vector<std::string> sign_in_settings;  // of those, the ones among the settings
    std::size_t links = 0;     // links and other things that are no file of their own, left
    std::size_t others = 0;    // conversations no session of v1 names, left
};

// The account a session of v1 runs on in v2, and its provider: its own while ais.json lists it, else the one ais.json gives
// the AI, for the session it goes on in or when that is of the session's harness (as the engine takes it, engine.cpp fill_roster_from_config). A closed or archived one keeps what it had.
struct SessionAccount {
    std::string account;
    std::string provider;  // empty when accounts.json does not name the account
};
[[nodiscard]] SessionAccount session_account(const V1Registry* roster, const V1SessionInfo& info, bool continuing);
// The instance a v1 session is on, when it is not its AI's default one: v1 writes the default's name into every session of an
// AI that has instances (src/sync/hub.cpp:3468-3470), and a session naming one ais.json no longer has is the default's too
// (hub.cpp:3486-3488).
[[nodiscard]] const V1Instance* other_instance(const V1Registry* roster, const V1SessionInfo& info);
// The session each AI goes on in: its lowest-numbered open one on the default instance.
[[nodiscard]] std::map<std::string, std::uint64_t> continuing_sessions(const V1StoreState& store, const V1Registry* roster);

// The account each AI of the roster starts on: that of the conversation it goes on in, else ais.json's for it. It is of any
// provider, or empty.
[[nodiscard]] std::map<std::string, std::string> first_accounts(const V1StoreState& store, const V1Registry& roster);

// Lists what it needs of v1's homes (read() only); reads no file but v1's config.
[[nodiscard]] Status plan_vendor_homes(V1Source& v1, const V1StoreState& store, const V1Registry* roster, HomesPlan& out);

}  // namespace nexus::app::migration
