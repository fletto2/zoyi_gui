// DMX512 decoder on synthetic signals built from ANSI E1.11 timing
// (tests/check.h: Signal, digital()).
#include "check.h"
#include "core/decode_dmx.h"

#include <string>
#include <vector>

using namespace dec;

namespace {

struct DmxGen {
    Signal s;
    double bit = 4e-6; // 250 kbit/s
    void mark(double us) { s.hold(true, us * 1e-6); }
    void brk(double us = 176.0, double mab = 12.0)
    {
        s.hold(false, us * 1e-6);
        s.hold(true, mab * 1e-6);
    }
    // One slot: start bit, 8 data bits LSB first, 2 stop bits.
    void slot(uint8_t v, bool stopLow = false)
    {
        s.hold(false, bit);
        for (int k = 0; k < 8; ++k)
            s.hold((v >> k) & 1, bit);
        s.hold(!stopLow, bit);
        s.hold(true, bit);
    }
    void packet(uint8_t sc, const std::vector<uint8_t> &d, double breakUs = 176.0, double mabUs = 12.0)
    {
        brk(breakUs, mabUs);
        slot(sc);
        for (uint8_t v : d)
            slot(v);
    }
};

std::vector<uint8_t> payloadOf(const Result &r, const Event &e)
{
    const uint8_t *p = r.payload(e);
    return p ? std::vector<uint8_t>(p, p + e.count) : std::vector<uint8_t>();
}

const double kDt = 1.0 / 3.3e6; // 13.2 samples a bit

} // namespace

TEST(dmx_packet)
{
    DmxGen g;
    g.mark(50);
    std::vector<uint8_t> d;
    for (int i = 0; i < 24; ++i)
        d.push_back(uint8_t(i * 11));
    d[16] = 0xFF;
    g.packet(0x00, d);
    g.mark(20);
    g.packet(0x00, {0x01, 0x02});
    g.mark(200); // the line rests: the last packet is complete
    Result r;
    decodeDmx(digital(g.s, kDt), kDt, DmxOptions{}, r);
    CHECK_EQ(r.events.size(), 3 + 24 + 3 + 2);
    CHECK(r.notes.empty());
    if (r.events.size() != 32)
        return;
    CHECK(r.events[0].kind == dmx::Break);
    CHECK(r.events[0].value >= 175 && r.events[0].value <= 177);
    CHECK(r.events[1].kind == dmx::Mab);
    CHECK(r.events[1].value >= 11 && r.events[1].value <= 13);
    const Event &p = r.events[2];
    CHECK(p.kind == dmx::Packet);
    CHECK_EQ(p.value, 0x00);
    CHECK_EQ(p.aux, 24);
    CHECK(payloadOf(r, p) == d);
    CHECK_EQ(p.flags, 0);
    CHECK_EQ(p.end, r.events[26].end);
    CHECK(r.textOf(p).data == "SC 0x00 24 slots");
    CHECK(r.textOf(p).label == "SC 00");
    for (int i = 0; i < 24; ++i) {
        const Event &s = r.events[size_t(3 + i)];
        CHECK(s.kind == dmx::Slot);
        CHECK_EQ(s.aux, i + 1);
        CHECK_EQ(s.value, d[size_t(i)]);
        CHECK_EQ(s.flags, 0);
    }
    CHECK(r.textOf(r.events[19]).data == "Slot 17 = 0xFF (255)");
    CHECK(r.textOf(r.events[19]).label == "17:FF");
    CHECK(r.textOf(r.events[19]).label.size() <= 10);
    CHECK_EQ(r.events[29].aux, 2);
    CHECK_EQ(r.events[29].flags, 0);
    for (size_t i = 1; i < r.events.size(); ++i)
        CHECK(r.events[i].start >= r.events[i - 1].start);
}

