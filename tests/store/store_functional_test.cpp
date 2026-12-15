// Functional test of the server's durable state on the real filesystem, in the test's own working directory (ctest
// sets it to build/tests/store/functional): open, commit, reopen; then a child process that commits as fast as it can
// is killed with SIGKILL, and every step it had committed must be there when the store is opened again (at once: the
// dead child's lock is gone with it); then the store's lock itself (locks()).

#include "store/fs.h"
#include "store/store.h"

#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

using namespace nexus::store;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

#define CHECK_OK(expr)                                                                                       \
    do {                                                                                                     \
        Status s_ = (expr);                                                                                  \
        if (!s_.is_ok()) {                                                                                   \
            std::fprintf(stderr, "%s:%d: %s failed: %s\n", __FILE__, __LINE__, #expr, s_.message().c_str()); \
            ++failures;                                                                                      \
        }                                                                                                    \
    } while (0)

std::vector<Change> prompt(const std::string& text) {
    Change c;
    c.entry = Entry{0, text, true};
    return {c};
}

// The step that makes session 1, with ada.
std::vector<Change> made() {
    Change c;
    c.kind = Change::Kind::SetInfo;
    c.info = Info{"ada", "claude", "", "", ""};
    return {c};
}

void basic(Fs& fs) {
    std::unique_ptr<Store> s;
    OpenReport rep;
    CHECK_OK(Store::open(fs, "basic", {}, s, &rep));
    if (!s)
        return;
    CHECK(rep.fresh);
    CHECK_OK(s->commit(1, made()));
    CHECK_OK(s->commit(1, prompt("hello"), "w", 1));
    Change q;
    q.kind = Change::Kind::Enqueue;
    q.prompt = "queued";
    CHECK_OK(s->commit(1, std::vector<Change>{q}, "w", 2));
    s.reset();
    CHECK_OK(Store::open(fs, "basic", {}, s, &rep));
    if (!s)
        return;
    CHECK(!rep.fresh && rep.records == 3);
    CHECK(s->applied("w") == 2 && s->next_session() == 2);
    const Session* t = s->session(1);
    CHECK(t != nullptr && t->transcript.size() == 1 && t->transcript[0].text == "hello" && t->queue.size() == 1);
}

// The child: opens the store, makes session 1, and commits "m<i>" to it as window w's action i, for i = 1, 2, ...
// forever, writing i to the pipe after each commit returns Ok (what the server would then acknowledge).
[[noreturn]] void child(int fd) {
    std::unique_ptr<Fs> fs = make_posix_fs();
    std::unique_ptr<Store> s;
    StoreOptions options;
    options.compact_bytes = 2000;  // compactions happen while it runs, so a kill can land in one
    if (!Store::open(*fs, "killed", options, s).is_ok())
        _exit(3);
    if (!s->commit(1, made()).is_ok()) {
        _exit(4);
    }
    for (std::uint64_t i = 1;; ++i) {
        if (!s->commit(1, prompt("m" + std::to_string(i)), "w", i).is_ok()) {
            _exit(4);
        }
        if (write(fd, &i, sizeof i) != sizeof i)
            _exit(5);
    }
}

void kill_and_reopen() {
    for (int round = 0; round < 3; ++round) {
        int fds[2];
        CHECK(pipe(fds) == 0);
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (pid == 0) {
            close(fds[0]);
            child(fds[1]);
        }
        close(fds[1]);
        std::uint64_t acked = 0;
        std::uint64_t got = 0;
        // past 30 + 20 * round commits, kill it wherever it is
        while (acked < 30 + 20 * std::uint64_t(round) && read(fds[0], &got, sizeof got) == sizeof got)
            acked = got;
        kill(pid, SIGKILL);
        int status = 0;
        waitpid(pid, &status, 0);
        close(fds[0]);
        CHECK(WIFSIGNALED(status));

        std::unique_ptr<Fs> fs = make_posix_fs();
        std::unique_ptr<Store> s;
        StoreOptions options;
        options.compact_bytes = 2000;
        OpenReport rep;
        CHECK_OK(Store::open(*fs, "killed", options, s, &rep));
        if (!s)
            return;
        // every committed step is there, in order, from the start, and the counter agrees with the transcript
        const Session* t = s->session(1);
        std::size_t n = t == nullptr ? 0 : t->transcript.size();
        CHECK(n >= acked);
        CHECK(s->applied("w") == n);
        for (std::size_t i = 0; i < n; ++i)
            CHECK(t->transcript[i].text == "m" + std::to_string(i + 1));
        std::printf("round %d: %llu committed, %zu recovered, %llu bytes of torn tail cut\n", round,
                    static_cast<unsigned long long>(acked), n, static_cast<unsigned long long>(rep.cut_bytes));
        s.reset();
        std::filesystem::remove_all("killed");
    }
}

// The store's lock on the real filesystem (flock on the store's directory, PosixFs::lock): no lock file is made; a
// second writer is Busy at once, in this process or another, and by any name the directory is reached by; a reader is
// refused while a writer holds it and changes and makes nothing; a writer waits for readers only, and past the wait
// fails (never Busy, which is another writer); the holder of a directory moved aside goes on writing in it, never in a
// new directory made at its old name; the refusals where locks cannot be trusted; and a holder killed with SIGKILL
// leaves no lock behind (that is kill_and_reopen, which opens again at once).
void locks() {
    std::unique_ptr<Fs> fs = make_posix_fs();
    std::unique_ptr<Store> a;
    CHECK_OK(Store::open(*fs, "locked", {}, a));
    if (!a) {
        return;
    }
    CHECK_OK(a->commit(1, made()));
    // The lock is the directory's: nothing is made for it.
    CHECK(!std::filesystem::exists("locked/lock"));
    // A second open, on a descriptor of its own: Busy, whether in this process or a child.
    std::unique_ptr<Fs> fs2 = make_posix_fs();
    std::unique_ptr<Store> b;
    Status busy = Store::open(*fs2, "locked", {}, b);
    CHECK(busy.code() == Status::Code::Busy && b == nullptr);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        std::unique_ptr<Fs> cfs = make_posix_fs();
        std::unique_ptr<Store> c;
        _exit(Store::open(*cfs, "locked", {}, c).code() == Status::Code::Busy ? 0 : 1);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    // The same directory by another name (a symbolic link to it from elsewhere, as a second server directory whose
    // store is a link would reach it): the one lock, Busy.
    std::filesystem::remove_all("elsewhere");
    std::filesystem::create_directory("elsewhere");
    std::filesystem::create_directory_symlink(std::filesystem::absolute("locked"), "elsewhere/store");
    CHECK(Store::open(*fs2, "elsewhere/store", {}, b).code() == Status::Code::Busy && b == nullptr);
    // A reader while the writer has it: refused, nothing read, nothing made.
    MemFs copy;
    std::unique_ptr<Store> r;
    CHECK(Store::inspect(*fs2, "locked", copy, r).code() == Status::Code::Busy && r == nullptr);
    std::uintmax_t size = std::filesystem::file_size("locked/log");
    a.reset();
    // Without it: read, and the files are as they were, and none made.
    MemFs copy2;
    CHECK_OK(Store::inspect(*fs2, "locked", copy2, r));
    CHECK(r != nullptr && r->sessions().size() == 1);
    CHECK(std::filesystem::file_size("locked/log") == size);
    CHECK(!std::filesystem::exists("locked/lock"));
    r.reset();

    // A writer waits for a reader that lets go within kLockReaderWaitMs, and has the store then. The reader is a child
    // (a fork shares its parent's descriptors, so it holds nothing of this process's).
    int fds[2];
    CHECK(pipe(fds) == 0);
    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(fds[0]);
        std::unique_ptr<Fs> cfs = make_posix_fs();
        std::unique_ptr<FileLock> held;
        if (!cfs->lock("locked", LockMode::Shared, held).is_ok()) {
            _exit(1);
        }
        char go = 1;
        if (write(fds[1], &go, 1) != 1) {
            _exit(2);
        }
        usleep(200 * 1000);
        _exit(0);
    }
    close(fds[1]);
    char go = 0;
    CHECK(read(fds[0], &go, 1) == 1);
    close(fds[0]);
    const auto opened = std::chrono::steady_clock::now();
    CHECK_OK(Store::open(*fs, "locked", {}, b));
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - opened);
    CHECK(b != nullptr && took.count() < static_cast<long long>(kLockReaderWaitMs));
    std::printf("locks: a writer waited %lld ms for a reader to let go\n", static_cast<long long>(took.count()));
    b.reset();
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    // One that holds on past kLockReaderWaitMs: the writer gives up, Failed (a start that failed, not another server),
    // saying that readers held it.
    std::unique_ptr<FileLock> reader;
    CHECK_OK(fs2->lock("locked", LockMode::Shared, reader));
    const auto start = std::chrono::steady_clock::now();
    busy = Store::open(*fs, "locked", {}, b);
    const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    CHECK(busy.code() == Status::Code::Failed && b == nullptr);
    CHECK(busy.message().find("held by readers only") != std::string::npos);
    // Less one: the lock's clock is whole milliseconds, so its 2000 can be 1999.x here (seen under load).
    CHECK(waited.count() >= static_cast<long long>(kLockReaderWaitMs) - 1);
    std::printf("locks: a writer gave up on a reader after %lld ms: %s\n", static_cast<long long>(waited.count()),
                busy.message().c_str());
    reader.reset();

    // The directory moved aside while its writer holds it, and a new store made at its old name: the writer's records
    // and its compaction's renames go on in the moved directory, through its hold, and the new store is untouched.
    {
        std::filesystem::remove_all("moved");
        std::unique_ptr<Fs> wfs = make_posix_fs();
        std::unique_ptr<Store> w;
        StoreOptions small;
        small.compact_bytes = 300;
        CHECK_OK(Store::open(*wfs, "locked", small, w));
        std::filesystem::rename("locked", "moved");
        std::unique_ptr<Fs> nfs = make_posix_fs();
        std::unique_ptr<Store> fresh;
        CHECK_OK(Store::open(*nfs, "locked", {}, fresh));     // its own directory, its own lock
        CHECK_OK(fresh->commit(1, made()));
        const std::uintmax_t newSize = std::filesystem::file_size("locked/log");
        for (std::uint64_t i = 1; i <= 20; ++i) {
            CHECK_OK(w->commit(1, prompt("old " + std::to_string(i))));
        }
        CHECK(std::filesystem::exists("moved/snapshot"));      // it compacted, in the moved directory
        CHECK(!std::filesystem::exists("locked/snapshot"));
        CHECK(std::filesystem::file_size("locked/log") == newSize);
        w.reset();
        fresh.reset();
        std::unique_ptr<Store> back;
        CHECK_OK(Store::open(*wfs, "moved", {}, back));
        CHECK(back != nullptr && back->session(1) != nullptr && back->session(1)->transcript.size() == 20);
        back.reset();
        std::unique_ptr<Store> other;
        CHECK_OK(Store::open(*nfs, "locked", {}, other));
        CHECK(other != nullptr && other->session(1) != nullptr && other->session(1)->transcript.empty());
        other.reset();
        std::filesystem::remove_all("moved");
    }

    // Where locks cannot be trusted, nothing runs unlocked: a network filesystem (the seam reports one), and one where
    // a second exclusive lock is granted beside the first (the seam grants it).
    {
        PosixOptions nfsLike;
        nfsLike.test_fs_type = "nfs";
        std::unique_ptr<Fs> net = make_posix_fs(nfsLike);
        std::unique_ptr<Store> s;
        const Status refused = Store::open(*net, "locked", {}, s);
        CHECK(refused.code() == Status::Code::Failed && s == nullptr);
        CHECK(refused.message().find("is on NFS, a network filesystem") != std::string::npos);
        std::printf("locks: %s\n", refused.message().c_str());
        MemFs c;
        CHECK(Store::inspect(*net, "locked", c, s).code() == Status::Code::Failed);
        PosixOptions ignored;
        ignored.test_locks_ignored = true;
        std::unique_ptr<Fs> lax = make_posix_fs(ignored);
        const Status unkept = Store::open(*lax, "locked", {}, s);
        CHECK(unkept.code() == Status::Code::Failed && s == nullptr);
        CHECK(unkept.message().find("are not kept") != std::string::npos);
        std::printf("locks: %s\n", unkept.message().c_str());
        // Neither refusal left a lock behind.
        CHECK_OK(Store::open(*fs, "locked", {}, s));
    }

    // Writers first: a stream of overlapping readers (a child takes a new shared lock every 40 ms and holds each for
    // 100 ms, for 1.5 s, so some reader holds the store at every moment) does not keep a writer out. The writer takes
    // the gate, waits only for the readers that held the store then (at most 100 ms), and has it; the readers that
    // come while it waits give way (Refused), and those after are refused by its lock (Busy).
    {
        int fds[2];
        CHECK(pipe(fds) == 0);
        const pid_t readers = fork();
        CHECK(readers >= 0);
        if (readers == 0) {
            close(fds[0]);
            std::unique_ptr<Fs> rfs = make_posix_fs();
            std::vector<std::pair<std::unique_ptr<FileLock>, int>> held;   // each lock and its age in ticks
            int gaveWay = 0;
            int busyAfter = 0;
            int had = 0;
            for (int tick = 0; tick < 150; ++tick) {      // 10 ms ticks: 1.5 s
                for (auto it = held.begin(); it != held.end();) {
                    it = ++it->second >= 10 ? held.erase(it) : it + 1;
                }
                if (tick % 4 == 0) {
                    std::unique_ptr<FileLock> l;
                    const Status st = rfs->lock("locked", LockMode::Shared, l);
                    if (st.is_ok()) {
                        held.emplace_back(std::move(l), 0);
                        ++had;
                        if (had == 3) {
                            char go = 1;
                            if (write(fds[1], &go, 1) != 1) {
                                _exit(9);
                            }
                        }
                    } else if (st.code() == Status::Code::Refused) {
                        ++gaveWay;
                    } else if (st.code() == Status::Code::Busy) {
                        ++busyAfter;
                    } else {
                        _exit(8);
                    }
                }
                usleep(10 * 1000);
            }
            std::printf("locks: the reader stream: %d locks had, %d gave way to the waiting writer, %d refused by its "
                        "lock\n", had, gaveWay, busyAfter);
            std::fflush(stdout);
            _exit(gaveWay > 0 && busyAfter > 0 ? 0 : 1);
        }
        close(fds[1]);
        char go = 0;
        CHECK(read(fds[0], &go, 1) == 1);     // the stream is running, readers overlapping
        close(fds[0]);
        std::unique_ptr<Fs> wfs = make_posix_fs();
        std::unique_ptr<Store> w;
        const auto began = std::chrono::steady_clock::now();
        CHECK_OK(Store::open(*wfs, "locked", {}, w));
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began);
        std::printf("locks: a writer had the store %lld ms into a stream of overlapping readers\n",
                    static_cast<long long>(took.count()));
        CHECK(w != nullptr && took.count() < 1000);
        usleep(300 * 1000);       // the stream's readers now refused by the lock
        w.reset();
        int status = 0;
        waitpid(readers, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }

    // A reader's copy is bounded inside one file too: the log read in chunks with the clock asked between them. A log
    // of 6 chunks under a clock that moves 100 ms each time it is asked is given up part way through the log.
    {
        std::filesystem::remove_all("chunked");
        std::unique_ptr<Fs> cfs = make_posix_fs();
        {
            std::unique_ptr<Store> big;
            CHECK_OK(Store::open(*cfs, "chunked", {}, big));
            CHECK_OK(big->commit(1, made()));
            for (int i = 0; i < 6; ++i) {
                CHECK_OK(big->commit(1, prompt(std::string(kReaderChunkBytes, char('a' + i)))));
            }
        }
        CHECK(std::filesystem::file_size("chunked/log") > 5 * kReaderChunkBytes);
        std::uint64_t asked = 0;
        MemFs copy;
        std::unique_ptr<Store> r;
        const Status slow = Store::inspect(*cfs, "chunked", copy, r, nullptr, [&asked] { return 100 * asked++; });
        CHECK(slow.code() == Status::Code::Failed && slow.message().find("given up") != std::string::npos);
        CHECK(asked >= 6 && asked <= 8);      // once at the start, then once per chunk until past 500 ms
        std::printf("locks: a slow copy given up after %llu looks at the clock, inside the log\n",
                    static_cast<unsigned long long>(asked));
        MemFs copy2;
        CHECK_OK(Store::inspect(*cfs, "chunked", copy2, r));      // at full speed it is read
        r.reset();
        std::filesystem::remove_all("chunked");
    }

    // The store's directory removed while it is held: the next write fails the store, loudly, instead of going into a
    // directory no name reaches.
    {
        std::filesystem::remove_all("gone");
        std::unique_ptr<Fs> gfs = make_posix_fs();
        std::unique_ptr<Store> g;
        CHECK_OK(Store::open(*gfs, "gone", {}, g));
        CHECK_OK(g->commit(1, made()));
        std::filesystem::remove_all("gone");
        const Status lost = g->commit(1, prompt("into nowhere"));
        CHECK(lost.code() == Status::Code::Failed &&
              lost.message().find("was removed while this server held it") != std::string::npos);
        std::printf("locks: %s\n", lost.message().c_str());
        CHECK(!g->commit(1, prompt("again")).is_ok());     // and it stays failed
        g.reset();
        // In a batch (the server's group commit): the batch's flush fails, with the same line.
        CHECK_OK(Store::open(*gfs, "gone", {}, g));
        CHECK_OK(g->commit(1, made()));
        g->begin_batch();
        CHECK_OK(g->commit(1, prompt("batched")));
        std::filesystem::remove_all("gone");
        CHECK_OK(g->commit(1, prompt("batched, after")));
        const Status flushed = g->flush();
        CHECK(flushed.code() == Status::Code::Failed &&
              flushed.message().find("was removed while this server held it") != std::string::npos);
        g.reset();
    }
    std::filesystem::remove_all("elsewhere");
    std::filesystem::remove_all("locked");
}

} // namespace

