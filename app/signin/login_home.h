// An account's home while a vendor signs it in (v1.0.80 drivers/rpc/nexus_rpc/enroll.py: enrollment_lock, prepare,
// recover, sweep_stages, staging_directory, Login.commit; and the account modules' staged_login).
//
// The vendor's program never touches the login that is there. It signs in into a directory of its own beside it (the
// stage), and only once its new login is whole, and confirmed where the vendor can confirm one, is it moved over the
// old one, by a rename. A record on the disk (the journal) says what is being moved, from before the move until after
// it, so that a run that was killed at any point is finished or given up by the next one, never left half way. A
// sign-in that ends without a login leaves the old one as it was.
//
// All of that lies in a directory of its own beside the home, `.signin-<its name>`, on the same disk: never in it. The
// home is an AI's, whose driver reads all of it and writes its vendor's directory there: in reach of it, a login that is
// refused in the end could be copied out of its stage, and the lock held for ever. What the AI does own is the place the
// login goes to: whatever it put in the way there is moved aside, by a rename in directories that are never followed
// through a link.
//
// Within its own run the person's new login takes the place of whatever is there by then: they signed in just now. One
// that a killed run left takes it only while the login it was made over is still there.
//
// One run at a time per home: open() takes a lock, held until the object goes.
//
// models/LoginJournal.tla is the model, bound to this code by tests/login_journal_walk.cpp. POSIX.
#pragma once

#include "vendor_login.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace nexus::app::signin {

class LoginHome {
public:
    enum class Confirmed : std::uint8_t { Yes, No, Unreachable };
    struct Env {
        // Whose sign-in this is. What a run of another account's left is given up, never finished: a login lands for the
        // account it was made for, or not at all.
        std::string account;
        std::function<std::uint64_t()> now_ms;      // the time of day, for a login that says when it ends
        // Asks the vendor whether the login in this stage is good (Muse: its subscription). Unset: a new login needs no
        // asking, and one that a killed run had still to ask about counts as out of reach.
        std::function<Confirmed(const std::string& stage)> confirm;
        // Whether this login is the one wanted here: login_status::kOk or why not. Unset: any whole login is.
        std::function<int(std::string_view raw)> accept;
        // Told before each change of the disk, by its name (the walk kills a run there).
        std::function<void(const char* change)> step;
        // Asked before each look at what a run left, by its name: an errno the disk answers instead, or 0. For the tests.
        std::function<int(const char* look)> look;
    };

    // Where a home's sign-ins are made.
    static std::string beside(const std::string& home);
    // The home of an account, and the directory beside it, each made private when it is not there. Null, with why, when
    // either is not a directory of this user's alone, or another run holds it. A provider whose login is no file in a home
    // (Claude) has the directory alone.
    static std::unique_ptr<LoginHome> open(const std::string& home, const std::string& provider, Env env, std::string* why);
    ~LoginHome();
    LoginHome(const LoginHome&) = delete;
    LoginHome& operator=(const LoginHome&) = delete;

    static constexpr int kAgain = -1;       // the disk is busy or full just now: the same call again, later

    // First: what a run before this one left. kOk: it had finished but for the move, and the account is signed in now.
    // kFailed: nothing was left, or it was given up; go on. A login the vendor still cannot be asked about is given up too:
    // the person is there to sign in again, and an account must never be held up by one. Every stage no record names is
    // removed. kAgain, or kNotKept with trouble(): the disk refused.
    int settle();
    // A stage for this run. Its path, or empty with why.
    std::string make_stage(std::string* why);
    const std::string& stage() const { return stage_path_; }
    // The vendor ended well, or may have: the stage's login takes its place. login_status, or kAgain.
    int commit();
    // The end of the run: its own stage goes, unless the record names it (the next run settles it then). So does the
    // object's end.
    void close();
    // The last error's words, for the server's log alone: never a path's content.
    const std::string& trouble() const { return trouble_; }

    // Removes the account's login (/logout): its home file where the provider keeps one, the journal's record
    // and every stage left behind, under the beside-directory's lock, as a sign-in's own run settles. A home, file or
    // record that is not there is success, as a logout removes what is there. "busy": a sign-in of this account holds
    // the lock; anything else is words for the logout's refusal.
    static std::string forget_login(const std::string& home, const std::string& provider);

    // The stamp of the login that is there; empty for none. For the tests and the walk.
    std::string login_stamp();
    // Whether a record is there. True as well when the disk could not say (`unread`, errno).
    bool journalled(bool* unread = nullptr) const;
    // The walk's alone: this run goes as a killed one does, cleaning nothing up.
    void killed() { stage_name_.clear(); }

private:
    struct Record {
        std::string prior;      // the stamp of the login before; empty: none
        std::string stamp;      // the new login's
        std::string stage;      // the stage's name
        std::string stage_id;   // and which directory that is
        std::string account;    // whose login it is
        bool confirming = false;
        std::string text(const std::string& provider) const;
    };
    LoginHome(int fd, int home, int lock, std::string path, std::string provider, Env env);
    void step(const char* change) const { if (env_.step) env_.step(change); }
    int look(const char* what) const { return env_.look ? env_.look(what) : 0; }
    int fail(const char* what, int err);
    // The stamp of the whole private login under `home_fd`, or empty. False: the disk could not be read now (errno).
    bool stamp_under(int home_fd, std::string& out, int* accepted = nullptr);
    bool stage_stamp(const std::string& name, std::string& out, int* accepted = nullptr);
    // The record, when there is a whole one. `unread`: the disk could not say just now whether there is.
    std::optional<Record> read_record(bool* unread = nullptr) const;
    bool publish(const Record& record);
    bool forget();
    // Whether the record's stage is there, as it was made. `unread`: the disk could not say just now (errno).
    bool staged(const Record& record, bool* unread = nullptr) const;
    int recover(bool own_run);
    int give_up(const Record& record, int status);
    bool promote(const Record& record);
    void remove_stage(const std::string& name);
    bool sweep();

    int fd_ = -1;       // the directory beside the home
    int home_ = -1;     // the home; -1 for a provider with no login file
    int lock_ = -1;
    std::string path_;
    std::string provider_;
    LoginFile file_;
    Env env_;
    std::string stage_name_;
    std::string stage_path_;
    std::string prior_;
    std::string published_;     // the stamp this run published
    bool confirmed_ = false;    // the vendor said yes in this run: never asked twice, as asking may make it a new key
    std::string trouble_;
};

// `n` random bytes as lower-case hex.
std::string random_hex(std::size_t n);

}  // namespace nexus::app::signin