TEST(dmx_two_full_packets)
{
    DmxGen g;
    g.mark(30);
    std::vector<uint8_t> a(512), b(512);
    for (int i = 0; i < 512; ++i) {
        a[size_t(i)] = uint8_t(i);
        b[size_t(i)] = uint8_t(255 - i * 3);
    }
    g.packet(0x00, a);
    g.packet(0x00, b, 92.0, 8.0); // transmitter break minimum, receiver MAB minimum
    g.mark(10); // ends soon after: complete anyway, 512 slots
    Result r;
    decodeDmx(digital(g.s, kDt), kDt, DmxOptions{}, r);
    CHECK_EQ(r.events.size(), 2 * (3 + 512));
    int wrong = 0;
    for (size_t i = 0; i < r.events.size(); ++i)
        wrong += r.events[i].flags != 0;
    CHECK_EQ(wrong, 0);
    if (r.events.size() == 1030) {
        CHECK(payloadOf(r, r.events[2]) == a);
        CHECK(payloadOf(r, r.events[517]) == b);
        CHECK_EQ(r.events[517].aux, 512);
        CHECK_EQ(r.events[1029].aux, 512);
        CHECK_EQ(r.events[1029].value, b[511]);
        int bad = 0;
        for (int i = 0; i < 512; ++i)
            bad += r.events[size_t(518 + i)].value != b[size_t(i)] || r.events[size_t(518 + i)].aux != uint32_t(i + 1);
        CHECK_EQ(bad, 0);
    }
}

TEST(dmx_break_and_mab_timing)
{
    DmxGen g;
    g.mark(20);
    g.packet(0x00, {1}, 80.0, 12.0); // break under 88 us
    g.packet(0x00, {2}, 88.0, 12.0); // receiver minimum: accepted
    g.packet(0x00, {3}, 92.0, 6.0);  // MAB under 8 us
    g.packet(0x00, {4}, 92.0, 8.0);  // MAB at the minimum
    g.packet(0x00, {5}, 60.0, 4.0);  // both short
    g.mark(200);
    for (bool checkTiming : {true, false}) {
        DmxOptions o;
        o.checkTiming = checkTiming;
        Result r;
        decodeDmx(digital(g.s, kDt), kDt, o, r);
        CHECK_EQ(r.events.size(), 5 * 4);
        if (r.events.size() != 20)
            continue;
        const uint16_t T = checkTiming ? TimingError : 0;
        const uint16_t brk[] = {T, 0, 0, 0, T}, mab[] = {0, 0, T, 0, T};
        for (int k = 0; k < 5; ++k) {
            CHECK_EQ(r.events[size_t(4 * k)].flags, brk[k]);
            CHECK_EQ(r.events[size_t(4 * k + 1)].flags, mab[k]);
            CHECK_EQ(r.events[size_t(4 * k + 3)].value, k + 1);
        }
    }
}

TEST(dmx_errors_and_start_codes)
{
    DmxGen g;
    g.mark(20);
    g.brk();
    g.slot(0xCC); // RDM
    g.slot(0x01);
    g.slot(0x02, true); // stop bit low
    g.mark(8);
    g.slot(0x03);
    g.mark(20);
    std::vector<uint8_t> big(514, 0x80); // over 512 slots
    g.packet(0x17, big);
    g.mark(200);
    Result r;
    decodeDmx(digital(g.s, kDt), kDt, DmxOptions{}, r);
    CHECK_EQ(r.events.size(), 3 + 3 + 3 + 514);
    if (r.events.size() != 523)
        return;
    CHECK_EQ(r.events[2].value, 0xCC);
    CHECK(r.textOf(r.events[2]).data == "SC 0xCC 3 slots (RDM)");
    CHECK_EQ(r.events[2].flags, FramingError);
    CHECK_EQ(r.events[3].flags, 0);
    CHECK_EQ(r.events[4].flags, FramingError);
    CHECK_EQ(r.events[4].value, 0x02);
    CHECK_EQ(r.events[5].flags, 0);
    CHECK_EQ(r.events[5].aux, 3);
    CHECK_EQ(r.events[8].value, 0x17);
    CHECK_EQ(r.events[8].aux, 514);
    CHECK_EQ(r.events[8].flags, FramingError);
    CHECK_EQ(r.events[9 + 511].flags, 0);  // slot 512
    CHECK_EQ(r.events[9 + 512].flags, FramingError); // slot 513
    CHECK_EQ(r.events[9 + 512].aux, 513);
}

