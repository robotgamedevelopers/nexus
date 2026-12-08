#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <utility>
#include <vector>

#include "fuzz_common.h"
#include "link/link.h"

namespace nexus::core::fuzz {

class MockLinkClock final : public nexus::core::link::Clock {
public:
    std::int64_t now_ms() override { return now_; }
    void advance(std::int64_t dt) noexcept { now_ += dt; }

private:
    std::int64_t now_ = 1000;
};

class MockLinkTransport final : public nexus::core::link::DatagramTransport {
public:
    nexus::core::link::Status send(const nexus::core::link::Endpoint& to, const std::uint8_t* data,
                                   std::size_t size) override {
        if (tx_.size() < 64) {
            tx_.push_back({to, std::vector<std::uint8_t>(data, data + size)});
        }
        return {};
    }

    nexus::core::link::Status receive(nexus::core::link::Endpoint& from, std::vector<std::uint8_t>& out_packet,
                                      bool& got) override {
        if (rx_.empty()) {
            got = false;
            return {};
        }
        from = rx_.front().first;
        out_packet = std::move(rx_.front().second);
        rx_.pop_front();
        got = true;
        return {};
    }

    void push_rx(const nexus::core::link::Endpoint& from, std::vector<std::uint8_t> pkt) {
        if (rx_.size() < 64) rx_.push_back({from, std::move(pkt)});
    }

private:
    std::deque<std::pair<nexus::core::link::Endpoint, std::vector<std::uint8_t>>> rx_;
    std::deque<std::pair<nexus::core::link::Endpoint, std::vector<std::uint8_t>>> tx_;
};

struct CachedLinkCiphers {
    nexus::core::link::Aes256OcbCipher raw;
    nexus::core::link::Aes256OcbCipher rx_c;
    nexus::core::link::Aes256OcbCipher rx_s;
    nexus::core::link::Aes256OcbCipher tx_c_dir0;
    nexus::core::link::Aes256OcbCipher tx_c_dir1;
    std::uint64_t seq0 = std::uint64_t{1} << link::kCounterBits;  // epoch 1 (link.h's layout): epoch 0 is at the floor
    std::uint64_t seq1 = std::uint64_t{1} << link::kCounterBits;
    bool ready = false;

