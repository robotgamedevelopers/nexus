#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "link/link.h"
#include "platform/platform.h"

#define CHECK_LINK_OK(status)                                                      \
    do {                                                                           \
        const nexus::core::link::Status st_ = (status);                            \
        check::report(st_.ok(), #status, __FILE__, __LINE__, st_.what);            \
    } while (0)

namespace link = nexus::core::link;

namespace {

class TestClock final : public link::Clock {
public:
    explicit TestClock(std::int64_t start = 1000) : now_(start) {}
    std::int64_t now_ms() override { return now_; }
    void advance(std::int64_t delta) { now_ += delta; }
private:
    std::int64_t now_;
};

class Weak128Cipher final : public link::PacketCipher {
public:
    std::size_t key_size() const override { return 16; }
    link::Status seal(std::uint64_t, const std::uint8_t*, std::size_t, std::vector<std::uint8_t>&) override {
        return link::Status{link::Code::invalid, 0, "weak"};
    }
    link::Status open(const std::uint8_t*, std::size_t, std::uint64_t&, std::vector<std::uint8_t>&) override {
        return link::Status{link::Code::invalid, 0, "weak"};
    }
};

struct RelayPacket { link::Endpoint src, dst; std::vector<std::uint8_t> data; };

struct SimNetwork {
    bool outage = false, duplicate_next = false, reverse_next = false;
    link::Endpoint client_ep{"10.0.0.10", 41000};
    link::Endpoint server_ep{"10.0.0.99", 60001};
    std::deque<RelayPacket> to_server, to_client;
    std::vector<RelayPacket> captured_c2s;
};

class SimPort final : public link::DatagramTransport {
public:
    SimPort(SimNetwork& net, bool client_side) : net_(net), client_(client_side) {}
    link::Status send(const link::Endpoint& to, const std::uint8_t* data, std::size_t size) override {
        if (net_.outage) return link::Status{};
        RelayPacket p{client_ ? net_.client_ep : net_.server_ep, to, std::vector<std::uint8_t>(data, data + size)};
        if (client_) {
            net_.to_server.push_back(p);
            if (net_.duplicate_next) { net_.to_server.push_back(p); net_.duplicate_next = false; }
            if (net_.reverse_next && net_.to_server.size() >= 2) {
                std::swap(net_.to_server[net_.to_server.size() - 2], net_.to_server.back());
                net_.reverse_next = false;
            }
            if (net_.captured_c2s.size() < 64) net_.captured_c2s.push_back(p);
        } else {
            net_.to_client.push_back(std::move(p));
        }
        return link::Status{};
    }
    link::Status receive(link::Endpoint& from, std::vector<std::uint8_t>& out, bool& got) override {
        auto& q = client_ ? net_.to_client : net_.to_server;
        if (q.empty()) { got = false; return link::Status{}; }
        from = q.front().src;
        out = std::move(q.front().data);
        q.pop_front();
        got = true;
        return link::Status{};
    }
private:
    SimNetwork& net_;
    bool client_;
};

class RecordingObserver final : public link::Observer {
public:
    void seen(const link::Event& e) override { events.push_back(e); }
    bool has(link::Step s) const {
        for (const auto& e : events) if (e.step == s) return true;
        return false;
    }
    std::vector<link::Event> events;
};

// A response's "{NONCE}" is the nonce the command read on its input, as the server echoes it.
class MockRunner final : public link::CommandRunner {
public:
    std::vector<std::vector<std::string>> seen_argvs;
    std::vector<std::string> seen_inputs;
    std::vector<std::pair<int, std::string>> responses;
    link::Status run(const std::vector<std::string>& argv, const std::string& input, std::int64_t, link::Clock&, int& code,
                     std::string& out) override {
        seen_argvs.push_back(argv);
        seen_inputs.push_back(input);
        if (responses.empty()) return link::Status{link::Code::os, 1, "no response"};
        code = responses.front().first;
        out = responses.front().second;
        const std::string nonce = input.empty() ? std::string() : input.substr(0, input.size() - 1);
        for (std::size_t at; (at = out.find("{NONCE}")) != std::string::npos;) out.replace(at, 7, nonce);
        responses.erase(responses.begin());
        return link::Status{};
    }
};

bool has_arg_prefix(const std::vector<std::string>& argv, const std::string& val) {
    return std::find(argv.begin(), argv.end(), val) != argv.end();
}

void pump(link::Session& client, link::Session& server, TestClock& clock, int rounds, std::int64_t step_ms = 50) {
    for (int i = 0; i < rounds; ++i) {
        CHECK_LINK_OK(client.tick());
        CHECK_LINK_OK(server.tick());
        clock.advance(step_ms);
        CHECK_LINK_OK(server.tick());
        CHECK_LINK_OK(client.tick());
    }
}

void test_post_quantum_keys_and_connect_parse() {
    CHECK(link::ssh_host_usable("alice@studio.ts.net"));
    CHECK(link::ssh_host_usable("vision"));
    CHECK(!link::ssh_host_usable(""));
    CHECK(!link::ssh_host_usable("-oProxyCommand=bad"));
    CHECK(!link::ssh_host_usable("user@-bad"));
    CHECK(!link::ssh_host_usable("bad host"));
    CHECK(!link::ssh_host_usable("a@b@c"));
    CHECK(link::quote_shell_arg("a'b") == "'a'\\''b'");

    std::vector<std::uint8_t> k16(16, 0x11), k32(32), dec;
    for (std::size_t i = 0; i < 32; ++i) k32[i] = static_cast<std::uint8_t>(i * 3 + 7);
    std::string e16 = link::encode_key(k16), e32 = link::encode_key(k32);
    CHECK(e16.size() == 22 && e32.size() == 43);

    // Post-quantum ruling: 128-bit keys MUST be refused everywhere on v2 wire and bootstrap.
    CHECK(link::decode_key(e16, dec).code == link::Code::protocol);
    CHECK(link::decode_key(e16 + "==", dec).code == link::Code::protocol);
    link::Aes256OcbCipher bad_cipher;
    CHECK(link::Aes256OcbCipher::create(k16, bad_cipher).code == link::Code::invalid);

    CHECK_LINK_OK(link::decode_key(e32, dec));
    CHECK(dec == k32);
    CHECK_LINK_OK(link::decode_key(e32 + "=", dec));
    CHECK(dec == k32);
    CHECK(!link::decode_key("short", dec).ok());
    CHECK(!link::decode_key("!!!!", dec).ok());

    link::ConnectInfo ci;
    std::string msg = "Welcome\r\n" + link::format_connect_line(60004, k32) + "\r\n";
    CHECK_LINK_OK(link::parse_connect(msg, ci));
    CHECK(ci.port == 60004 && ci.key == k32);
    CHECK(link::parse_connect("NEXUS CONNECT 60004 " + e16 + "\n", ci).code == link::Code::protocol);
    CHECK(!link::parse_connect("NEXUS CONNECT 0 " + e32 + "\n", ci).ok());
    CHECK(!link::parse_connect("NEXUS CONNECT 70000 " + e32 + "\n", ci).ok());
    CHECK(!link::parse_connect("NEXUS CONNECT 60001 " + e32 + "\nNEXUS CONNECT 60002 " + e32 + "\n", ci).ok());
    CHECK(!link::parse_connect("NEXUS CONNECT 60001 " + e32 + " extra\n", ci).ok());

    // The line is the last non-empty one, whole (audit r2, identity): text a login file prints with no newline glues
    // the server's line onto it, so that the line no longer starts its own; and nothing comes after the line.
    const std::string forged = "NEXUS CONNECT 60500 " + link::encode_key(std::vector<std::uint8_t>(32, 0x66));
    const std::string real = "NEXUS CONNECT 60001 " + e32;
    CHECK(!link::parse_connect(forged + "\nx" + real + "\n", ci).ok());
    CHECK(ci.port == 0 && ci.key.empty());
    CHECK(!link::parse_connect(forged + "\n\x1b[0m" + real + "\n", ci).ok());
    CHECK(!link::parse_connect(real + "\nbye\n", ci).ok());
    CHECK(ci.port == 0 && ci.key.empty());
    CHECK_LINK_OK(link::parse_connect("motd\n" + real + "\n\n  \r\n", ci));   // blank lines after it are nothing

    // The nonce: the server's end reads it on standard input, and the line carries it; the bootstrap's parse takes only
    // a line with its own.
    const std::string n = "0123456789abcdef0123456789abcdef";
    CHECK(link::connect_nonce_usable(n) && !link::connect_nonce_usable(n.substr(1)) &&
          !link::connect_nonce_usable("0123456789ABCDEF0123456789ABCDEF") && !link::connect_nonce_usable(""));
    std::string made, made2, read;
    CHECK_LINK_OK(link::make_connect_nonce(made));
    CHECK_LINK_OK(link::make_connect_nonce(made2));
    CHECK(link::connect_nonce_usable(made) && made != made2);
    CHECK_LINK_OK(link::read_connect_nonce(n + "\n", read));
    CHECK(read == n);
    CHECK_LINK_OK(link::read_connect_nonce(n, read));
    CHECK(read == n);
    for (const std::string& bad : {std::string(), std::string("\n"), n.substr(1) + "\n", n + "0\n", " " + n + "\n",
                                   std::string(100, 'a')}) {
        CHECK(!link::read_connect_nonce(bad, read).ok() && read.empty());
    }
    CHECK(link::format_connect_line(60004, k32, n) == "NEXUS CONNECT 60004 " + e32 + " nonce " + n + "\n");
    CHECK(link::format_connect_line(60004, k32) == "NEXUS CONNECT 60004 " + e32 + "\n");
    CHECK_LINK_OK(link::parse_connect("motd\n" + link::format_connect_line(60004, k32, n), n, ci));
    CHECK(ci.port == 60004 && ci.key == k32);
    CHECK_LINK_OK(link::parse_connect(link::format_connect_line(60004, k32, n), ci));     // read, not checked
    CHECK(link::parse_connect(link::format_connect_line(60004, k32), n, ci).code == link::Code::protocol);   // none
    CHECK(ci.port == 0 && ci.key.empty());
    CHECK(link::parse_connect(link::format_connect_line(60004, k32, std::string(32, 'f')), n, ci).code ==
          link::Code::protocol);                                                                   // another's
    CHECK(ci.port == 0 && ci.key.empty());
    for (const std::string& bad : {real + " nonce\n", real + " nonce " + n.substr(1) + "\n", real + " nonce " + n + " x\n",
                                   real + " once " + n + "\n", real + " nonce 0123456789ABCDEF0123456789ABCDEF\n"}) {
        CHECK(!link::parse_connect(bad, ci).ok());
    }

    // Weak 16-byte PacketCipher refused inside Session::tick
    TestClock clock;
    SimNetwork net;
    SimPort port(net, true);
    Weak128Cipher weak;
    link::MemoryEpochStore weak_epochs;
    link::SessionOptions opt;
    opt.role = link::Role::client;
    opt.peer = net.server_ep;
    opt.epochs = &weak_epochs;
    link::Session weak_sess(opt, weak, port, clock);
    CHECK(weak_sess.tick().code == link::Code::invalid);
}

void test_bootstrap_pq_ssh_and_process(const char* self_argv0) {
    TestClock clock;
    MockRunner mock;
    link::BootstrapOptions opts;
    opts.target = "glenn@127.0.0.1";
    opts.ssh_port = 2222;
    opts.bind_address = "127.0.0.1";

    // Assert explicit OpenSSH PQ KEX & 256-bit ciphers are unconditionally passed on argv
    auto r_argv = link::resolve_host_argv(opts), b_argv = link::bootstrap_argv(opts);
    CHECK(has_arg_prefix(r_argv, std::string("KexAlgorithms=") + link::kPqKexAlgorithms));
    CHECK(has_arg_prefix(r_argv, std::string("Ciphers=") + link::kPqSshCiphers));
    CHECK(has_arg_prefix(b_argv, std::string("KexAlgorithms=") + link::kPqKexAlgorithms));
    CHECK(has_arg_prefix(b_argv, std::string("Ciphers=") + link::kPqSshCiphers));

    // Classical-only KEX refused
    mock.responses = {{0, "hostname 127.0.0.1\nkexalgorithms curve25519-sha256,ecdh-sha2-nistp256\n"}};
    link::BootstrapResult res;
    CHECK(link::bootstrap(opts, clock, mock, res).code == link::Code::protocol);

    // 128-bit SSH cipher refused
    mock.responses = {{0, "hostname 127.0.0.1\nkexalgorithms mlkem768x25519-sha256\nciphers aes128-gcm@openssh.com\n"}};
    CHECK(link::bootstrap(opts, clock, mock, res).code == link::Code::protocol);

    // #1082 H-02: no ssh connection sharing on either argv.
    for (const auto* argv : {&r_argv, &b_argv}) {
        CHECK(has_arg_prefix(*argv, "ControlMaster=no"));
        CHECK(has_arg_prefix(*argv, "ControlPersist=no"));
        CHECK(has_arg_prefix(*argv, "ControlPath=none"));
    }
    // #1082 C-07: exact token lists. A classical KEX beside a PQ one, a PQ name with a suffix, a weak cipher beside a
    // strong one, or no lists at all: each refused.
    mock.responses = {{0, "hostname 127.0.0.1\nkexalgorithms curve25519-sha256,mlkem768x25519-sha256\nciphers aes256-gcm@openssh.com\n"}};
    CHECK(link::bootstrap(opts, clock, mock, res).code == link::Code::protocol);
    mock.responses = {{0, "hostname 127.0.0.1\nkexalgorithms mlkem768x25519-sha256-evil\nciphers aes256-gcm@openssh.com\n"}};
    CHECK(link::bootstrap(opts, clock, mock, res).code == link::Code::protocol);
    mock.responses = {{0, "hostname 127.0.0.1\nkexalgorithms mlkem768x25519-sha256\nciphers aes256-gcm@openssh.com,blowfish-cbc\n"}};
    CHECK(link::bootstrap(opts, clock, mock, res).code == link::Code::protocol);
    mock.responses = {{0, "hostname 127.0.0.1\nkexalgorithms mlkem768x25519-sha256,\nciphers aes256-gcm@openssh.com\n"}};
    CHECK(link::bootstrap(opts, clock, mock, res).code == link::Code::protocol);
    mock.responses = {{0, "hostname 127.0.0.1\n"}};
    CHECK(link::bootstrap(opts, clock, mock, res).code == link::Code::protocol);
    mock.responses = {{0, "hostname 127.0.0.1\nkexalgorithms sntrup761x25519-sha512,mlkem768x25519-sha256\n"
                          "ciphers chacha20-poly1305@openssh.com,aes256-gcm@openssh.com\n"},
                      {0, "NEXUS CONNECT 61234 " + link::encode_key(std::vector<std::uint8_t>(32, 0x44)) + " nonce {NONCE}\n"}};
    CHECK_LINK_OK(link::bootstrap(opts, clock, mock, res));

    // #1082 M-03: a copy of ConnectInfo assigned over another leaves the copy's key, not a mix.
    link::ConnectInfo a, b;
    a.port = 1; a.key.assign(32, 0x11);
    b.port = 2; b.key.assign(32, 0x22);
    b = a;
    CHECK(b.port == 1 && b.key == a.key);

    // Valid PQ KEX + 256-bit ciphers + 256-bit session key succeeds
    std::vector<std::uint8_t> k32(32, 0x55);
    mock.responses = {{0, "user glenn\nhostname 127.0.0.1\nkexalgorithms mlkem768x25519-sha256\nciphers aes256-gcm@openssh.com\n"},
                      {0, "NEXUS CONNECT 61234 " + link::encode_key(k32) + " nonce {NONCE}\n"}};
    CHECK_LINK_OK(link::bootstrap(opts, clock, mock, res));
    CHECK(res.host == "127.0.0.1" && res.connect.port == 61234 && res.connect.key == k32);
    CHECK(mock.seen_argvs.back()[1] == "-T");
    // The nonce went on standard input alone, never in argv (which ps shows); the line says only where it is. ssh -G
    // was given none.
    {
        const std::string sent = mock.seen_inputs.back();
        CHECK(sent.size() == link::kConnectNonceDigits + 1 && sent.back() == '\n');
        CHECK(link::connect_nonce_usable(sent.substr(0, link::kConnectNonceDigits)));
        for (const auto& a : mock.seen_argvs.back()) CHECK(a.find(sent.substr(0, link::kConnectNonceDigits)) == std::string::npos);
        CHECK(mock.seen_argvs.back().back().rfind("env NEXUS_CONNECT_NONCE=stdin ", 0) == 0);
        CHECK(mock.seen_inputs.front().empty());
    }

    // The line is taken only when bound to this request (audit r2, identity); each refused with nothing handed back.
    {
        const std::string g = "hostname 127.0.0.1\nkexalgorithms mlkem768x25519-sha256\nciphers aes256-gcm@openssh.com\n";
        const std::string forged = "NEXUS CONNECT 60500 " + link::encode_key(std::vector<std::uint8_t>(32, 0x66));
        const std::string real = "NEXUS CONNECT 61234 " + link::encode_key(k32) + " nonce {NONCE}";
        const std::vector<std::pair<int, std::string>> refusals = {
            {0, forged + "\n" + real + "\n"},                         // a forged line before the real one
            {0, forged + " nonce " + std::string(32, 'a') + "\n" + real + "\n"},
            {0, forged + "\nx" + real + "\n"},                        // glue: the real line no longer starts a line
            {127, forged + "\n"},                                     // nexus-server missing: the forged line alone
            {127, real + "\n"},                                       // a command that failed, whatever it printed
            {0, forged + "\n"},                                       // exit 0, the forged line alone: no nonce
            {0, "NEXUS CONNECT 61234 " + link::encode_key(k32) + "\n"},   // a server from before the nonce
            {0, "NEXUS CONNECT 61234 " + link::encode_key(k32) + " nonce " + std::string(32, '0') + "\n"},   // wrong
            {0, real + "\nbye\n"},                                     // more after the line
        };
        for (const auto& r : refusals) {
            mock.responses = {{0, g}, r};
            res.connect.port = 1;
            CHECK(!link::bootstrap(opts, clock, mock, res).ok());
            CHECK(res.connect.port == 0 && res.connect.key.empty());
        }
    }

    // Functional test via Layer 1 Process + local_pair (self re-exec)
    std::string self;
    if (!nexus::core::platform::self_path(self).ok()) self = self_argv0;
    link::BootstrapOptions p_opts;
    p_opts.target = "127.0.0.1";
    p_opts.ssh_program = self;
    p_opts.resolve_via_ssh = false;
    p_opts.extra_remote_args = {"--fake-ssh-ok"};
    p_opts.timeout_ms = 5000;
    link::BootstrapResult pres;
    CHECK_LINK_OK(link::bootstrap(p_opts, link::system_clock(), link::process_command_runner(), pres));
    CHECK(pres.host == "127.0.0.1" && pres.connect.port == 60077 && pres.connect.key.size() == 32);

    // Standard error after the line is not output: the line is still the last of standard output, and is taken
    // (#1759 review, Medium: v2 read both streams as one, so this refused a legitimate connection).
    link::BootstrapOptions stderr_opts = p_opts;
    stderr_opts.extra_remote_args = {"--fake-ssh-stderr-after"};
    link::BootstrapResult sres;
    CHECK_LINK_OK(link::bootstrap(stderr_opts, link::system_clock(), link::process_command_runner(), sres));
    CHECK(sres.connect.port == 60078 && sres.connect.key.size() == 32);

    link::BootstrapOptions fail_opts = p_opts;
    fail_opts.extra_remote_args = {"--fake-ssh-fail"};
    CHECK(link::bootstrap(fail_opts, link::system_clock(), link::process_command_runner(), pres).code == link::Code::os);

    link::BootstrapOptions hang_opts = p_opts;
    hang_opts.extra_remote_args = {"--fake-ssh-hang"};
    hang_opts.timeout_ms = 80;
    CHECK(link::bootstrap(hang_opts, link::system_clock(), link::process_command_runner(), pres).code == link::Code::timeout);

    // #1082 H-02: a child that closes its output and lives on is waited for within the deadline, not for ever.
    link::BootstrapOptions closed_opts = p_opts;
    closed_opts.extra_remote_args = {"--fake-ssh-close-hang"};
    closed_opts.timeout_ms = 150;
    const std::int64_t t0 = link::system_clock().now_ms();
    CHECK(link::bootstrap(closed_opts, link::system_clock(), link::process_command_runner(), pres).code == link::Code::timeout);
    CHECK(link::system_clock().now_ms() - t0 < 1500);  // the child sleeps 3 s
}

void test_codec_and_fragment_assembly() {
    link::WireDiff diff;
    diff.opens.push_back({1, "pty"});
    diff.chunks.push_back({1, 0, {1, 2, 3, 4, 5}});
    diff.acks.push_back({1, 5, 65536});
    diff.closes.push_back({1, 5});
    std::vector<std::uint8_t> db, ib;
    CHECK_LINK_OK(link::encode_diff(diff, db));
    link::WireDiff d2;
    CHECK_LINK_OK(link::decode_diff(db.data(), db.size(), d2));
    CHECK(d2.opens.size() == 1 && d2.opens[0].name == "pty" && d2.chunks.size() == 1 && d2.chunks[0].data.size() == 5);
    CHECK(d2.closes.size() == 1 && d2.closes[0].eof_offset == 5 && d2.acks.size() == 1 && d2.acks[0].received == 5);

    link::WireInstruction inst{link::kProtocolVersion, 1, 2, 3, 1, db, {}};
    CHECK_LINK_OK(link::encode_instruction(inst, ib));
    link::WireInstruction i2;
    CHECK_LINK_OK(link::decode_instruction(ib.data(), ib.size(), i2));
    CHECK(i2.old_num == 1 && i2.new_num == 2 && i2.ack_num == 3 && i2.diff == db);

    std::vector<std::uint8_t> corrupt(ib.begin(), ib.begin() + 4);
    CHECK(!link::decode_instruction(corrupt.data(), corrupt.size(), i2).ok());
    CHECK(!link::decode_diff(corrupt.data(), corrupt.size(), d2).ok());

    std::vector<std::uint8_t> big(350);
    for (std::size_t i = 0; i < big.size(); ++i) big[i] = static_cast<std::uint8_t>(i & 0xFF);
    std::vector<std::vector<std::uint8_t>> frames;
    CHECK_LINK_OK(link::slice_fragments(42, 123, 456, big, 100, frames));
    CHECK(frames.size() == 4);

    // In-order and out-of-order + duplicate fragment assembly
    for (int pass = 0; pass < 2; ++pass) {
        link::FragmentAssembly fa;
        bool complete = false;
        std::vector<std::uint8_t> reassembled;
        std::vector<std::size_t> order = (pass == 0) ? std::vector<std::size_t>{0, 1, 2, 3}
                                                     : std::vector<std::size_t>{3, 1, 3, 0, 2};
        for (std::size_t k = 0; k < order.size(); ++k) {
            link::DecodedFragment df;
            CHECK_LINK_OK(link::parse_fragment_frame(frames[order[k]].data(), frames[order[k]].size(), df));
            CHECK_LINK_OK(fa.feed(df, complete, reassembled));
            CHECK(complete == (k + 1 == order.size()));
        }
        CHECK(reassembled == big);
        CHECK(fa.retained_bytes() <= 8192u);
    }

    // Large fragmented assemblies release oversized buffers on completion, abort, and LRU eviction.
    {
        link::FragmentAssembly fa;
        std::vector<std::uint8_t> huge(96u * 1024u, 0x5Du);
        std::vector<std::vector<std::uint8_t>> huge_frames;
        CHECK_LINK_OK(link::slice_fragments(700, 1, 2, huge, 1024, huge_frames));
        CHECK(huge_frames.size() == 96u);
        bool complete = false;
        std::vector<std::uint8_t> out;
        for (std::size_t i = 0; i < huge_frames.size(); ++i) {
            link::DecodedFragment df;
            CHECK_LINK_OK(link::parse_fragment_frame(huge_frames[i].data(), huge_frames[i].size(), df));
            CHECK_LINK_OK(fa.feed(df, complete, out));
        }
        CHECK(complete && out == huge);
        CHECK(fa.retained_bytes() == 0u);

        // Partial 48 KiB fragments in 10 IDs force LRU eviction after 8 slots and must remain tightly bounded.
        std::vector<std::uint8_t> part(4096, 0x3Au);
        for (std::uint64_t id = 800; id < 810; ++id) {
            for (std::uint16_t n = 0; n < 12; ++n) {
                link::DecodedFragment df{1, 2, n, id, false, part.data(), part.size()};
                CHECK_LINK_OK(fa.feed(df, complete, out));
                CHECK(!complete);
            }
        }
        CHECK(fa.retained_bytes() <= 8u * 48u * 1024u);

        // 8 distinct concurrent small IDs force eviction of all 8 partial oversized slots, then complete cleanly.
        for (std::uint64_t id = 900; id < 908; ++id) {
            link::DecodedFragment d0{1, 2, 0, id, false, part.data(), 1024};
            CHECK_LINK_OK(fa.feed(d0, complete, out));
            CHECK(!complete);
        }
        for (std::uint64_t id = 900; id < 908; ++id) {
            link::DecodedFragment d1{1, 2, 1, id, true, part.data(), 1024};
            CHECK_LINK_OK(fa.feed(d1, complete, out));
            CHECK(complete && out.size() == 2048u);
        }
        CHECK(fa.retained_bytes() <= 8u * 8192u);

        // Error abort on an oversized partial slot releases retained buffers immediately.
        link::FragmentAssembly fa2;
        for (std::uint16_t n = 0; n < 3; ++n) {
            link::DecodedFragment f{1, 2, n, 999, false, part.data(), 4096};
            CHECK_LINK_OK(fa2.feed(f, complete, out));
        }
        CHECK(fa2.retained_bytes() >= 12u * 1024u);
        link::DecodedFragment bad_dup{1, 2, 1, 999, true, part.data(), 10};
        CHECK(!fa2.feed(bad_dup, complete, out).ok());
        CHECK(fa2.retained_bytes() == 0u);
    }
}

void test_session_aes256_ocb_roam_outage_and_security() {
    TestClock clock;
    SimNetwork net;
    SimPort c_port(net, true), s_port(net, false);

    std::vector<std::uint8_t> key(32);
    for (std::size_t i = 0; i < 32; ++i) key[i] = static_cast<std::uint8_t>(0xA0 + i);
    link::Aes256OcbCipher c_cipher, s_cipher, ref_cipher;
    CHECK_LINK_OK(link::Aes256OcbCipher::create(key, c_cipher));
    CHECK_LINK_OK(link::Aes256OcbCipher::create(key, s_cipher));
    CHECK_LINK_OK(link::Aes256OcbCipher::create(key, ref_cipher));
    RecordingObserver c_obs, s_obs;

    link::SessionOptions c_opt;
    c_opt.role = link::Role::client;
    c_opt.peer = net.server_ep;
    c_opt.max_fragment_payload = 180;
    c_opt.max_diff_bytes = 256;
    c_opt.tx_queue_limit = 4096;
    c_opt.rx_window_bytes = 2048;
    c_opt.initial_rto_ms = 100;
    c_opt.max_rto_ms = 800;
    c_opt.heartbeat_ms = 500;
    c_opt.outage_threshold_ms = 2000;
    c_opt.observer = &c_obs;
    link::MemoryEpochStore c_epochs, s_epochs;
    c_opt.epochs = &c_epochs;

    link::SessionOptions s_opt = c_opt;
    s_opt.role = link::Role::server;
    s_opt.peer = link::Endpoint{};
    s_opt.observer = &s_obs;
    s_opt.epochs = &s_epochs;

    link::Session client(c_opt, c_cipher, c_port, clock), server(s_opt, s_cipher, s_port, clock);

    link::ChannelId ch_ctrl = 0, ch_pty = 0;
    CHECK_LINK_OK(client.open_channel("ctrl", ch_ctrl));
    CHECK_LINK_OK(client.open_channel("pty", ch_pty));
    CHECK(ch_ctrl == 1 && ch_pty == 3);
    CHECK(client.write_channel(ch_ctrl, std::string(5000, 'x').data(), 5000).code == link::Code::busy);

    const std::string p1 = "hello-pq-nexus|";
    std::string big_msg(900, 'Z');
    CHECK_LINK_OK(client.write_channel(ch_ctrl, p1.data(), p1.size()));
    CHECK_LINK_OK(client.write_channel(ch_pty, big_msg.data(), big_msg.size()));
    net.duplicate_next = true;
    net.reverse_next = true;
    pump(client, server, clock, 14);

    std::string s_ctrl, s_pty;
    CHECK_LINK_OK(server.read_channel_string(ch_ctrl, 4096, s_ctrl));
    CHECK_LINK_OK(server.read_channel_string(ch_pty, 4096, s_pty));
    CHECK(s_ctrl == p1 && s_pty == big_msg);

    // Server -> client multiplexed write
    link::ChannelId ch_srv = 0;
    CHECK_LINK_OK(server.open_channel("events", ch_srv));
    CHECK(ch_srv == 2);
    CHECK_LINK_OK(server.write_channel(ch_srv, "ready!", 6));
    pump(client, server, clock, 6);
    std::string c_srv;
    CHECK_LINK_OK(client.read_channel_string(ch_srv, 64, c_srv));
    CHECK(c_srv == "ready!");

    // Simulated Tailscale update/restart: total UDP outage past outage_threshold_ms
    net.outage = true;
    const std::string p2 = "during-tailscale-restart|";
    CHECK_LINK_OK(client.write_channel(ch_ctrl, p2.data(), p2.size()));
    for (int i = 0; i < 6; ++i) pump(client, server, clock, 1, 500);
    CHECK(client.in_outage() && server.in_outage());
    CHECK(s_obs.has(link::Step::outage_enter) && c_obs.has(link::Step::outage_enter));

    // Client roams IP + port while Tailscale restarts!
    net.outage = false;
    net.client_ep = {"100.64.9.42", 52222};
    const std::string p3 = "after-roam-resumed";
    CHECK_LINK_OK(client.write_channel(ch_ctrl, p3.data(), p3.size()));
    CHECK_LINK_OK(client.close_channel(ch_ctrl));
    pump(client, server, clock, 15, 100);

    CHECK(!client.in_outage() && !server.in_outage());
    CHECK(server.peer() == net.client_ep && server.roams() == 1);
    CHECK(s_obs.has(link::Step::outage_resume) && s_obs.has(link::Step::roam));
    std::string rest;
    CHECK_LINK_OK(server.read_channel_string(ch_ctrl, 4096, rest));
    CHECK(rest == p2 + p3);
    std::string eof_dummy;
    CHECK(server.read_channel_string(ch_ctrl, 64, eof_dummy).code == link::Code::closed);

    // Adversarial: replay attack + 1-bit tampered AES-256-OCB packet + direction reflection
    link::Endpoint saved_peer = server.peer();
    std::uint64_t pre_rep = server.replay_drops(), pre_auth = server.auth_drops();
    CHECK(!net.captured_c2s.empty());
    RelayPacket replay = net.captured_c2s.back();
    net.to_server.push_back(replay);
    RelayPacket tampered = replay;
    tampered.src = {"203.0.113.7", 1337};
    tampered.data[tampered.data.size() / 2] ^= 0x01u;
    net.to_server.push_back(tampered);
    std::vector<std::uint8_t> srv_sealed;
    CHECK_LINK_OK(ref_cipher.seal((std::uint64_t{1} << 63) | 99999ULL,
                                  reinterpret_cast<const std::uint8_t*>("\x00\x01\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x80\x00"),
                                  14, srv_sealed));
    net.to_server.push_back(RelayPacket{{"203.0.113.8", 1338}, net.server_ep, std::move(srv_sealed)});
    CHECK_LINK_OK(server.tick());
    CHECK(server.replay_drops() == pre_rep + 1);
    CHECK(server.auth_drops() == pre_auth + 2);
    CHECK(server.peer() == saved_peer && server.roams() == 1);

    // Exact 64-packet replay window edge (offset == 64 must be dropped)
    {
        SimNetwork enet;
        SimPort ec_port(enet, true), es_port(enet, false);
        link::Aes256OcbCipher ec_c, es_c;
        CHECK_LINK_OK(link::Aes256OcbCipher::create(key, ec_c));
        CHECK_LINK_OK(link::Aes256OcbCipher::create(key, es_c));
        TestClock eclk(2000);
        link::SessionOptions ec_opt = c_opt, es_opt = s_opt;
        ec_opt.observer = nullptr;
        es_opt.observer = nullptr;
        ec_opt.peer = enet.server_ep;
        es_opt.peer = link::Endpoint{};
        link::MemoryEpochStore ec_epochs, es_epochs;
        ec_opt.epochs = &ec_epochs;
        es_opt.epochs = &es_epochs;
        link::Session ecli(ec_opt, ec_c, ec_port, eclk), esrv(es_opt, es_c, es_port, eclk);
        link::ChannelId ech = 0;
        CHECK_LINK_OK(ecli.open_channel("edge", ech));
        CHECK_LINK_OK(ecli.tick());
        CHECK_LINK_OK(esrv.tick());
        const std::uint64_t base = ecli.tx_epoch() << link::kCounterBits;  // the layout: epoch high, counter from 1
        CHECK(ecli.tx_epoch() == 1 && ecli.boot_epoch() == 1);
        CHECK(!enet.captured_c2s.empty() && esrv.rx_highest_seq() == base + 1);
        const RelayPacket seq1_pkt = enet.captured_c2s[0];
        for (int i = 0; i < 32; ++i) {
            CHECK_LINK_OK(ecli.write_channel(ech, "x", 1));
            eclk.advance(10);
            CHECK_LINK_OK(ecli.tick());
            CHECK_LINK_OK(esrv.tick());
            std::string d; link::ChannelStatus cst;
            if (esrv.channel_status(ech, cst)) (void)esrv.read_channel_string(ech, 256, d);
        }
        CHECK(esrv.rx_highest_seq() == base + 65);
        const std::uint64_t pre = esrv.replay_drops();
        enet.to_server.push_back(seq1_pkt);
        CHECK_LINK_OK(esrv.tick());
        CHECK(esrv.replay_drops() == pre + 1);
    }
}

class SwitchingUdp final : public link::DatagramTransport {
public:
    link::UdpSocket first, second;
    bool use_second = false;
    link::Status send(const link::Endpoint& to, const std::uint8_t* data, std::size_t size) override {
        return (use_second ? second : first).send(to, data, size);
    }
    link::Status receive(link::Endpoint& from, std::vector<std::uint8_t>& out, bool& got) override {
        return (use_second ? second : first).receive(from, out, got);
    }
};

void test_real_udp_loopback_roam() {
    link::UdpSocket srv_sock;
    SwitchingUdp cli_port;
    CHECK_LINK_OK(srv_sock.open_bound("127.0.0.1", 0));
    CHECK(srv_sock.local_port() != 0);
    CHECK_LINK_OK(cli_port.first.open_bound("127.0.0.1", 0));
    CHECK_LINK_OK(cli_port.second.open_bound("127.0.0.1", 0));
    CHECK(cli_port.first.local_port() != cli_port.second.local_port());

    std::vector<std::uint8_t> key(32, 0x7E);
    link::Aes256OcbCipher c_cipher, s_cipher;
    CHECK_LINK_OK(link::Aes256OcbCipher::create(key, c_cipher));
    CHECK_LINK_OK(link::Aes256OcbCipher::create(key, s_cipher));
    link::Endpoint srv_ep{"127.0.0.1", srv_sock.local_port()};

    link::SessionOptions c_opt;
    c_opt.role = link::Role::client;
    c_opt.peer = srv_ep;
    c_opt.initial_rto_ms = 30;
    c_opt.max_rto_ms = 120;
    link::MemoryEpochStore c_epochs, s_epochs;
    c_opt.epochs = &c_epochs;
    link::SessionOptions s_opt = c_opt;
    s_opt.role = link::Role::server;
    s_opt.peer = link::Endpoint{};
    s_opt.epochs = &s_epochs;

    link::Session client(c_opt, c_cipher, cli_port, link::system_clock());
    link::Session server(s_opt, s_cipher, srv_sock, link::system_clock());

    link::ChannelId ch = 0;
    CHECK_LINK_OK(client.open_channel("udp", ch));
    CHECK_LINK_OK(client.write_channel(ch, "sock1-", 6));
    std::string received;
    for (int i = 0; i < 40 && received.size() < 6; ++i) {
        CHECK_LINK_OK(client.tick());
        CHECK_LINK_OK(server.tick());
        if (!server.channels().empty()) {
            std::string part;
            CHECK_LINK_OK(server.read_channel_string(ch, 64, part));
            received += part;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(received == "sock1-");
    CHECK(server.peer().port == cli_port.first.local_port());

    cli_port.use_second = true;
    CHECK_LINK_OK(client.write_channel(ch, "sock2", 5));
    for (int i = 0; i < 40 && received.size() < 11; ++i) {
        CHECK_LINK_OK(client.tick());
        CHECK_LINK_OK(server.tick());
        std::string part;
        CHECK_LINK_OK(server.read_channel_string(ch, 64, part));
        received += part;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(server.peer().port == cli_port.second.local_port());
    CHECK(server.roams() == 1);
    CHECK(received == "sock1-sock2");
}

class TransientDropPort final : public link::DatagramTransport {
public:
    SimNetwork& net;
    bool client = false;
    bool drop_busy = false;
    bool v4_only = true;
    TransientDropPort(SimNetwork& n, bool c) : net(n), client(c) {}
    bool can_send_to(const link::Endpoint& to) const override {
        if (!to.valid()) return false;
        if (v4_only && to.host.find(':') != std::string::npos) return false;
        return true;
    }
    link::Status send(const link::Endpoint& to, const std::uint8_t* data, std::size_t size) override {
        if (!can_send_to(to)) return link::Status{link::Code::invalid, 0, "family mismatch"};
        if (drop_busy) return link::Status{link::Code::busy, 101, "ENETUNREACH transient"};
        RelayPacket p{client ? net.client_ep : net.server_ep, to, std::vector<std::uint8_t>(data, data + size)};
        if (client) {
            net.to_server.push_back(p);
            if (net.captured_c2s.size() < 64) net.captured_c2s.push_back(p);
        } else {
            net.to_client.push_back(std::move(p));
        }
        return link::Status{};
    }
    link::Status receive(link::Endpoint& from, std::vector<std::uint8_t>& out, bool& got) override {
        if (drop_busy) { got = false; return link::Status{link::Code::busy, 101, "ENETUNREACH transient"}; }
        auto& q = client ? net.to_client : net.to_server;
        if (q.empty()) { got = false; return link::Status{}; }
        from = q.front().src;
        out = std::move(q.front().data);
        q.pop_front();
        got = true;
        return link::Status{};
    }
};

void test_slice1_aurora_hardening() {
    // Instrument 8d: bootstrap resolve_host fails closed if ssh -G omits kexalgorithms or ciphers!
    {
        TestClock clk;
        MockRunner mock;
        link::BootstrapOptions opts;
        opts.target = "glenn@127.0.0.1";
        std::string host_out;
        mock.responses = {{0, "hostname 127.0.0.1\n"}};
        CHECK(link::resolve_host(opts, clk, mock, host_out).code == link::Code::protocol);
        mock.responses = {{0, "hostname 127.0.0.1\nkexalgorithms mlkem768x25519-sha256\n"}};
        CHECK(link::resolve_host(opts, clk, mock, host_out).code == link::Code::protocol);
        mock.responses = {{0, "hostname 127.0.0.1\nciphers aes256-gcm@openssh.com\n"}};
        CHECK(link::resolve_host(opts, clk, mock, host_out).code == link::Code::protocol);
    }

    // Instrument 8c: codec LoadMeasure rejects huge/malicious length headers noexcept without unbounded std::bad_alloc!
    {
        std::vector<std::uint8_t> malicious_diff(64, 0xFF);
        link::WireDiff wdiff;
        CHECK(link::decode_diff(malicious_diff.data(), malicious_diff.size(), wdiff).code == link::Code::protocol);
        std::vector<std::uint8_t> malicious_inst(64, 0xFF);
        malicious_inst[0] = 1; malicious_inst[1] = 0; malicious_inst[2] = 0; malicious_inst[3] = 0;
        link::WireInstruction winst;
        CHECK(link::decode_instruction(malicious_inst.data(), malicious_inst.size(), winst).code == link::Code::protocol);
    }

    // Instrument 7b & 8a: Real UdpSocket can_send_to family check + MSG_TRUNC oversized datagram drop!
    {
        link::UdpSocket rx_sock, tx_sock;
        CHECK_LINK_OK(rx_sock.open_bound("127.0.0.1", 0));
        CHECK_LINK_OK(tx_sock.open_client(false));
        const link::Endpoint dst{"127.0.0.1", rx_sock.local_port()};
        CHECK(rx_sock.can_send_to(dst));
        CHECK(!rx_sock.can_send_to(link::Endpoint{"::1", rx_sock.local_port()}));

        std::vector<std::uint8_t> huge_pkt(5000, 0xAB);
        (void)tx_sock.send(dst, huge_pkt.data(), huge_pkt.size());
        const std::string ok_msg = "small-ok-pkt";
        CHECK_LINK_OK(tx_sock.send(dst, reinterpret_cast<const std::uint8_t*>(ok_msg.data()), ok_msg.size()));

        bool got = false;
        link::Endpoint from;
        std::vector<std::uint8_t> pkt;
        for (int i = 0; i < 50 && !got; ++i) {
            CHECK_LINK_OK(rx_sock.receive(from, pkt, got));
            if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(got);
        CHECK(std::string(pkt.begin(), pkt.end()) == ok_msg);
    }

    // Instrument 7a, 8a, 8b: Transient ENETUNREACH roam survival + family-mismatch roam rejection + one-sided boot_epoch restart!
    {
        TestClock clk;
        SimNetwork net;
        TransientDropPort c_port(net, true), s_port(net, false);
        std::vector<std::uint8_t> key(32, 0x42);
        link::Aes256OcbCipher c1_cip, s_cip;
        CHECK_LINK_OK(link::Aes256OcbCipher::create(key, c1_cip));
        CHECK_LINK_OK(link::Aes256OcbCipher::create(key, s_cip));
        RecordingObserver s_obs;

        link::SessionOptions c_opt;
        c_opt.role = link::Role::client;
        c_opt.peer = net.server_ep;
        c_opt.outage_threshold_ms = 1000;
        link::MemoryEpochStore c_epochs, s_epochs;  // one per machine: the restarted client shares the first's
        c_opt.epochs = &c_epochs;

        link::SessionOptions s_opt = c_opt;
        s_opt.role = link::Role::server;
        s_opt.peer = link::Endpoint{};
        s_opt.epochs = &s_epochs;
        s_opt.observer = &s_obs;

        link::Session client1(c_opt, c1_cip, c_port, clk), server(s_opt, s_cip, s_port, clk);
        link::ChannelId ch1 = 0;
        CHECK_LINK_OK(client1.open_channel("main", ch1));
        CHECK_LINK_OK(client1.write_channel(ch1, "leg1", 4));
        pump(client1, server, clk, 10);
        std::string got1;
        CHECK_LINK_OK(server.read_channel_string(ch1, 1024, got1));
        CHECK(got1 == "leg1");
        CHECK(!net.captured_c2s.empty());
        const RelayPacket old_c1_pkt = net.captured_c2s.front();

        // 7a) Transient network drop (ENETUNREACH / Code::busy) must enter outage without failing Session::tick()!
        c_port.drop_busy = true;
        s_port.drop_busy = true;
        CHECK_LINK_OK(client1.write_channel(ch1, "-roam", 5));
        for (int i = 0; i < 25; ++i) {
            CHECK_LINK_OK(client1.tick());
            CHECK_LINK_OK(server.tick());
            clk.advance(100);
        }
        CHECK(client1.in_outage());
        c_port.drop_busy = false;
        s_port.drop_busy = false;

        // 8a) Spoofed/incompatible IPv6 source endpoint on IPv4-only server socket MUST NOT commit server.peer()!
        net.client_ep = link::Endpoint{"::1", 59999};
        CHECK_LINK_OK(client1.tick());
        CHECK_LINK_OK(server.tick());
        CHECK((server.peer() == link::Endpoint{"10.0.0.10", 41000}));

        // Compatible IPv4 roam heals outage and delivers "-roam"!
        net.client_ep = link::Endpoint{"10.0.0.77", 42000};
        pump(client1, server, clk, 10);
        CHECK(!client1.in_outage());
        CHECK(server.peer() == net.client_ep);
        CHECK_LINK_OK(server.read_channel_string(ch1, 1024, got1));
        CHECK(got1 == "-roam");

        // 8b) One-sided client restart, its epoch from the same store, MUST NOT wedge replay window or SSP state num!
        link::Aes256OcbCipher c2_cip;
        CHECK_LINK_OK(link::Aes256OcbCipher::create(key, c2_cip));
        link::Session client2(c_opt, c2_cip, c_port, clk);
        CHECK(client2.boot_epoch() > client1.boot_epoch());
        CHECK(client2.tx_seq() > client1.tx_seq());
        link::ChannelId ch2 = 0;
        CHECK_LINK_OK(client2.open_channel("restarted", ch2));
        CHECK_LINK_OK(client2.write_channel(ch2, "fresh-epoch", 11));
        pump(client2, server, clk, 10);
        std::string got2;
        CHECK_LINK_OK(server.read_channel_string(ch2, 1024, got2));
        CHECK(got2 == "fresh-epoch");

        // Replaying old client1 packet MUST still be rejected as a replay!
        s_obs.events.clear();
        net.to_server.push_back(old_c1_pkt);
        CHECK_LINK_OK(server.tick());
        CHECK(s_obs.has(link::Step::replay_drop));
    }
}

// Ported from Emma's #1082 (emma/core-l4-connection, 917671e5) by meaning onto the compacted link: her test, with
// the epoch stores the link now needs and the server ticked until each window ack is out (v2 batches them).
void test_budget_omitted_control_and_reordered_ack() {
    TestClock clock;
    SimNetwork net;
    SimPort c_port(net, true), s_port(net, false);
    std::vector<std::uint8_t> key(32, 0x42);
    link::Aes256OcbCipher c_cipher, s_cipher;
    CHECK_LINK_OK(link::Aes256OcbCipher::create(key, c_cipher));
    CHECK_LINK_OK(link::Aes256OcbCipher::create(key, s_cipher));

    // Tight max_diff_bytes forces opens/closes/acks and chunks across packets with intentional drops
    link::SessionOptions c_opt;
    link::MemoryEpochStore c_epochs, s_epochs;
    c_opt.epochs = &c_epochs;
    c_opt.role = link::Role::client;
    c_opt.peer = net.server_ep;
    c_opt.max_diff_bytes = 64;
    c_opt.rx_window_bytes = 256;
    c_opt.initial_rto_ms = 50;
    c_opt.max_rto_ms = 200;
    c_opt.pacing_ms = 5;
    link::SessionOptions s_opt = c_opt;
    s_opt.role = link::Role::server;
    s_opt.peer = link::Endpoint{};
    s_opt.epochs = &s_epochs;

    link::Session client(c_opt, c_cipher, c_port, clock), server(s_opt, s_cipher, s_port, clock);
    link::ChannelId c1 = 0, c2 = 0, c3 = 0;
    CHECK_LINK_OK(client.open_channel("bulk", c1));
    CHECK_LINK_OK(client.open_channel("ctrl2", c2));
    CHECK_LINK_OK(client.open_channel("win3", c3));
    std::string bulk(400, 'B');
    CHECK_LINK_OK(client.write_channel(c1, bulk.data(), bulk.size()));
    CHECK_LINK_OK(client.write_channel(c2, "bye", 3));
    CHECK_LINK_OK(client.close_channel(c2));
    CHECK_LINK_OK(client.write_channel(c3, std::string(256, 'W').data(), 256));

    // Drop the first c2s packet (carrying initial opens), then pump with advances
    CHECK_LINK_OK(client.tick());
    CHECK(!net.to_server.empty());
    net.to_server.pop_front();
    clock.advance(60);
    pump(client, server, clock, 40, 20);

    std::string got1, got2, got3;
    for (int i = 0; i < 10; ++i) {
        std::string tmp;
        CHECK_LINK_OK(server.read_channel_string(c1, 512, tmp));
        got1 += tmp;
        CHECK_LINK_OK(server.read_channel_string(c3, 512, tmp));
        got3 += tmp;
        pump(client, server, clock, 2, 10);
    }
    CHECK_LINK_OK(server.read_channel_string(c2, 64, got2));
    std::string eof2;
    CHECK(server.read_channel_string(c2, 64, eof2).code == link::Code::closed);
    CHECK(got1 == bulk && got2 == "bye" && got3.size() == 256);

    // After draining c3 rx_ready (avail=0 -> 256), server ack MUST reopen client peer_window so more data flows!
    CHECK_LINK_OK(client.write_channel(c3, "after-window", 12));
    pump(client, server, clock, 20, 20);
    std::string got3b;
    CHECK_LINK_OK(server.read_channel_string(c3, 64, got3b));
    CHECK(got3b == "after-window");

    // Monotonic per-channel peer_window guard against reordered older ChannelAck packet
    // Fill server rx_ready to 256 (window = 0), capture server Packet A, drain server rx_ready, emit Packet B (window = 256),
    // deliver Packet B first, then deliver stale Packet A, and confirm client window remains 256.
    CHECK_LINK_OK(client.write_channel(c3, std::string(256, 'F').data(), 256));
    pump(client, server, clock, 12, 15);
    net.to_client.clear();
    // Server now has rx_ready = 256 (avail = 0) and should send Packet A on heartbeat or duplicate trigger
    CHECK_LINK_OK(client.write_channel(c3, "probe", 5));
    // Force client transmit even if peer_window == 0 or wait for Packet A via server read/ack cycle:
    // Read 200B so avail=200 (Packet A), then read 56B (avail=256, Packet B), reorder Packet B ahead of Packet A!
    std::string tmp_drop;
    // v2's link batches window acks (an ack goes when the window opens past half, or after 25 ms with it dirty), so
    // the server is ticked until each ack is out rather than once.
    auto next_server_packet = [&]() {
        for (int i = 0; i < 100 && net.to_client.empty(); ++i) {
            clock.advance(30);
            CHECK_LINK_OK(server.tick());
        }
        CHECK(!net.to_client.empty());
        RelayPacket p = net.to_client.empty() ? RelayPacket{} : net.to_client.back();
        net.to_client.clear();
        return p;
    };
    CHECK_LINK_OK(server.read_channel_string(c3, 128, tmp_drop));
    CHECK(tmp_drop.size() == 128);
    RelayPacket pkt_a = next_server_packet();

    CHECK_LINK_OK(server.read_channel_string(c3, 128, tmp_drop));
    CHECK(tmp_drop.size() == 128);
    RelayPacket pkt_b = next_server_packet();

    net.to_client.push_back(pkt_b);
    CHECK_LINK_OK(client.tick());  // Deliver newer Packet B (window = 256)
    net.to_client.push_back(pkt_a);
    CHECK_LINK_OK(client.tick());  // Deliver older Packet A (window = 128, smaller!)

    // Write 200 bytes cleanly exceeding stale Packet A's window (128); block s2c ACKs so ONLY pkt_b's 256B window lets them flow!
    std::string over200(200, 'M');
    CHECK_LINK_OK(client.write_channel(c3, over200.data(), over200.size()));
    for (int i = 0; i < 12; ++i) {
        clock.advance(10);
        CHECK_LINK_OK(client.tick());
        CHECK_LINK_OK(server.tick());
        net.to_client.clear();
    }
    std::string got_over;
    CHECK_LINK_OK(server.read_channel_string(c3, 512, got_over));
    CHECK(got_over.find(over200) != std::string::npos);
}

// #1082 C-04, the part v2 lacked: controls left out of a full instruction are sent again at the pacing interval, and the
// next instruction starts with the first one left out, so no channel's open, ack or close waits an RTO or starves
// behind the channels before it.
void test_omitted_controls_paced_and_fair() {
    TestClock clock;
    SimNetwork net;
    SimPort c_port(net, true), s_port(net, false);
    std::vector<std::uint8_t> key(32, 0x24);
    link::Aes256OcbCipher c_cipher, s_cipher;
    CHECK_LINK_OK(link::Aes256OcbCipher::create(key, c_cipher));
    CHECK_LINK_OK(link::Aes256OcbCipher::create(key, s_cipher));
    link::MemoryEpochStore c_epochs, s_epochs;
    link::SessionOptions c_opt;
    c_opt.role = link::Role::client;
    c_opt.peer = net.server_ep;
    c_opt.max_diff_bytes = 64;  // two opens of a 20-byte name, at most, in one instruction
    c_opt.initial_rto_ms = 400;
    c_opt.pacing_ms = 5;
    c_opt.heartbeat_ms = 2000;
    c_opt.epochs = &c_epochs;
    link::SessionOptions s_opt = c_opt;
    s_opt.role = link::Role::server;
    s_opt.peer = link::Endpoint{};
    s_opt.epochs = &s_epochs;
    link::Session client(c_opt, c_cipher, c_port, clock), server(s_opt, s_cipher, s_port, clock);
    std::vector<link::ChannelId> ids(8);
    for (auto& id : ids) CHECK_LINK_OK(client.open_channel("channel-with-a-name", id));
    std::int64_t elapsed = 0;
    for (; elapsed < 2000 && server.channels().size() < ids.size(); elapsed += 5) {
        CHECK_LINK_OK(client.tick());
        CHECK_LINK_OK(server.tick());
        clock.advance(5);
    }
    CHECK(server.channels().size() == ids.size());
    CHECK(elapsed < 200);  // well under one RTO (400 ms), let alone one for each instruction the opens need
}

// #1082's RTO-versus-heartbeat livelock: Emma's test, with epoch stores. v2's link already keeps a retransmit
// deadline per channel that a heartbeat does not move (5b89d433, from emma/core-chaos), so it passes unchanged.
void test_rto_not_starved_by_frequent_heartbeat() {
    TestClock clock;
    SimNetwork net;
    SimPort c_port(net, true), s_port(net, false);
    std::vector<std::uint8_t> key(32, 0x5A);
    link::Aes256OcbCipher c_cipher, s_cipher;
    CHECK_LINK_OK(link::Aes256OcbCipher::create(key, c_cipher));
    CHECK_LINK_OK(link::Aes256OcbCipher::create(key, s_cipher));

    // Configure max_rto_ms (240ms) > heartbeat_ms (40ms): heartbeats MUST NOT postpone pending RTO!
    link::SessionOptions c_opt;
    link::MemoryEpochStore c_epochs, s_epochs;
    c_opt.epochs = &c_epochs;
    c_opt.role = link::Role::client;
    c_opt.peer = net.server_ep;
    c_opt.initial_rto_ms = 60;
    c_opt.max_rto_ms = 240;
    c_opt.heartbeat_ms = 40;
    c_opt.outage_threshold_ms = 2000;
    link::SessionOptions s_opt = c_opt;
    s_opt.role = link::Role::server;
    s_opt.peer = link::Endpoint{};
    s_opt.epochs = &s_epochs;

    link::Session client(c_opt, c_cipher, c_port, clock), server(s_opt, s_cipher, s_port, clock);
    link::ChannelId id = 0;
    CHECK_LINK_OK(client.open_channel("hb-rto", id));
    pump(client, server, clock, 4, 20);

    // Drop the initial transmission of "recover-me" during outage while client ticks every 40ms (backing off RTO > 40ms)
    net.outage = true;
    CHECK_LINK_OK(client.write_channel(id, "recover-me", 10));
    for (int i = 0; i < 12; ++i) { clock.advance(45); CHECK_LINK_OK(client.tick()); }
    CHECK(client.rto_ms() > c_opt.heartbeat_ms);

    // End outage and tick at 45ms (< 240ms RTO!): heartbeat fires repeatedly, MUST still let RTO fire & deliver!
    net.outage = false;
    std::string rx;
    for (int i = 0; i < 30 && rx.size() < 10; ++i) {
        clock.advance(45);
        CHECK_LINK_OK(client.tick());
        CHECK_LINK_OK(server.tick());
        std::string tmp;
        CHECK_LINK_OK(server.read_channel_string(id, 64, tmp));
        rx += tmp;
    }
    CHECK(rx == "recover-me");
}

// #1082 H-05: Emma's test, with epoch stores. 64 channels opened, used and closed both ways leave no channel
// behind, and a late open of a retired id is refused.
void test_channel_retirement_and_tombstone() {
    TestClock clock;
    SimNetwork net;
    SimPort c_port(net, true), s_port(net, false);
    std::vector<std::uint8_t> key(32, 0x3C);
    link::Aes256OcbCipher c_cipher, s_cipher, ref_cipher;
    CHECK_LINK_OK(link::Aes256OcbCipher::create(key, c_cipher));
    CHECK_LINK_OK(link::Aes256OcbCipher::create(key, s_cipher));
    CHECK_LINK_OK(link::Aes256OcbCipher::create(key, ref_cipher));

    link::SessionOptions c_opt;
    link::MemoryEpochStore c_epochs, s_epochs;
    c_opt.epochs = &c_epochs;
    c_opt.role = link::Role::client;
    c_opt.peer = net.server_ep;
    c_opt.initial_rto_ms = 20;
    c_opt.max_rto_ms = 80;
    link::SessionOptions s_opt = c_opt;
    s_opt.role = link::Role::server;
    s_opt.peer = link::Endpoint{};
    s_opt.epochs = &s_epochs;

    link::Session client(c_opt, c_cipher, c_port, clock), server(s_opt, s_cipher, s_port, clock);
    link::ChannelId last_id = 0;
    for (int i = 0; i < 64; ++i) {
        link::ChannelId id = 0;
        CHECK_LINK_OK(client.open_channel("ephem", id));
        last_id = id;
        CHECK_LINK_OK(client.write_channel(id, "ok", 2));
        CHECK_LINK_OK(client.close_channel(id));
        pump(client, server, clock, 6, 10);
        std::string rx, end;
        CHECK_LINK_OK(server.read_channel_string(id, 32, rx));
        CHECK(rx == "ok");
        CHECK(server.read_channel_string(id, 32, end).code == link::Code::closed);  // v2: a channel retires once its user read its end
        CHECK_LINK_OK(server.close_channel(id));
        pump(client, server, clock, 6, 10);
        CHECK(client.read_channel_string(id, 32, end).code == link::Code::closed);
        pump(client, server, clock, 2, 10);
    }
    pump(client, server, clock, 20, 30);  // the last acks of the last close
    CHECK(client.channels().empty() && server.channels().empty());

    // A stale/late WireChannelOpen for a retired channel ID MUST be rejected by tombstone ring
    link::WireDiff zombie;
    zombie.opens.push_back({last_id, "zombie"});
    std::vector<std::uint8_t> db, ib, frame, pkt;
    CHECK_LINK_OK(link::encode_diff(zombie, db));
    link::WireInstruction inst{link::kProtocolVersion, 0, server.rx_state_num() + 1, 0, 0, db, {}};
    CHECK_LINK_OK(link::encode_instruction(inst, ib));
    std::vector<std::vector<std::uint8_t>> frames;
    CHECK_LINK_OK(link::slice_fragments(99999, 100, 0, ib, 1100, frames));
    CHECK(frames.size() == 1);
    CHECK_LINK_OK(ref_cipher.seal(server.rx_highest_seq() + 10, frames[0].data(), frames[0].size(), pkt));
    net.to_server.push_back(RelayPacket{net.client_ep, net.server_ep, std::move(pkt)});
    CHECK_LINK_OK(server.tick());
    CHECK(server.channels().empty());
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1) {
        std::string arg = argv[argc - 1];
        if (arg.find("--fake-ssh-ok") != std::string::npos) {
            // nexus-server's end: the window's nonce, read on standard input, ends the line.
            std::string input, nonce;
            char c = 0;
            while (input.size() <= link::kConnectNonceMaxInput && std::fread(&c, 1, 1, stdin) == 1) {
                input += c;
                if (c == '\n') break;
            }
            if (!link::read_connect_nonce(input, nonce).ok()) return 3;
            std::vector<std::uint8_t> k(32, 0x1A);
            std::printf("%s", link::format_connect_line(60077, k, nonce).c_str());
            std::fflush(stdout);
            return 0;
        }
        if (arg.find("--fake-ssh-stderr-after") != std::string::npos) {
            // The server's line, then standard error after it: a logout file, ssh's late warning, a server that logs.
            std::string input, nonce;
            char c = 0;
            while (input.size() <= link::kConnectNonceMaxInput && std::fread(&c, 1, 1, stdin) == 1) {
                input += c;
                if (c == '\n') break;
            }
            if (!link::read_connect_nonce(input, nonce).ok()) return 3;
            std::vector<std::uint8_t> k(32, 0x1B);
            std::printf("%s", link::format_connect_line(60078, k, nonce).c_str());
            std::fflush(stdout);
            std::fprintf(stderr, "link_test: standard error after the CONNECT line (expected here)\n");
            std::fflush(stderr);
            return 0;
        }
        if (arg.find("--fake-ssh-fail") != std::string::npos) {
            std::fprintf(stderr, "Permission denied\n");
            return 255;
        }
        if (arg.find("--fake-ssh-close-hang") != std::string::npos) {
            std::fclose(stdout);
            std::fclose(stderr);
            std::this_thread::sleep_for(std::chrono::milliseconds(3000));
            return 0;
        }
        if (arg.find("--fake-ssh-hang") != std::string::npos) {
            std::this_thread::sleep_for(std::chrono::milliseconds(800));
            return 0;
        }
    }

    test_post_quantum_keys_and_connect_parse();
    test_bootstrap_pq_ssh_and_process(argv[0]);
    test_codec_and_fragment_assembly();
    test_session_aes256_ocb_roam_outage_and_security();
    test_real_udp_loopback_roam();
    test_slice1_aurora_hardening();
    test_budget_omitted_control_and_reordered_ack();
    test_omitted_controls_paced_and_fair();
    test_rto_not_starved_by_frequent_heartbeat();
    test_channel_retirement_and_tombstone();

    return check::finish("link");
}