TEST(dmx_partial_and_mid_packet_record)
{
    DmxGen g;
    g.mark(20);
    std::vector<uint8_t> d(40);
    for (int i = 0; i < 40; ++i)
        d[size_t(i)] = uint8_t(0x40 + i);
    g.packet(0x00, d); // starts at 20 us; break 176, MAB 12, then 41 slots of 44 us
    g.mark(10);
    g.packet(0x00, d); // starts at 20 + 188 + 1804 + 10 = 2022 us
    g.mark(200);
    const auto v = g.s.sample(kDt);
    auto cut = [&](double fromUs, double toUs) {
        const size_t a = size_t(fromUs * 1e-6 / kDt), b = size_t(toUs * 1e-6 / kDt);
        return digitize(v.data() + a, b - a, 1.65f, 0.2f);
    };
    // Starts in the middle of packet 1's slots: skipped with a note.
    {
        Result r;
        decodeDmx(cut(1000, g.s.t * 1e6), kDt, DmxOptions{}, r);
        CHECK_EQ(r.events.size(), 3 + 40);
        if (r.events.size() == 43) {
            CHECK(r.events[0].kind == dmx::Break);
            CHECK_EQ(r.events[0].flags, 0);
            CHECK_EQ(r.events[2].flags, 0);
            CHECK_EQ(r.events[3].aux, 1);
        }
        CHECK_EQ(r.notes.size(), 1);
    }
    // Starts inside packet 2's break: Partial break (no timing check), then
    // the whole packet.
    {
        Result r;
        decodeDmx(cut(2022 + 100, g.s.t * 1e6), kDt, DmxOptions{}, r);
        CHECK_EQ(r.events.size(), 3 + 40);
        if (r.events.size() == 43) {
            CHECK_EQ(r.events[0].flags, Partial);
            CHECK_EQ(r.events[0].start, 0);
            CHECK(payloadOf(r, r.events[2]) == d);
        }
        CHECK(r.notes.empty());
    }
    // Ends inside packet 2's 11th slot (start code + 10 slots + half a slot).
    {
        Result r;
        decodeDmx(cut(0, 2022 + 188 + 44 * 11 + 22), kDt, DmxOptions{}, r);
        CHECK_EQ(r.events.size(), 43 + 3 + 11);
        if (r.events.size() == 57) {
            CHECK_EQ(r.events[2].flags, 0);
            const Event &p = r.events[45];
            CHECK_EQ(p.flags, Partial);
            CHECK_EQ(p.aux, 10);
            CHECK_EQ(r.events[56].flags, Partial);
            CHECK_EQ(r.events[56].aux, 11);
        }
    }
    // Ends just after a slot, with no break or rest after it: Partial.
    {
        Result r;
        decodeDmx(cut(0, 2022 + 188 + 44 * 11 + 2), kDt, DmxOptions{}, r);
        CHECK_EQ(r.events.size(), 43 + 3 + 10);
        if (r.events.size() == 56) {
            CHECK_EQ(r.events[45].flags, Partial);
            CHECK_EQ(r.events[45].aux, 10);
            CHECK_EQ(r.events[55].flags, 0);
        }
    }
    // Ends inside a break, and inside a MAB.
    {
        Result r;
        decodeDmx(cut(0, 2022 + 100), kDt, DmxOptions{}, r);
        CHECK_EQ(r.events.size(), 44);
        if (r.events.size() == 44) {
            CHECK(r.events[43].kind == dmx::Break);
            CHECK_EQ(r.events[43].flags, Partial);
            CHECK_EQ(r.events[2].flags, 0); // packet 1 ended by the break
        }
        Result m;
        decodeDmx(cut(0, 2022 + 182), kDt, DmxOptions{}, m);
        CHECK_EQ(m.events.size(), 45);
        if (m.events.size() == 45) {
            CHECK(m.events[44].kind == dmx::Mab);
            CHECK_EQ(m.events[44].flags, Partial);
        }
    }
}

TEST(dmx_sample_rate_notes)
{
    DmxGen g;
    g.mark(20);
    g.packet(0x00, {0x10, 0x20});
    g.mark(200);
    Result r3;
    const double dt3 = 1.0 / 875e3; // 3.5 samples a bit
    decodeDmx(digital(g.s, dt3), dt3, DmxOptions{}, r3);
    CHECK_EQ(r3.notes.size(), 1);
    CHECK_EQ(r3.events.size(), 5);
    Result r1;
    const double dt1 = 1.0 / 400e3; // 1.6 samples a bit
    decodeDmx(digital(g.s, dt1), dt1, DmxOptions{}, r1);
    CHECK_EQ(r1.events.size(), 0);
    CHECK_EQ(r1.notes.size(), 1);
    // A different rate through the override.
    DmxGen h;
    h.bit = 1.0 / 125000;
    h.mark(40);
    h.packet(0x00, {0x5A}, 300.0, 24.0);
    h.mark(400);
    DmxOptions o;
    o.baud = 125000;
    Result r;
    decodeDmx(digital(h.s, kDt), kDt, o, r);
    CHECK_EQ(r.events.size(), 4);
    if (r.events.size() == 4)
        CHECK_EQ(r.events[3].value, 0x5A);
}