    void ensure_init() {
        if (ready) return;
        const std::vector<std::uint8_t> key(nexus::core::link::kAes256KeyBytes, 0x4Au);
        FUZZ_CHECK(nexus::core::link::Aes256OcbCipher::create(key, raw).ok());
        FUZZ_CHECK(nexus::core::link::Aes256OcbCipher::create(key, rx_c).ok());
        FUZZ_CHECK(nexus::core::link::Aes256OcbCipher::create(key, rx_s).ok());
        FUZZ_CHECK(nexus::core::link::Aes256OcbCipher::create(key, tx_c_dir0).ok());
        FUZZ_CHECK(nexus::core::link::Aes256OcbCipher::create(key, tx_c_dir1).ok());
        ready = true;
    }
};

inline CachedLinkCiphers& cached_link_ciphers() {
    thread_local CachedLinkCiphers c;
    c.ensure_init();
    return c;
}

inline void fuzz_link_packet_one(const std::uint8_t* data, std::size_t size) {
    using namespace nexus::core::link;

    // 1. Raw deserializers & fragment parser directly on raw bytes.
    {
        WireInstruction inst;
        if (decode_instruction(data, size, inst).ok()) {
            std::vector<std::uint8_t> re;
            (void)encode_instruction(inst, re);
            WireDiff diff;
            (void)decode_diff(inst.diff.data(), inst.diff.size(), diff);
        }
        WireDiff diff;
        if (decode_diff(data, size, diff).ok()) {
            std::vector<std::uint8_t> re;
            (void)encode_diff(diff, re);
        }
        DecodedFragment frag;
        if (parse_fragment_frame(data, size, frag).ok()) {
            FragmentAssembly fa;
            bool complete = false;
            std::vector<std::uint8_t> msg;
            (void)fa.feed(frag, complete, msg);
        }
    }

    // 2. CRC-32C fixed form-1 payloads to penetrate past schema_integrity_holds into Link.schema fields.
    if (size >= 5 && size <= kMaxInstructionBytes) {
        std::vector<std::uint8_t> patched = make_crc_patched_table(data, size);
        WireInstruction inst;
        if (decode_instruction(patched.data(), patched.size(), inst).ok()) {
            WireDiff d;
            (void)decode_diff(inst.diff.data(), inst.diff.size(), d);
            if (inst.diff.size() >= 5) {
                auto pd = make_crc_patched_table(inst.diff.data(), inst.diff.size());
                (void)decode_diff(pd.data(), pd.size(), d);
            }
        }
        WireDiff diff;
        (void)decode_diff(patched.data(), patched.size(), diff);
    }

    CachedLinkCiphers& ciphers = cached_link_ciphers();

    // 3. Direct AEAD open on mutated raw packet.
    {
        std::uint64_t dseq = 0;
        std::vector<std::uint8_t> pt;
        (void)ciphers.raw.open(data, size, dseq, pt);
    }

    if (size < 4 || (data[0] & 3u) != 3u) return;
    ByteReader r(data, size);
    const std::uint8_t flags = r.u8();
    const Role role = (flags & 1u) ? Role::server : Role::client;
    const std::uint64_t peer_dir_bit = (role == Role::client) ? (std::uint64_t{1} << 63) : 0ULL;

    MemoryEpochStore epochs;
    SessionOptions opts;
    opts.epochs = &epochs;
    opts.role = role;
    opts.peer = {"127.0.0.1", 40001};
    opts.max_fragment_payload = 128u + (r.u8() % 972u);
    opts.max_diff_bytes = 64u + (r.u8() % 2048u);
    opts.rx_window_bytes = 256u + (static_cast<std::size_t>(r.u8()) * 64u);
    opts.tx_queue_limit = 4096u;

    Aes256OcbCipher& rx_cipher = (role == Role::client) ? ciphers.rx_c : ciphers.rx_s;
    Aes256OcbCipher& tx_cipher = (peer_dir_bit != 0) ? ciphers.tx_c_dir1 : ciphers.tx_c_dir0;
    std::uint64_t& tx_seq = (peer_dir_bit != 0) ? ciphers.seq1 : ciphers.seq0;
    if (tx_seq > (std::uint64_t{1} << 60)) tx_seq = std::uint64_t{1} << kCounterBits;  // unreachable in practice

    MockLinkClock clock;
    MockLinkTransport transport;
    Session session(opts, rx_cipher, transport, clock);
    FragmentAssembly direct_assembly;

    std::uint64_t tx_frag_id = 1;
    std::vector<ChannelId> local_channels;

    for (int step = 0; step < 3 && !r.empty(); ++step) {
        const std::uint8_t op = r.u8();
        const Endpoint ep{(op & 0x80u) ? "127.0.0.2" : "127.0.0.1",
                          static_cast<std::uint16_t>(40001u + ((op >> 4) & 3u))};
        const std::size_t chunk_len = std::min<std::size_t>(r.remaining(), 16u + (r.u16(0) % 1024u));
        std::vector<std::uint8_t> chunk = r.take_bytes(chunk_len);

        const std::uint8_t mode = op % 6u;
        if (mode == 0) {
            transport.push_rx(ep, std::move(chunk));
        } else if (mode == 1) {
            std::vector<std::uint8_t> frame;
            if (chunk.size() >= kTimingBytes + kFragmentHeaderBytes) {
                frame = std::move(chunk);
            } else {
                frame.resize(kTimingBytes + kFragmentHeaderBytes + chunk.size());
                put_u16_be(frame.data(), static_cast<std::uint16_t>(clock.now_ms() & 0xFFFF));
                put_u16_be(frame.data() + 2, 1);
                put_u64_be(frame.data() + 4, tx_frag_id++);
                const std::uint16_t fnum = static_cast<std::uint16_t>(op & 0x0Fu);
                const std::uint16_t fbit = (op & 0x20u) ? 0x8000u : 0u;
                put_u16_be(frame.data() + 12, static_cast<std::uint16_t>(fbit | fnum));
                if (!chunk.empty()) {
                    std::memcpy(frame.data() + kTimingBytes + kFragmentHeaderBytes, chunk.data(), chunk.size());
                }
            }
            const std::uint64_t seq_delta = (op & 0x40u) ? (1u + (op & 7u)) : 1u;
            tx_seq += seq_delta;
            std::vector<std::uint8_t> sealed;
            if (tx_cipher.seal(peer_dir_bit | tx_seq, frame.data(), frame.size(), sealed).ok()) {
                transport.push_rx(ep, sealed);
                if (op & 0x10u) transport.push_rx(ep, std::move(sealed));
            }
        } else if (mode == 2 || mode == 3) {
            ByteReader cr(chunk.data(), chunk.size());
            WireInstruction inst;
            inst.protocol_version = (mode == 2 || cr.u8() != 0) ? kProtocolVersion : cr.u32();
            inst.old_num = cr.u32();
            inst.new_num = cr.u32();
            inst.ack_num = cr.u32();
            inst.throwaway_num = cr.u32();

            if (mode == 3) {
                WireDiff diff;
                const std::size_t n_ops = 1u + (cr.u8() % 4u);
                for (std::size_t i = 0; i < n_ops && !cr.empty(); ++i) {
                    const std::uint8_t sub = cr.u8() % 4u;
                    const ChannelId cid = 1u + (cr.u8() % 6u);
                    if (sub == 0) {
                        diff.opens.push_back({cid, "ch" + std::to_string(cid)});
                    } else if (sub == 1) {
                        const std::uint64_t off = cr.u16();
                        auto payload = cr.take_bytes(std::min<std::size_t>(cr.remaining(), 256u));
                        diff.chunks.push_back({cid, off, std::move(payload)});
                    } else if (sub == 2) {
                        diff.closes.push_back({cid, cr.u16()});
                    } else {
                        diff.acks.push_back({cid, cr.u16(), static_cast<std::uint32_t>(cr.u16())});
                    }
                }
                (void)encode_diff(diff, inst.diff);
            } else {
                auto raw_diff = cr.take_bytes(cr.remaining());
                inst.diff = (raw_diff.size() >= 5 && (op & 0x08u)) ? make_crc_patched_table(raw_diff.data(), raw_diff.size())
                                                                    : std::move(raw_diff);
            }

            std::vector<std::uint8_t> encoded_inst;
            if (encode_instruction(inst, encoded_inst).ok()) {
                std::vector<std::vector<std::uint8_t>> frames;
                const std::size_t frag_sz = (op & 0x08u) ? 128u : kDefaultMaxFragmentPayload;
                if (slice_fragments(tx_frag_id++, static_cast<std::uint16_t>(clock.now_ms() & 0xFFFF), 1,
                                    encoded_inst, frag_sz, frames).ok()) {
                    const std::size_t max_f = std::min<std::size_t>(frames.size(), 3u);
                    for (std::size_t fi = 0; fi < max_f; ++fi) {
                        const std::size_t idx = (op & 0x10u) ? (max_f - 1 - fi) : fi;
                        std::vector<std::uint8_t> sealed;
                        if (tx_cipher.seal(peer_dir_bit | (++tx_seq), frames[idx].data(), frames[idx].size(), sealed).ok()) {
                            transport.push_rx(ep, std::move(sealed));
                        }
                    }
                }
            }
        } else if (mode == 4) {
            ByteReader fr(chunk.data(), chunk.size());
            DecodedFragment df;
            df.fragment_id = fr.u8() % 12u;
            df.fragment_num = fr.u16() % 2200u;
            df.final = (fr.u8() & 1u) != 0;
            auto rem = fr.take_bytes(fr.remaining());
            df.payload = rem.data();
            df.payload_len = rem.size();
            bool comp = false;
            std::vector<std::uint8_t> out;
            (void)direct_assembly.feed(df, comp, out);
        } else {
            if (local_channels.size() < 4 && (op & 0x08u)) {
                ChannelId cid = 0;
                if (session.open_channel("fuzz-" + std::to_string(step), cid).ok()) {
                    local_channels.push_back(cid);
                }
            }
            if (!local_channels.empty()) {
                const ChannelId cid = local_channels[op % local_channels.size()];
                (void)session.write_channel(cid, chunk.data(), std::min<std::size_t>(chunk.size(), 256u));
                std::uint8_t rbuf[256];
                std::size_t got = 0;
                (void)session.read_channel(cid, rbuf, sizeof(rbuf), got);
                if ((op & 0x60u) == 0x60u) (void)session.close_channel(cid);
            }
            clock.advance(1u + (static_cast<std::int64_t>(op) * 50));
        }

        (void)session.tick();
        for (ChannelId cid : session.channels()) {
            ChannelStatus st;
            if (session.channel_status(cid, st)) {
                FUZZ_CHECK(st.readable_bytes <= opts.rx_window_bytes);
                FUZZ_CHECK(st.tx_pending_bytes <= opts.tx_queue_limit);
            }
            if (st.readable_bytes > 0) {
                std::string tmp;
                (void)session.read_channel_string(cid, 512u, tmp);
            }
        }
    }
}

}  // namespace nexus::core::fuzz
