#include "app/engine/outside_bus_port.h"

#include "core/crypto/pq_sign.h"
#include "core/platform/platform.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <limits>

#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

namespace {

constexpr const char* kDeliverScript =
    "unset NOVA_BUS_PASSWORD; set -eu; umask 077; d=$(mktemp -d \"$NEXUS_RUN_DIR/part.XXXXXX\"); "
    "r=\"$NEXUS_RUN_DIR/in.${d##*.}\"; cat > \"$d/m\"; mkfifo \"$d/a\"; mv \"$d\" \"$r\"; a=; "
    "read -r a < \"$r/a\" || :; [ \"$a\" = K ]";

void put_u32(std::string& out, std::uint64_t n) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((n >> (8 * i)) & 0xffu));
}

// A name of one message on one inbox that no other shares.
std::string message_key(const std::string& address, const std::string& inbox, const std::string& id) {
    std::string key;
    for (const std::string* f : {&address, &inbox, &id}) {
        put_u32(key, f->size());
        key += *f;
    }
    return core::crypto::sha256_hex(reinterpret_cast<const std::uint8_t*>(key.data()), key.size());
}

#if !defined(_WIN32)
using core::platform::Handle;

constexpr std::size_t kBuffer = 64 * 1024;
constexpr const char* kText = "/text";  // in the hand-over directory: the decoded text of a long message

int fd_of(const Handle& h) { return static_cast<int>(h.get()); }

bool failed(const char* what, std::string& why) {
    why = std::string(what) + ": " + std::strerror(errno);
    return false;
}

bool write_all(int fd, const char* data, std::size_t size) {
    while (size > 0) {
        const ssize_t n = ::write(fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (n == 0) errno = EIO;
            return false;
        }
        data += n;
        size -= static_cast<std::size_t>(n);
    }
    return true;
}

// The rest of `from`, a buffer at a time; false with errno (ECANCELED when stopped).
bool copy_all(int from, int to, const std::atomic<bool>& stop) {
    std::vector<char> buf(kBuffer);
    for (;;) {
        if (stop.load(std::memory_order_acquire)) {
            errno = ECANCELED;
            return false;
        }
        const ssize_t n = ::read(from, buf.data(), buf.size());
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return false;
        if (n == 0) return true;
        if (!write_all(to, buf.data(), static_cast<std::size_t>(n))) return false;
    }
}