TEST(dmx_misaligned_start_keeps_next_break)
{
    // The record starts at every few us across the last slots of a packet,
    // with and without a mark before the next break: whatever the first
    // characters read as, the break and the next packet come out whole.
    std::vector<uint8_t> d(30);
    for (int i = 0; i < 30; ++i)
        d[size_t(i)] = uint8_t(i & 1 ? 0x00 : 0xFE - i);
    int bad = 0, runs = 0;
    for (double mbb : {0.0, 20.0}) {
        DmxGen g;
        g.mark(20);
        g.packet(0x00, d); // 20 + 188 + 31 x 44 = 1572 us
        g.mark(mbb);
        const double next = 1572 + mbb;
        g.packet(0x00, d);
        g.mark(200);
        const auto v = g.s.sample(kDt);
        for (double from = next - 3 * 44; from < next + 10; from += 1.7) {
            const size_t a = size_t(from * 1e-6 / kDt);
            Result r;
            decodeDmx(digitize(v.data() + a, v.size() - a, 1.65f, 0.2f), kDt, DmxOptions{}, r);
            ++runs;
            const bool ok = r.events.size() == 3 + 30 && r.events[0].kind == dmx::Break &&
                            (r.events[0].flags & ~Partial) == 0 && r.events[2].kind == dmx::Packet &&
                            r.events[2].flags == 0 && payloadOf(r, r.events[2]) == d;
            if (!ok) {
                ++bad;
                std::printf("  mbb %.0f from %.1f us: %zu events\n", mbb, from, r.events.size());
            }
        }
    }
    CHECK(runs > 100);
    CHECK_EQ(bad, 0);
}

TEST(dmx_realigned_slots_ambiguous)
{
    // A slot sent without its stop bits runs into the next one: the slot
    // reader re-aligns after the framing error and the slots read from there
    // on are marked Ambiguous (their numbers may be off), as is the packet.
    DmxGen g;
    g.mark(20);
    g.brk();
    g.slot(0x00);
    for (int i = 0; i < 5; ++i)
        g.slot(0x55);
    g.s.hold(false, g.bit); // start bit, then 0x12 and no stop bits
    for (int k = 0; k < 8; ++k)
        g.s.hold((0x12 >> k) & 1, g.bit);
    for (int i = 0; i < 20; ++i)
        g.slot(0x5A);
    g.mark(200);
    Result r;
    decodeDmx(digital(g.s, kDt), kDt, DmxOptions{}, r);
    int amb = 0, framing = 0;
    for (size_t i = 3; i < r.events.size(); ++i) {
        amb += (r.events[i].flags & Ambiguous) != 0;
        framing += (r.events[i].flags & FramingError) != 0;
    }
    CHECK(r.events.size() > 20);
    CHECK_EQ(amb, 1);
    CHECK(framing >= 1);
    if (r.events.size() > 2)
        CHECK_EQ(r.events[2].flags & (Ambiguous | FramingError), Ambiguous | FramingError);
    for (size_t i = 0; i + 1 < r.events.size(); ++i)
        CHECK(r.events[i].kind != dmx::Slot || r.events[i].aux <= 512);
}

TEST(dmx_break_found_whatever_the_slots_read)
{
    // Breaks come from the line, not from the slot reader. The record starts
    // at every 0.9 us across the last slots of a packet of arbitrary data,
    // with no mark or a short one before the next break: a character read
    // from a data bit's falling edge runs into the break, and the break and
    // the two packets after it must still come out whole. (A slot reader
    // that also found the breaks lost about 1 record in 20 here.)
    int bad = 0, runs = 0;
    for (double mbb : {0.0, 4.0, 20.0}) {
        for (uint32_t seed = 1; seed <= 4; ++seed) {
            uint32_t x = seed * 2654435761u;
            auto next = [&]() {
                x = x * 1664525u + 1013904223u;
                return uint8_t(x >> 24);
            };
            std::vector<std::vector<uint8_t>> d(3);
            DmxGen g;
            g.mark(50);
            double second = 0.0;
            for (int p = 0; p < 3; ++p) {
                for (int i = 0; i < 11; ++i)
                    d[size_t(p)].push_back(next());
                if (p == 1)
                    second = g.s.t * 1e6;
                g.packet(0x00, d[size_t(p)]);
                g.mark(mbb);
            }
            g.mark(300);
            const auto v = g.s.sample(kDt);
            for (double from = second - 3 * 44; from < second - 1; from += 0.9) {
                const size_t a = size_t(from * 1e-6 / kDt);
                Result r;
                decodeDmx(digitize(v.data() + a, v.size() - a, 1.65f, 0.2f), kDt, DmxOptions{}, r);
                ++runs;
                std::vector<const Event *> packets;
                int breaks = 0;
                for (const Event &e : r.events) {
                    breaks += e.kind == dmx::Break;
                    if (e.kind == dmx::Packet)
                        packets.push_back(&e);
                }
                const bool ok = breaks == 2 && packets.size() == 2 && packets[0]->flags == 0 &&
                                packets[1]->flags == 0 && payloadOf(r, *packets[0]) == d[1] &&
                                payloadOf(r, *packets[1]) == d[2];
                if (!ok && ++bad <= 3)
                    std::printf("  mbb %.0f seed %u from %.1f us: %d breaks, %zu packets\n", mbb, unsigned(seed),
                                from, breaks, packets.size());
            }
        }
    }
    CHECK(runs > 1000);
    CHECK_EQ(bad, 0);
}