// The swap (docs/builds.md, "The swap"): the store's lock taken back from a descriptor handed across an exec. The exec
// is stood in for by dup: the descriptor shares the held one's open file description, so the lock is held through it
// once the store that took it is gone, as it is across an exec.
void adopt_lock() {
    std::filesystem::remove_all("adopted");
    std::filesystem::remove_all("other");
    std::filesystem::create_directory("other");
    std::unique_ptr<Fs> fs = make_posix_fs();
    std::unique_ptr<Store> a;
    CHECK_OK(Store::open(*fs, "adopted", {}, a));
    if (!a) {
        return;
    }
    CHECK_OK(a->commit(1, made()));
    CHECK(a->lock_descriptor() >= 0);
    const int handed = ::dup(a->lock_descriptor());
    CHECK(handed >= 0);
    a.reset();
    // Still held, through the descriptor handed on: a store opened as always is Busy.
    std::unique_ptr<Fs> fs2 = make_posix_fs();
    std::unique_ptr<Store> b;
    CHECK(Store::open(*fs2, "adopted", {}, b).code() == Status::Code::Busy && b == nullptr);
    // Taken back from it: the store replayed, steps taken, and the descriptor the lock's, close-on-exec again.
    StoreOptions take;
    take.inherited_lock = handed;
    std::unique_ptr<Store> c;
    CHECK_OK(Store::open(*fs2, "adopted", take, c));
    // The hold is a copy of the descriptor handed on (the same lock); the one handed stays the caller's.
    CHECK(c != nullptr && c->sessions().size() == 1 && c->lock_descriptor() >= 0 && c->lock_descriptor() != handed);
    CHECK((::fcntl(handed, F_GETFD) & FD_CLOEXEC) != 0);
    if (c) CHECK_OK(c->commit(1, prompt("after")));
    const std::size_t entries = c && c->session(1) ? c->session(1)->transcript.size() : 0;
    CHECK(entries == 1);  // the entry written after the lock was taken back
    std::unique_ptr<Fs> fs3 = make_posix_fs();
    std::unique_ptr<Store> d;
    CHECK(Store::open(*fs3, "adopted", {}, d).code() == Status::Code::Busy && d == nullptr);
    // While one holds it, a descriptor of the same directory with no lock on it is refused, and stays open.
    const int unlocked = ::open("adopted", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    take.inherited_lock = unlocked;
    Status held = Store::open(*fs3, "adopted", take, d);
    CHECK(!held.is_ok() && d == nullptr && held.message().find("held by another process") != std::string::npos);
    CHECK(::fcntl(unlocked, F_GETFD) >= 0);
    // A descriptor of another directory, of a file, or not open: refused, saying which.
    const int other = ::open("other", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    take.inherited_lock = other;
    Status wrong = Store::open(*fs3, "adopted", take, d);
    CHECK(!wrong.is_ok() && wrong.message().find("another directory") != std::string::npos);
    const int file = ::open("adopted/log", O_RDONLY | O_CLOEXEC);
    take.inherited_lock = file;
    Status notDir = Store::open(*fs3, "adopted", take, d);
    CHECK(!notDir.is_ok() && notDir.message().find("not a directory") != std::string::npos);
    ::close(file);
    take.inherited_lock = file;
    Status closed = Store::open(*fs3, "adopted", take, d);
    CHECK(!closed.is_ok() && closed.message().find("is not open") != std::string::npos);
    ::close(other);
    // The store taken back let go: the descriptor handed on still holds the lock; closed, the lock goes, and a store
    // opens as always, with every step.
    c.reset();
    CHECK(Store::open(*fs3, "adopted", {}, d).code() == Status::Code::Busy && d == nullptr);
    ::close(handed);
    CHECK_OK(Store::open(*fs3, "adopted", {}, d));
    CHECK(d != nullptr && d->sessions().size() == 1 && d->session(1)->transcript.size() == entries);
    ::close(unlocked);
    // An image swapped to that cannot replay the store (here a reader older than its records) lets go of nothing it
    // was handed: the descriptor stays open and holding the lock, so the server hands it back to the build it came
    // from, which takes it again; no other writer gets in between.
    d.reset();
    std::unique_ptr<Fs> fs4 = make_posix_fs();
    std::unique_ptr<Store> e;
    CHECK_OK(Store::open(*fs4, "adopted", {}, e));
    const int back = e ? ::dup(e->lock_descriptor()) : -1;
    CHECK(back >= 0);
    e.reset();
    std::unique_ptr<Fs> fs5 = make_posix_fs();
    StoreOptions older;
    older.inherited_lock = back;
    older.max_record_reader = 0;
    std::unique_ptr<Store> f;
    const Status refused = Store::open(*fs5, "adopted", older, f);
    CHECK(!refused.is_ok() && f == nullptr);
    CHECK(::fcntl(back, F_GETFD) >= 0);
    std::unique_ptr<Fs> fs6 = make_posix_fs();
    std::unique_ptr<Store> h;
    CHECK(Store::open(*fs6, "adopted", {}, h).code() == Status::Code::Busy && h == nullptr);
    StoreOptions handedBack;
    handedBack.inherited_lock = back;
    CHECK_OK(Store::open(*fs6, "adopted", handedBack, h));
    CHECK(h != nullptr && h->sessions().size() == 1);
    h.reset();
    ::close(back);
}

// A directory whose listing fails part way (readdir's error, made by the preloaded tests/fs_fault_shim.c while
// NEXUS_SHIM_READDIR_FAIL is 1) is refused, never listed as empty: a store's files are never judged absent from a read
// that did not finish.
void readdir_fails() {
    std::filesystem::remove_all("listed");
    std::filesystem::create_directories("listed");
    std::unique_ptr<Fs> fs = make_posix_fs();
    CHECK_OK(fs->create("listed/a"));
    std::vector<std::string> names{"left over"};
    ::setenv("NEXUS_SHIM_READDIR_FAIL", "1", 1);
    const Status s = fs->list("listed", names);
    ::unsetenv("NEXUS_SHIM_READDIR_FAIL");
    CHECK(!s.is_ok());
    CHECK(s.message().find("readdir listed") != std::string::npos);
    CHECK(names.empty());
}


void symlink_and_fifo_refusals() {
    std::filesystem::remove_all("symlinks_fifos");
    std::filesystem::create_directories("symlinks_fifos");
    std::unique_ptr<Fs> fs = make_posix_fs();

    const std::string target = "symlinks_fifos/target.bin";
    const std::string payload = "UNCHANGED";
    CHECK_OK(fs->write_new(target, std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size())));

    const std::string sym = "symlinks_fifos/sym_link";
    CHECK(::symlink("target.bin", sym.c_str()) == 0);
    const std::uint8_t bad[4] = {'B', 'A', 'D', '!'};
    std::unique_ptr<AppendFile> af;
    CHECK(!fs->open_append(sym, af).is_ok() && af == nullptr);
    af.reset();
    CHECK(!fs->append(sym, bad).is_ok());
    CHECK(!fs->truncate(sym, 0).is_ok());
    CHECK(!fs->sync(sym).is_ok());
    Bytes check_target;
    CHECK_OK(fs->read_all(target, check_target));
    CHECK(std::string(check_target.begin(), check_target.end()) == payload);

    const std::string fifo = "symlinks_fifos/pipe.fifo";
    CHECK(::mkfifo(fifo.c_str(), 0600) == 0);
    // 1) Closed FIFO (no reader): O_NONBLOCK prevents hanging in open_append/append/truncate/sync.
    CHECK(!fs->open_append(fifo, af).is_ok() && af == nullptr);
    af.reset();
    CHECK(!fs->append(fifo, bad).is_ok());
    CHECK(!fs->truncate(fifo, 0).is_ok());
    CHECK(!fs->sync(fifo).is_ok());
    // 2) Reader-held FIFO: openat succeeds non-blocking, then fstat S_ISREG refuses cleanly.
    const int rfd = ::open(fifo.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    CHECK(rfd >= 0);
    CHECK(!fs->open_append(fifo, af).is_ok() && af == nullptr);
    af.reset();
    CHECK(!fs->append(fifo, bad).is_ok());
    CHECK(!fs->truncate(fifo, 0).is_ok());
    CHECK(!fs->sync(fifo).is_ok());
    if (rfd >= 0) ::close(rfd);
    std::filesystem::remove_all("symlinks_fifos");
}

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "readdir_fails") {
        readdir_fails();
        if (failures != 0) {
            std::fprintf(stderr, "store_functional_test: %d check(s) failed\n", failures);
            return 1;
        }
        std::printf("store_functional_test: ok\n");
        return 0;
    }
    // `adopt_lock` alone: the swap's lock taken back (store_functional_adopt_lock, on every pull request).
    if (argc > 1 && std::string(argv[1]) == "adopt_lock") {
        adopt_lock();
        if (failures != 0) {
            std::fprintf(stderr, "store_functional_test: %d check(s) failed\n", failures);
            return 1;
        }
        std::printf("store_functional_test: ok\n");
        return 0;
    }
    std::filesystem::remove_all("basic");
    std::filesystem::remove_all("killed");
    std::filesystem::remove_all("locked");
    std::unique_ptr<Fs> fs = make_posix_fs();
    basic(*fs);
    kill_and_reopen();
    locks();
    adopt_lock();
    symlink_and_fifo_refusals();
    if (failures != 0) {
        std::fprintf(stderr, "store_functional_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("store_functional_test: ok\n");
    return 0;
}