// A new private file, replacing what a run that was cut left under that name.
Handle new_file(int dir, const char* name) {
    (void)::unlinkat(dir, name, 0);
    return Handle(::openat(dir, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
}

constexpr int kDir = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;

Handle child_dir(int dir, const char* name) {
    if (::mkdirat(dir, name, 0700) != 0 && errno != EEXIST) return Handle();
    return Handle(::openat(dir, name, kDir));
}

void say(const Handle& pipe, const char* word) {
    // The pipe is held open for reading here too: a write never waits, and never meets a closed reader.
    ssize_t n = 0;
    do {
        n = ::write(fd_of(pipe), word, 2);
    } while (n < 0 && errno == EINTR);
}
#endif

}  // namespace

std::vector<std::string> outside_deliver_words() { return {"/bin/sh", "-c", kDeliverScript, "nexus-bus-deliver"}; }

std::string kept_envelope_path(const std::string& state_dir, bool refused, const std::string& address,
                               const std::string& inbox, const std::string& id) {
    return state_dir + (refused ? "/bus-kept/" : "/bus-filtered/") + message_key(address, inbox, id) + "/envelope.bin";
}

void HookPort::put(OutsideEvent ev) {
    ev.inbox = cfg_.inbox;
    ev.generation = cfg_.generation;
    put_(std::move(ev));
}

void HookPort::ask(ServerAsk what) {
    if (what != ServerAsk::Nothing) stop_.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lk(mu_);
    if (ask_ != ServerAsk::Kill) ask_ = what;
}

void HookPort::want(Want w) {
    std::lock_guard<std::mutex> lk(mu_);
    wants_.push_back(std::move(w));
}
void HookPort::keep(std::uint64_t number, bool refused) {
    want(Want{refused ? Want::Kind::KeepRefused : Want::Kind::Keep, number, {}});
}
void HookPort::place(std::uint64_t number, std::string working_dir) {
    want(Want{Want::Kind::Place, number, std::move(working_dir)});
}
void HookPort::answer(std::uint64_t number, bool take) {
    want(Want{take ? Want::Kind::Yes : Want::Kind::No, number, {}});
}

#if defined(_WIN32)

ServerAsk HookPort::pass(const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    return ask_;
}

#else

ServerAsk HookPort::pass(const std::string& scratch) {
    if (!stop_.load(std::memory_order_acquire)) look(scratch);
    std::vector<Want> wants;
    {
        std::lock_guard<std::mutex> lk(mu_);
        wants.swap(wants_);
    }
    for (Want& w : wants) {
        const auto g = given_.find(w.number);
        if (g == given_.end() || g->second.answered) continue;  // its helper has gone, or has its answer
        if (w.kind == Want::Kind::Yes || w.kind == Want::Kind::No) {
            say(g->second.pipe, w.kind == Want::Kind::Yes ? "K\n" : "N\n");
            g->second.answered = true;
            g->second.delivery.reset();
            continue;
        }
        OutsideEvent ev;
        ev.kind = OutsideEvent::Kind::StepDone;
        ev.number = w.number;
        if (w.kind == Want::Kind::Place) {
            std::string path;
            ev.ok = place_now(g->second, w.dir, path, ev.text);
            if (ev.ok) ev.text = std::move(path);
        } else {
            ev.ok = keep_now(g->second, w.kind == Want::Kind::KeepRefused, ev.text);
            if (fault_ == PortFault::KeepUnkept) ev.ok = true;
        }
        put(std::move(ev));
    }
    std::lock_guard<std::mutex> lk(mu_);
    return ask_;
}

void HookPort::look(const std::string& scratch) {
    DIR* d = ::opendir(scratch.c_str());
    if (d == nullptr) return;
    std::vector<std::string> fresh;
    while (const dirent* e = ::readdir(d)) {
        const std::string name = e->d_name;
        const bool in_place = name.compare(0, 3, "in.") == 0;
        const bool part = fault_ == PortFault::ReadPart && name.compare(0, 5, "part.") == 0;
        if ((in_place || part) && seen_.count(name) == 0) fresh.push_back(name);
    }
    (void)::closedir(d);
    for (const std::string& name : fresh) take_in(scratch, name);
}

void HookPort::take_in(const std::string& scratch, const std::string& name) {
    Given g;
    g.dir = scratch + "/" + name;
    const int fd = ::open((g.dir + "/a").c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    // One that cannot be opened now for want of descriptors or memory is looked at again; no helper that waits has none.
    if (fd < 0 && errno != ENOENT && errno != ENOTDIR && errno != ELOOP && errno != ENXIO) return;
    seen_.insert(name);
    if (fd < 0 && fault_ != PortFault::ReadPart) return;
    g.pipe = Handle(fd);
    struct stat st{};
    if (fd >= 0 && (::fstat(fd, &st) != 0 || !S_ISFIFO(st.st_mode))) return;
    // The helper before this one has ended (its hook gives one message at a time): what it left goes.
    for (const auto& old : given_) {
        (void)core::platform::remove_tree(old.second.dir);
        seen_.erase(old.second.dir.substr(scratch.size() + 1));
    }
    given_.clear();
    OutsideEvent ev;
    ev.number = ++numbers_;
    if (read_message(g, ev.bytes)) {
        ev.kind = OutsideEvent::Kind::Delivery;
        ev.delivery = g.delivery;
        ev.in_file = g.in_file;
        struct stat kept{};
        ev.kept = ::lstat(kept_envelope_path(cfg_.state_dir, false, cfg_.address, cfg_.inbox, g.delivery->id).c_str(),
                          &kept) == 0 &&
                  S_ISREG(kept.st_mode);
        if (fault_ == PortFault::AnswerAtOnce) {
            say(g.pipe, "K\n");
            g.answered = true;
        }
    } else {
        ev.kind = OutsideEvent::Kind::BadDelivery;
        if (g.pipe.valid()) say(g.pipe, "N\n");
        g.answered = true;
    }
    given_[ev.number] = std::move(g);  // its pipe stays open until the helper has read the answer
    put(std::move(ev));
}

// Decodes `m`. The text is given in memory up to text_limit bytes, when it is text; else it is in the file `text`.
bool HookPort::read_message(Given& g, std::uint64_t& bytes) {
    const Handle in(::open((g.dir + "/m").c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat st{};
    if (!in.valid() || ::fstat(fd_of(in), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    bus::HookFrame frame;
    std::string text;
    Handle file;
    bytes = 0;
    const auto to_file = [&](const std::string& part) {
        if (!file.valid()) {
            const Handle dir(::open(g.dir.c_str(), kDir));
            if (!dir.valid()) return false;
            file = new_file(fd_of(dir), kText + 1);
            if (!file.valid() || !write_all(fd_of(file), text.data(), text.size())) return false;
            text.clear();
            text.shrink_to_fit();
        }
        return write_all(fd_of(file), part.data(), part.size());
    };
    std::vector<char> buf(kBuffer);
    for (;;) {
        if (stop_.load(std::memory_order_acquire)) return false;
        const ssize_t n = ::read(fd_of(in), buf.data(), buf.size());
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return false;
        if (n == 0) break;
        if (frame.feed({buf.data(), static_cast<std::size_t>(n)}) != bus::HookFrame::Fed::Ok) return false;
        const std::string part = frame.take_body();
        bytes += part.size();
        if (file.valid() || bytes > cfg_.text_limit) {
            if (!to_file(part)) return false;
        } else {
            text += part;
        }
    }
    if (!frame.ended()) return false;
    if (!file.valid() && !bus::utf8_valid(text) && !to_file({})) return false;
    g.in_file = file.valid();
    bus::HookDelivery d = frame.take();
    d.body = std::move(text);
    g.delivery = std::make_shared<const bus::HookDelivery>(std::move(d));
    return true;
}

bool HookPort::keep_now(const Given& g, bool refused, std::string& why) {
    const bus::HookDelivery& d = *g.delivery;
    const std::string path = kept_envelope_path(cfg_.state_dir, refused, cfg_.address, cfg_.inbox, d.id);
    const std::string dir = path.substr(0, path.rfind('/'));
    for (const std::string& made : {dir.substr(0, dir.rfind('/')), dir}) {
        if (const auto ms = core::platform::durable_make_directory(made); !ms.ok()) {
            why = "make " + made + ": " + ms.what;
            return false;
        }
    }
    const Handle at(::open(dir.c_str(), kDir));
    if (!at.valid()) return failed("open the directory it is kept in", why);
    Handle text;
    std::uint64_t size = d.body.size();
    if (g.in_file) {
        text = Handle(::open((g.dir + kText).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
        struct stat st{};
        if (!text.valid() || ::fstat(fd_of(text), &st) != 0) return failed("read the message", why);
        size = static_cast<std::uint64_t>(st.st_size);
    }
    std::string head("NBUS\x01", 5);
    const std::string& address = cfg_.address;
    const std::string& inbox = cfg_.inbox;
    for (const std::string* f : {&address, &inbox, &d.id, &d.from, &d.reply_to, &d.subject}) {
        put_u32(head, f->size());
        head += *f;
    }
    if (size > std::numeric_limits<std::uint32_t>::max()) {
        why = "the message is over the kept envelope's 4 GiB";
        return false;
    }
    put_u32(head, size);
    const Handle out = new_file(fd_of(at), "envelope.part");
    if (!out.valid() || !write_all(fd_of(out), head.data(), head.size()) ||
        !(g.in_file ? copy_all(fd_of(text), fd_of(out), stop_)
                    : write_all(fd_of(out), d.body.data(), d.body.size())) ||
        ::fsync(fd_of(out)) != 0 ||
        ::renameat(fd_of(at), "envelope.part", fd_of(at), "envelope.bin") != 0 || ::fsync(fd_of(at)) != 0) {
        const bool said = failed("write the kept message", why);
        (void)::unlinkat(fd_of(at), "envelope.part", 0);
        return said;
    }
    return true;
}

// v1 src/server/bus_attachment.cpp prepare: incoming/bus-<hash>/message.txt under the recipient's working directory,
// which is walked by descriptor and never through a link, since the AI may rename what is on the way.
bool HookPort::place_now(const Given& g, const std::string& working_dir, std::string& path, std::string& why) {
    if (working_dir.empty() || working_dir[0] != '/') {
        why = "the AI has no working directory here";
        return false;
    }
    Handle at(::open("/", kDir));
    for (std::size_t from = 1; at.valid() && from <= working_dir.size();) {
        const std::size_t to = std::min(working_dir.find('/', from), working_dir.size());
        const std::string part = working_dir.substr(from, to - from);
        from = to + 1;
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            why = "the AI's working directory holds '..'";
            return false;
        }
        at = Handle(::openat(fd_of(at), part.c_str(), kDir));
    }
    if (!at.valid()) return failed("open the AI's working directory", why);
    const std::string folder = "bus-" + message_key(cfg_.address, cfg_.inbox, g.delivery->id);
    const Handle incoming = child_dir(fd_of(at), "incoming");
    if (!incoming.valid()) return failed("open its incoming directory", why);
    const Handle dest = child_dir(fd_of(incoming), folder.c_str());
    if (!dest.valid()) return failed("open the message's directory", why);
    const Handle text(::open((g.dir + kText).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    const Handle out = text.valid() ? new_file(fd_of(dest), ".partial") : Handle();
    if (!out.valid() || !copy_all(fd_of(text), fd_of(out), stop_) || ::fsync(fd_of(out)) != 0 ||
        ::renameat(fd_of(dest), ".partial", fd_of(dest), "message.txt") != 0 || ::fsync(fd_of(dest)) != 0 ||
        ::fsync(fd_of(incoming)) != 0 || ::fsync(fd_of(at)) != 0) {
        return failed("write the message's file", why);
    }
    path = "incoming/" + folder + "/message.txt";
    return true;
}

#endif

}  // namespace nexus::app::engine