TEST(dmx_second_stop_bit_and_slot_cut_by_break)
{
    DmxGen g;
    // A slot with its second stop bit low: a framing error on that slot.
    g.mark(50);
    g.brk();
    g.slot(0x00);
    g.slot(0x11);
    g.s.hold(false, g.bit); // slot 2 = 0xFF: start bit,
    g.s.hold(true, 9 * g.bit); // 8 data bits and the first stop bit,
    g.s.hold(false, g.bit);    // the second stop bit low,
    g.mark(100);               // then the line rests
    // A slot cut by the next break after 5 bits: a framing error too, and
    // not Partial (the record goes on); the break itself is whole.
    g.brk();
    g.slot(0x00);
    g.slot(0x22);
    g.s.hold(false, g.bit); // start bit
    g.s.hold(true, 4 * g.bit);
    g.brk();
    g.slot(0x00);
    g.slot(0x33);
    g.mark(200);
    Result r;
    decodeDmx(digital(g.s, kDt), kDt, DmxOptions{}, r);
    std::vector<const Event *> packets, slots;
    int breaks = 0;
    for (const Event &e : r.events) {
        breaks += e.kind == dmx::Break && e.flags == 0;
        if (e.kind == dmx::Packet)
            packets.push_back(&e);
        if (e.kind == dmx::Slot)
            slots.push_back(&e);
    }
    CHECK_EQ(breaks, 3);
    CHECK_EQ(packets.size(), 3);
    CHECK(slots.size() >= 5);
    if (packets.size() != 3 || slots.size() < 5)
        return;
    CHECK_EQ(slots[0]->flags, 0);
    CHECK_EQ(slots[1]->value, 0xFF);
    CHECK_EQ(slots[1]->flags, FramingError);
    CHECK_EQ(packets[0]->flags & FramingError, FramingError);
    CHECK_EQ(slots[slots.size() - 3]->value, 0x22);
    CHECK_EQ(slots[slots.size() - 3]->flags, 0);
    const Event &cut = *slots[slots.size() - 2];
    CHECK_EQ(cut.flags, FramingError);
    CHECK(cut.bits < 8);
    CHECK_EQ(packets[1]->flags, FramingError);
    CHECK_EQ(packets[1]->aux, 1); // the cut slot is not in the payload
    CHECK(payloadOf(r, *packets[1]) == std::vector<uint8_t>{0x22});
    CHECK_EQ(packets[2]->flags, 0);
    CHECK(payloadOf(r, *packets[2]) == std::vector<uint8_t>{0x33});
}

TEST(dmx_mark_after_break_of_a_second)
{
    // E1.11: a mark after break of 1 s or more is out of limits; just under
    // is not. 1 MS/s (4 samples a bit) keeps the record small.
    const double dt = 1e-6;
    for (double mabUs : {990e3, 1001e3}) {
        DmxGen g;
        g.mark(100);
        g.brk(176.0, mabUs);
        g.slot(0x00);
        g.slot(0x42);
        g.mark(300);
        Result r;
        decodeDmx(digital(g.s, dt), dt, DmxOptions{}, r);
        CHECK_EQ(r.events.size(), 4);
        if (r.events.size() != 4)
            continue;
        CHECK(r.events[1].kind == dmx::Mab);
        CHECK_EQ(r.events[1].flags, mabUs > 1e6 ? TimingError : 0);
        CHECK_EQ(r.events[3].value, 0x42);
        CHECK_EQ(r.events[2].flags, 0);
    }
}
