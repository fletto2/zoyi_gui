// IR remote decoder (core/decode_ir.cpp), NEC and RC-5, on a synthetic receiver
// output: idle high, low during a burst. Most cases build the line in whole
// samples, 1 MS/s (a sample a microsecond), so pulse widths sit exactly on the
// windows under test. A NEC frame here is a 9 ms leader burst, 4.5 ms of
// space, 32 bits of a 560 us burst and a distance of 1125 us (0) or 2250 us
// (1), and a 560 us tail.
#include "check.h"
#include "core/decode_ir.h"

#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

using namespace dec;

namespace {
constexpr uint16_t Problems = ErrorFlags | NotChecked | Note | Partial;
// TI SLAA644B, Figure 13: the example frame's 32 bits as sent, each byte LSB first: A8 57 6D 92.
const char TiBits[] = "00010101111010101011011001001001";
// Vishay 80071: "the transmission of the address word ... is performed by sending the bits".
const char VishayBits[] = "00110111110010000001101011100101";
// TI SLAA644B, Figure 20: S1 S2 T, address MSB first, command MSB first.
const char TiRc5[] = "11010011101110";

struct Wave {
    std::vector<uint8_t> levels;
    uint32_t unit = 1; // microseconds a sample
    void hold(int level, uint32_t us) { levels.insert(levels.end(), us / unit, uint8_t(level)); }
    void burst(uint32_t us = 560) { hold(0, us); }
    void space(uint32_t us) { hold(1, us); }
    void bit(int value, uint32_t burstUs = 560)
    {
        burst(burstUs);
        space((value ? 2250u : 1125u) - burstUs);
    }
    void leader(uint32_t burstUs = 9000, uint32_t spaceUs = 4500)
    {
        burst(burstUs);
        space(spaceUs);
    }
    void bits(const char *sent)
    {
        for (const char *c = sent; *c; ++c)
            bit(*c == '1');
    }
    void bytes(std::initializer_list<uint8_t> values)
    {
        for (const uint8_t v : values)
            for (unsigned i = 0; i < 8; ++i)
                bit((v >> i) & 1);
    }
    void frame(std::initializer_list<uint8_t> values)
    {
        leader();
        bytes(values);
        burst();
    }
    void repeat()
    {
        leader(9000, 2250);
        burst();
    }
    // RC-5 (TI SLAA644B, Figure 19): a 1 is 889 us of space then a burst, a 0 a
    // burst then space. `half` stretches every half bit (us); `sent` MSB first.
    void rc5(const char *sent, uint32_t half = 889)
    {
        for (const char *c = sent; *c; ++c) {
            if (*c == '1') {
                space(half);
                burst(half);
            } else {
                burst(half);
                space(half);
            }
        }
    }
    int64_t points() const { return int64_t(levels.size()); }
    double dt() const { return unit * 1e-6; }
    Line line() const
    {
        std::vector<float> v(levels.size());
        for (size_t i = 0; i < v.size(); ++i)
            v[i] = levels[i] ? 3.3f : 0.0f;
        return digitize(v.data(), v.size(), 1.65f, 0.2f);
    }
};

Result decode(const Wave &w)
{
    Result r;
    decodeIr(w.line(), w.dt(), r);
    return r;
}
// A frame between idle stretches: its one event (a default one when there is
// not exactly one, after a failed check).
Event only(const Result &r)
{
    CHECK_EQ(r.events.size(), 1);
    return r.events.size() == 1 ? r.events[0] : Event{};
}
Wave framed(std::initializer_list<uint8_t> values)
{
    Wave w;
    w.space(20000);
    w.frame(values);
    w.space(20000);
    return w;
}
unsigned necCommand(const Event &e) { return e.value >> 16 & 0xFFu; }
unsigned rc5Command(const Event &e) { return e.value & 0x3Fu; }
bool bytesAre(const Result &r, const Event &e, std::initializer_list<uint8_t> values)
{
    if (e.count != values.size())
        return false;
    const uint8_t *p = r.payload(e);
    for (const uint8_t v : values)
        if (*p++ != v)
            return false;
    return true;
}
} // namespace

TEST(ir_nec_ti_example_frame)
{
    Wave w;
    w.space(20000);
    w.leader();
    w.bits(TiBits);
    w.burst();
    const int64_t end = w.points();
    w.space(20000);
    const Result r = decode(w);
    const Event e = only(r);
    CHECK(e.kind == ir::NecFrame);
    CHECK(bytesAre(r, e, {0xA8, 0x57, 0x6D, 0x92}));
    CHECK_EQ(e.value, 0x926D57A8);
    CHECK_EQ(e.aux, 0xA8);
    CHECK_EQ(necCommand(e), 0x6D);
    CHECK_EQ(e.bits, 32);
    CHECK_EQ(e.check, 0x92);
    CHECK_EQ(e.checkCalc, 0x92);
    CHECK_EQ(e.start, 20000); // the leader's first sample
    CHECK_EQ(e.end, end);     // the end of the tail burst
    CHECK_EQ(e.flags & Problems, 0);
    CHECK(r.notes.empty());
}

// Both inverse pairs hold however the bits are read: this checks the layout,
// TI's figure the bit order.
TEST(ir_nec_vishay_example_bits)
{
    Wave w;
    w.space(20000);
    w.leader();
    w.bits(VishayBits);
    w.burst();
    w.space(20000);
    const Result r = decode(w);
    const Event e = only(r);
    CHECK(bytesAre(r, e, {0xEC, 0x13, 0x58, 0xA7}));
    CHECK_EQ(e.flags & Problems, 0);
}

TEST(ir_nec_frame_then_repeat_frames)
{
    Wave w;
    w.space(20000);
    w.frame({0x00, 0xFF, 0x45, 0xBA});
    w.space(40000);
    w.repeat();
    w.space(96000);
    w.repeat();
    w.space(20000);
    const Result r = decode(w);
    CHECK_EQ(r.events.size(), 3);
    if (r.events.size() != 3)
        return;
    CHECK(r.events[0].kind == ir::NecFrame);
    CHECK_EQ(necCommand(r.events[0]), 0x45);
    for (size_t i = 1; i < 3; ++i) {
        const Event &e = r.events[i];
        CHECK(e.kind == ir::NecRepeat);
        CHECK_EQ(e.count, 0);
        CHECK_EQ(e.end - e.start, 9000 + 2250 + 560);
        CHECK_EQ(e.flags & Problems, 0);
    }
}

TEST(ir_nec_inverse_checks)
{
    const Result bad = decode(framed({0x00, 0xFF, 0x45, 0xBB})); // the command's inverse is wrong
    const Event b = only(bad);
    CHECK(b.flags & CheckError);
    CHECK_EQ(b.flags & Note, 0);
    CHECK_EQ(b.check, 0xBB);
    CHECK_EQ(b.checkCalc, 0xBA);
    CHECK(bad.textOf(b).data.find("cmd inverse BAD") != std::string::npos);
    const Result wide = decode(framed({0x04, 0x10, 0x45, 0xBA})); // a 16-bit address: no error, both bytes shown
    const Event w = only(wide);
    CHECK(w.flags & Note);
    CHECK_EQ(w.flags & ErrorFlags, 0);
    CHECK(bytesAre(wide, w, {0x04, 0x10, 0x45, 0xBA}));
    CHECK_EQ(w.aux, 0x04);
    CHECK_EQ(w.value & 0xFFFF, 0x1004);
    CHECK(wide.textOf(w).data.find("addr 16 bit") != std::string::npos);
}

// The distance decides at 1.6875 ms; 0.84375 ms (1125 us - 25 %) to 2.8125 ms
// (2250 us + 25 %) is a bit.
TEST(ir_nec_bit_distance)
{
    const struct {
        uint32_t distance;
        int one;
        bool timing;
    } cases[] = {{1125, 0, false}, {1680, 0, false}, {1700, 1, false}, {2250, 1, false},
                 {2800, 1, false}, {850, 0, false},  {800, 0, true}};
    for (const auto &c : cases) {
        Wave w;
        w.space(20000);
        w.leader();
        w.bytes({0x00, 0xFF});
        for (unsigned i = 0; i < 16; ++i) { // command and its inverse alike
            w.burst();
            w.space(c.distance - 560);
        }
        w.burst();
        w.space(20000);
        const Result r = decode(w);
        const Event e = only(r);
        CHECK_EQ(e.bits, 32);
        CHECK_EQ(necCommand(e), c.one ? 0xFF : 0x00);
        CHECK_EQ((e.flags & TimingError) != 0, c.timing);
    }
    Wave gap; // 3 ms after the burst that ends bit 20: the frame ends there
    gap.space(20000);
    gap.leader();
    gap.bytes({0x00, 0xFF});
    for (unsigned i = 0; i < 4; ++i)
        gap.bit(1);
    gap.burst();
    gap.space(3000);
    gap.frame({0x01, 0xFE, 0x02, 0xFD});
    gap.space(20000);
    const Result r = decode(gap);
    CHECK_EQ(r.events.size(), 2); // the short frame (its last burst ends bit 20) and the next frame
    if (r.events.size() != 2)
        return;
    CHECK(r.events[0].flags & FramingError);
    CHECK(r.events[0].flags & NotChecked);
    CHECK_EQ(r.events[0].bits, 20);
    CHECK(bytesAre(r, r.events[0], {0x00, 0xFF}));
    CHECK(r.events[1].kind == ir::NecFrame);
    CHECK_EQ(necCommand(r.events[1]), 0x02);
    CHECK_EQ(r.events[1].flags & Problems, 0);
}

TEST(ir_nec_burst_and_leader_windows)
{
    const struct {
        uint32_t burst;
        bool timing;
    } bursts[] = {{280, false}, {1120, false}, {250, true}, {1200, true}};
    for (const auto &c : bursts) {
        Wave w;
        w.space(20000);
        w.leader();
        for (unsigned i = 0; i < 32; ++i) { // the burst under test in every 1 (a 0 is too short for 1200 us)
            const int one = (0xBA45FF00u >> i) & 1;
            w.bit(one, one || c.burst < 1125 ? c.burst : 560);
        }
        w.burst();
        w.space(20000);
        const Result r = decode(w);
        const Event e = only(r);
        CHECK_EQ(necCommand(e), 0x45);
        CHECK_EQ((e.flags & TimingError) != 0, c.timing);
    }
    const struct {
        uint32_t burst, space;
        uint8_t kind;
        bool timing;
    } leaders[] = {{9000, 4500, ir::NecFrame, false}, {7000, 4500, ir::NecFrame, false},
                   {12000, 4500, ir::NecFrame, true}, {9000, 3500, ir::NecFrame, false},
                   {9000, 6000, ir::NecFrame, true},  {9000, 3200, ir::NecRepeat, true}};
    for (const auto &c : leaders) {
        Wave w;
        w.space(20000);
        w.leader(c.burst, c.space);
        if (c.kind == ir::NecFrame)
            w.bytes({0x00, 0xFF, 0x45, 0xBA});
        w.burst();
        w.space(20000);
        const Result r = decode(w);
        const Event e = only(r);
        CHECK_EQ(e.kind, c.kind);
        CHECK_EQ((e.flags & TimingError) != 0, c.timing);
    }
    Wave shortLeader; // 6 ms is no leader: the bursts after it are no frame
    shortLeader.space(20000);
    shortLeader.leader(6000, 4500);
    shortLeader.bytes({0x00, 0xFF, 0x45, 0xBA});
    shortLeader.burst();
    shortLeader.space(20000);
    const Result r = decode(shortLeader);
    CHECK(only(r).kind == ir::Fragment);
}

// A transmitter's LED drive (38 kHz carrier, no receiver module) makes no
// leader: one fragment, no flood of events.
TEST(ir_raw_carrier_is_one_fragment)
{
    Wave w;
    w.space(5000);
    for (unsigned i = 0; i < 760; ++i) { // 20 ms of carrier
        w.burst(13);
        w.space(13);
    }
    w.space(20000);
    w.frame({0x00, 0xFF, 0x45, 0xBA});
    w.space(20000);
    const Result r = decode(w);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() != 2)
        return;
    CHECK(r.events[0].kind == ir::Fragment);
    CHECK(r.events[0].flags & Partial);
    CHECK_EQ(r.events[0].start, 5000);
    CHECK(r.events[1].kind == ir::NecFrame);
    CHECK_EQ(r.events[1].flags & Problems, 0);
}

TEST(ir_record_edges)
{
    Wave cut; // Partial at the record end: it ends after 12 bits, inside a burst
    cut.space(20000);
    cut.leader();
    cut.bytes({0x00});
    for (unsigned i = 0; i < 4; ++i)
        cut.bit(1);
    cut.burst(300);
    Result r = decode(cut);
    Event e = only(r);
    CHECK(e.flags & Partial);
    CHECK_EQ(e.bits, 12);
    CHECK_EQ(e.end, cut.points());
    CHECK(bytesAre(r, e, {0x00}));
    CHECK(r.textOf(e).data == "NEC 12 of 32 bits  00");

    Wave begins; // a record starting mid-frame: low from the first sample, then a whole frame
    begins.burst(400);
    begins.space(20000);
    begins.frame({0x00, 0xFF, 0x45, 0xBA});
    begins.space(20000);
    r = decode(begins);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() == 2) {
        CHECK(r.events[0].kind == ir::Fragment);
        CHECK(r.events[0].flags & Partial);
        CHECK_EQ(r.events[0].start, 0);
        CHECK(r.events[1].kind == ir::NecFrame);
        CHECK_EQ(r.events[1].flags & Problems, 0);
    }

    Wave midBits; // a record starting in a frame's bits: they are one fragment
    midBits.space(700);
    for (unsigned i = 10; i < 32; ++i)
        midBits.bit((0xBA45FF00u >> i) & 1);
    midBits.burst();
    midBits.space(40000);
    midBits.frame({0x00, 0xFF, 0x46, 0xB9});
    midBits.space(20000);
    r = decode(midBits);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() == 2) {
        CHECK(r.events[0].kind == ir::Fragment);
        CHECK(r.events[0].flags & Partial);
        CHECK_EQ(necCommand(r.events[1]), 0x46);
    }

    Wave leader; // the record ends in a leader's space
    leader.space(20000);
    leader.frame({0x00, 0xFF, 0x45, 0xBA});
    leader.space(40000);
    leader.leader(9000, 1000);
    r = decode(leader);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() == 2) {
        CHECK_EQ(r.events[0].flags & Problems, 0);
        CHECK(r.events[1].kind == ir::NecFrame);
        CHECK(r.events[1].flags & Partial);
        CHECK_EQ(r.events[1].count, 0);
        CHECK_EQ(r.events[1].end, leader.points());
    }

    Wave between; // stray bursts between two frames: a FramingError fragment
    between.space(20000);
    between.frame({0x00, 0xFF, 0x45, 0xBA});
    between.space(30000);
    between.burst(500);
    between.space(3000);
    between.burst(500);
    between.space(30000);
    between.frame({0x00, 0xFF, 0x46, 0xB9});
    between.space(20000);
    r = decode(between);
    CHECK_EQ(r.events.size(), 3);
    if (r.events.size() == 3) {
        CHECK(r.events[1].kind == ir::Fragment);
        CHECK(r.events[1].flags & FramingError);
        CHECK_EQ(r.events[1].flags & Partial, 0);
        CHECK_EQ(necCommand(r.events[2]), 0x46);
        CHECK(r.textOf(r.events[1]).data == "bursts between frames");
    }
}

TEST(ir_sample_rate_limits)
{
    Wave slow; // 5 kS/s: 560 us are 2.8 samples
    slow.unit = 200;
    slow.space(20000);
    slow.frame({0x00, 0xFF, 0x45, 0xBA});
    slow.space(20000);
    Result r = decode(slow);
    const Event e = only(r);
    CHECK_EQ(r.notes.size(), 1);
    CHECK_EQ(necCommand(e), 0x45); // on clean edges it still reads

    Wave ok = slow; // 10 kS/s: 5.6 samples, no note
    ok.levels.clear();
    ok.unit = 100;
    ok.space(20000);
    ok.frame({0x00, 0xFF, 0x45, 0xBA});
    ok.space(20000);
    r = decode(ok);
    CHECK_EQ(necCommand(only(r)), 0x45);
    CHECK(r.notes.empty());

    const Line l = ok.line();
    Result exact; // 25000/7 S/s: 2.0 samples exactly, decoded with a note
    decodeIr(l, 7.0 / 25000.0, exact);
    CHECK_EQ(exact.notes.size(), 1);
    if (!exact.notes.empty())
        CHECK(exact.notes[0].find("nothing decoded") == std::string::npos);
    Result under; // 3 kS/s: 1.68 samples, not rounded up to 2: nothing decoded
    decodeIr(l, 1.0 / 3000.0, under);
    CHECK_EQ(under.events.size(), 0);
    CHECK_EQ(under.notes.size(), 1);
    if (!under.notes.empty())
        CHECK(under.notes[0].find("nothing decoded") != std::string::npos);
    Result none;
    decodeIr(l, 0.0, none);
    CHECK_EQ(none.events.size(), 0);
    CHECK(none.protocol == "IR");
}

TEST(ir_text)
{
    Wave w;
    w.space(20000);
    w.frame({0xA8, 0x57, 0x6D, 0x92});
    w.space(40000);
    w.repeat();
    w.space(20000);
    const Result r = decode(w);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() != 2)
        return;
    const Text f = r.textOf(r.events[0]);
    CHECK(f.type == "NEC frame");
    CHECK(f.data == "NEC addr A8 cmd 6D  A8 57 6D 92  addr 8 bit + inverse  cmd + inverse ok");
    CHECK(f.label == "A8:6D");
    const Text p = r.textOf(r.events[1]);
    CHECK(p.type == "NEC repeat");
    CHECK(p.label == "RPT");
}

TEST(ir_rc5_ti_example_frame)
{
    Wave w;
    w.space(20000);
    const int64_t first = w.points();
    w.rc5(TiRc5);
    const int64_t end = w.points(); // the 14th bit is a 0: its second half is space
    w.space(20000);
    const Result r = decode(w);
    const Event e = only(r);
    CHECK(e.kind == ir::Rc5Frame);
    CHECK_EQ(e.aux, 0x13);
    CHECK_EQ(rc5Command(e), 0x2E);
    CHECK_EQ(e.value >> 11 & 1, 0); // toggle
    CHECK_EQ(e.value >> 12 & 1, 1); // S2: not extended
    CHECK_EQ(e.bits, 14);
    CHECK(bytesAre(r, e, {0x13, 0x2E}));
    CHECK_EQ(e.start, first); // S1's start (its first half is idle)
    CHECK_EQ(e.end, end);
    CHECK_EQ(e.flags & Problems, 0);
    const Text t = r.textOf(e);
    CHECK(t.type == "RC-5 frame");
    CHECK(t.data == "RC-5 addr 13 cmd 2E  toggle 0  S2 1");
    CHECK(t.label == "13:2E");
}

TEST(ir_rc5_bits_and_last_bit_one)
{
    Wave w; // toggle 1, address 0x05, command 0x3F: the frame ends in a burst
    w.space(20000);
    w.rc5("11100101111111");
    const int64_t end = w.points();
    w.space(20000);
    w.frame({0x00, 0xFF, 0x45, 0xBA}); // the next edge, not the record's end, closes the RC-5 frame
    w.space(20000);
    Result r = decode(w);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() == 2) {
        const Event &e = r.events[0];
        CHECK_EQ(e.aux, 0x05);
        CHECK_EQ(rc5Command(e), 0x3F);
        CHECK_EQ(e.value >> 11 & 1, 1);
        CHECK_EQ(e.end, end); // the end of the last burst
        CHECK_EQ(e.flags & Problems, 0);
    }
    Wave ext; // S2 = 0: extended RC-5, noted
    ext.space(20000);
    ext.rc5("10000000000000");
    ext.space(20000);
    r = decode(ext);
    const Event x = only(r);
    CHECK(x.kind == ir::Rc5Frame);
    CHECK_EQ(x.value >> 12 & 1, 0);
    CHECK(x.flags & Note);
    CHECK_EQ(x.flags & ErrorFlags, 0);
    CHECK(r.textOf(x).data.find("(extended)") != std::string::npos);
}

// Every half bit 20 % long or short still decodes. At 30 % the frame is a
// fragment, and so is a frame with a single half bit 35 % long: an RC-5 frame
// is shown only when every interval is in its window.
TEST(ir_rc5_timing_windows)
{
    const struct {
        uint32_t half;
        bool frame;
    } cases[] = {{889, true}, {1067, true}, {711, true}, {1156, false}, {622, false}};
    for (const auto &c : cases) {
        Wave w;
        w.space(20000);
        w.rc5(TiRc5, c.half);
        w.space(20000);
        const Result r = decode(w);
        const Event e = only(r);
        CHECK_EQ(e.kind, c.frame ? ir::Rc5Frame : ir::Fragment);
        if (!c.frame)
            continue;
        CHECK_EQ(rc5Command(e), 0x2E);
        CHECK_EQ(e.flags & Problems, 0);
    }
    Wave slow; // 10 kS/s: a half bit is 8.89 samples
    slow.unit = 100;
    slow.space(20000);
    slow.rc5(TiRc5);
    slow.space(20000);
    Result r = decode(slow);
    const Event s = only(r);
    CHECK(s.kind == ir::Rc5Frame);
    CHECK_EQ(rc5Command(s), 0x2E);
    for (const uint32_t extra : {222u, 311u}) { // S1's burst 1111 us (+25 %) and 1200 us (+35 %)
        Wave stretched;
        stretched.space(20000);
        stretched.rc5(TiRc5);
        stretched.levels.insert(stretched.levels.begin() + 20000 + 889, extra, uint8_t(0)); // after S1's idle first half
        stretched.space(20000);
        r = decode(stretched);
        CHECK_EQ(only(r).kind, extra == 222 ? ir::Rc5Frame : ir::Fragment);
    }
}

// A two-half-bit interval: S2's burst runs into the toggle bit's (S2 = 1,
// T = 0), 1.778 ms of low from 22667 us. Within 1.5..2.5 half bits
// (1333..2222 us) it is read; outside it the frame is a fragment.
TEST(ir_rc5_two_half_bit_window)
{
    const struct {
        int change;
        bool frame;
    } cases[] = {{+400, true}, {+500, false}, {-400, true}, {-480, false}};
    for (const auto &c : cases) {
        Wave w;
        w.space(20000);
        w.rc5(TiRc5);
        const auto at = w.levels.begin() + 22667 + 100;
        if (c.change > 0)
            w.levels.insert(at, uint32_t(c.change), uint8_t(0));
        else
            w.levels.erase(at, at + (-c.change));
        w.space(20000);
        const Result r = decode(w);
        const Event e = only(r);
        CHECK_EQ(e.kind, c.frame ? ir::Rc5Frame : ir::Fragment);
        if (c.frame)
            CHECK_EQ(rc5Command(e), 0x2E);
    }
}

// NEC bits whose leader is not in the record (560 us bursts, 0.63 of a half
// bit) are never an RC-5 frame, at 1 MS/s or at 10 kS/s (a sample of 100 us,
// where the windows' one sample of tolerance is widest).
TEST(ir_leaderless_nec_is_no_rc5_frame)
{
    int bogus = 0;
    for (const uint32_t unit : {1u, 100u})
        for (unsigned skip = 0; skip < 32; ++skip)
            for (const uint32_t word : {0x00000000u, 0xFFFFFFFFu, 0xBA45FF00u, 0x5555AAAAu, 0x936DA857u}) {
                Wave w;
                w.unit = unit;
                w.space(20000);
                for (unsigned i = skip; i < 32; ++i)
                    w.bit((word >> i) & 1);
                w.burst();
                w.space(20000);
                const Result r = decode(w);
                for (const Event &e : r.events)
                    bogus += e.kind == ir::Rc5Frame;
            }
    CHECK_EQ(bogus, 0);
}

TEST(ir_rc5_broken_frames_are_fragments)
{
    Wave shortFrame; // 13 bits
    shortFrame.space(20000);
    shortFrame.rc5("1101001110111");
    shortFrame.space(20000);
    shortFrame.frame({0x00, 0xFF, 0x45, 0xBA});
    shortFrame.space(20000);
    Result r = decode(shortFrame);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() == 2) {
        CHECK(r.events[0].kind == ir::Fragment);
        CHECK(r.events[0].flags & Partial); // before the record's first frame
        CHECK(r.events[1].kind == ir::NecFrame);
    }

    for (const char *bits : {"110100111011101", "110100111011100", "110100111011111", "110100111011110"}) {
        Wave longFrame; // 15 bits, the last two each way: no RC-5 frame
        longFrame.space(20000);
        longFrame.rc5(bits);
        longFrame.space(20000);
        r = decode(longFrame);
        CHECK(only(r).kind == ir::Fragment);
    }

    Wave late; // Partial at the record end: it ends 1 ms after a whole frame, a 15th bit may still come
    late.space(20000);
    late.rc5(TiRc5);
    late.space(1000);
    r = decode(late);
    const Event l = only(r);
    CHECK(l.kind == ir::Rc5Frame);
    CHECK(l.flags & Partial);
    CHECK_EQ(rc5Command(l), 0x2E);

    Wave cut; // the record ends inside the frame
    cut.space(20000);
    cut.rc5("1101001");
    r = decode(cut);
    const Event c = only(r);
    CHECK(c.kind == ir::Fragment);
    CHECK(c.flags & Partial);
    CHECK_EQ(c.end, cut.points());
}

// A frame starts after an idle line (more than 2.5 half bits): a burst 1 ms
// before it is no frame's S1, and the frame after it is not read as starting
// there.
TEST(ir_rc5_needs_idle_before_it)
{
    Wave w;
    w.space(20000);
    w.burst(500);
    w.space(1000 - 889); // with S1's idle first half: 1 ms of idle before S1's burst
    w.rc5(TiRc5);
    w.space(20000);
    const Result r = decode(w);
    for (const Event &e : r.events)
        CHECK(e.kind != ir::Rc5Frame);
}

TEST(ir_rc5_and_nec_in_one_record)
{
    Wave w;
    w.space(20000);
    w.frame({0x00, 0xFF, 0x45, 0xBA});
    w.space(40000);
    w.rc5(TiRc5);
    w.space(40000);
    w.repeat();
    w.space(40000);
    w.rc5("11100101111111");
    w.space(20000);
    const Result r = decode(w);
    CHECK_EQ(r.events.size(), 4);
    if (r.events.size() != 4)
        return;
    CHECK(r.events[0].kind == ir::NecFrame);
    CHECK(r.events[1].kind == ir::Rc5Frame);
    CHECK(r.events[2].kind == ir::NecRepeat);
    CHECK(r.events[3].kind == ir::Rc5Frame);
    for (const Event &e : r.events)
        CHECK_EQ(e.flags & Problems, 0);
    CHECK(r.textOf(r.events[3]).data == "RC-5 addr 05 cmd 3F  toggle 1  S2 1");
    for (size_t i = 1; i < r.events.size(); ++i)
        CHECK(r.events[i].start >= r.events[i - 1].end);
}

// 100 NEC frames, each followed by two repeat frames: 300 events, sampled as on
// the meter at 50 kS/s (20 us a sample) with times that are not whole samples.
TEST(ir_300_nec_frames_and_repeats)
{
    Signal s;
    auto burst = [&](double us) { s.hold(false, us * 1e-6); };
    auto space = [&](double us) { s.hold(true, us * 1e-6); };
    space(20000);
    for (unsigned n = 0; n < 100; ++n) {
        const uint8_t a = uint8_t(n * 7), c = uint8_t(n * 13 + 1);
        const uint8_t bytes[4] = {a, uint8_t(~a), c, uint8_t(~c)};
        burst(9000);
        space(4500);
        for (const uint8_t v : bytes)
            for (int i = 0; i < 8; ++i) {
                burst(562.5);
                space((v >> i) & 1 ? 1687.5 : 562.5);
            }
        burst(562.5);
        space(40000.3);
        for (int k = 0; k < 2; ++k) {
            burst(9000);
            space(2250);
            burst(562.5);
            space(96000.7);
        }
    }
    const double dt = 1.0 / 50e3;
    Result r;
    decodeIr(digital(s, dt), dt, r);
    CHECK_EQ(r.events.size(), 300);
    int wrong = 0;
    for (size_t i = 0; i < r.events.size(); ++i) {
        const Event &e = r.events[i];
        const unsigned n = unsigned(i / 3);
        if (i % 3 == 0)
            wrong += e.kind != ir::NecFrame || e.aux != uint8_t(n * 7) || necCommand(e) != uint8_t(n * 13 + 1) ||
                     e.bits != 32 || e.flags != 0;
        else
            wrong += e.kind != ir::NecRepeat || e.flags != 0;
    }
    CHECK_EQ(wrong, 0);
    CHECK(r.notes.empty());
}

// A burst the record's end cuts is cut by the record, whatever came before
// it: Partial, no error. Stray bursts before it keep their own fragment.
TEST(ir_burst_cut_by_the_record_end_after_a_frame)
{
    Wave w;
    w.space(20000);
    w.frame({0x00, 0xFF, 0x16, 0xE9});
    w.space(40000);
    const int64_t cut = w.points();
    w.burst(3000); // the next frame's leader, 3 ms of it
    const Result r = decode(w);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() == 2) {
        CHECK_EQ(r.events[0].flags & Problems, 0);
        CHECK(r.events[1].kind == ir::Fragment);
        CHECK_EQ(r.events[1].flags, Partial);
        CHECK_EQ(r.events[1].start, cut);
        CHECK_EQ(r.events[1].end, w.points());
    }

    Wave s; // a stray burst between the frame and the cut one
    s.space(20000);
    s.frame({0x00, 0xFF, 0x16, 0xE9});
    s.space(40000);
    const int64_t stray = s.points();
    s.burst(300);
    s.space(1000);
    const int64_t last = s.points();
    s.burst(3000);
    const Result rs = decode(s);
    CHECK_EQ(rs.events.size(), 3);
    if (rs.events.size() == 3) {
        CHECK(rs.events[1].kind == ir::Fragment);
        CHECK_EQ(rs.events[1].flags, FramingError); // between frames
        CHECK_EQ(rs.events[1].start, stray);
        CHECK_EQ(rs.events[1].end, stray + 300);
        CHECK(rs.events[2].kind == ir::Fragment);
        CHECK_EQ(rs.events[2].flags, Partial); // cut by the record
        CHECK_EQ(rs.events[2].start, last);
    }
}

// Every window is met within one sample, and no more: a bit's burst of 280 to
// 1120 us, here a sample a microsecond.
TEST(ir_windows_have_one_sample_of_tolerance)
{
    const struct {
        uint32_t burst;
        bool timing;
    } cases[] = {{279, false}, {278, true}, {1121, false}, {1122, true}};
    for (const auto &c : cases) {
        Wave w;
        w.space(20000);
        w.leader();
        for (unsigned i = 0; i < 32; ++i) {
            const int one = (0xBA45FF00u >> i) & 1;
            w.bit(one, one ? c.burst : 560);
        }
        w.burst();
        w.space(20000);
        const Event e = only(decode(w));
        CHECK_EQ(necCommand(e), 0x45);
        CHECK_EQ((e.flags & TimingError) != 0, c.timing);
    }
}

// A distance over 2.8125 ms (2813 samples here, and one of tolerance) is no
// bit: the frame ended at the burst before it, short, and the burst after it
// is a stray one.
TEST(ir_nec_distance_that_ends_the_frame)
{
    const struct {
        uint32_t distance;
        size_t events;
        unsigned bits;
    } cases[] = {{2814, 1, 10}, {2815, 2, 9}, {3200, 2, 9}};
    for (const auto &c : cases) {
        Wave w;
        w.space(20000);
        w.leader();
        for (unsigned i = 0; i < 9; ++i)
            w.bit(i & 1);
        w.burst();
        w.space(c.distance - 560);
        const int64_t after = w.points();
        w.burst();
        w.space(20000);
        const Result r = decode(w);
        CHECK_EQ(r.events.size(), c.events);
        if (r.events.size() != c.events)
            continue;
        CHECK(r.events[0].kind == ir::NecFrame);
        CHECK_EQ(r.events[0].bits, c.bits);
        CHECK_EQ(r.events[0].flags, FramingError | NotChecked);
        if (c.events == 2) {
            CHECK_EQ(r.events[0].end, after - (c.distance - 560));
            CHECK(r.events[1].kind == ir::Fragment);
            CHECK_EQ(r.events[1].start, after);
        }
    }
}

namespace {
void us(Signal &s, bool level, double microseconds) { s.hold(level, microseconds * 1e-6); }
// `stretch`: what a receiver module adds to every burst and takes from the space after it (us).
void necFrame(Signal &s, uint32_t value, double stretch)
{
    us(s, false, 9000 + stretch);
    us(s, true, 4500 - stretch);
    for (unsigned i = 0; i < 32; ++i) {
        us(s, false, 560 + stretch);
        us(s, true, ((value >> i) & 1 ? 2250 : 1125) - 560 - stretch);
    }
    us(s, false, 560 + stretch);
}
void necRepeat(Signal &s, double stretch)
{
    us(s, false, 9000 + stretch);
    us(s, true, 2250 - stretch);
    us(s, false, 560 + stretch);
}
void rc5Frame(Signal &s, unsigned value, double stretch) // 14 bits, MSB first
{
    std::vector<int> halves; // 1: a burst
    for (int i = 13; i >= 0; --i) {
        const int one = (value >> i) & 1;
        halves.push_back(one ? 0 : 1);
        halves.push_back(one ? 1 : 0);
    }
    for (size_t i = 1; i < halves.size();) { // S1's first half is the idle line
        size_t k = i;
        while (k < halves.size() && halves[k] == halves[i])
            ++k;
        if (halves[i])
            us(s, false, 889.0 * double(k - i) + stretch);
        else if (k < halves.size())
            us(s, true, 889.0 * double(k - i) - stretch);
        i = k;
    }
}
} // namespace

// NEC frames, repeat frames and RC-5 frames at sample periods that divide no
// time of theirs, at every phase of the sample clock, with the bursts as sent
// and as a receiver module stretches or shortens them.
TEST(ir_frames_at_fractional_sample_periods)
{
    for (const double period : {1.0, 7.3, 33.3, 111.0}) // us a sample
        for (const double stretch : {-150.0, 0.0, 150.0}) {
            int wrong = 0;
            for (int phase = 0; phase < 16; ++phase) {
                const uint8_t address = uint8_t(0x10 + phase), command = uint8_t(0xC7 - 9 * phase);
                const uint32_t nec = address | uint32_t(uint8_t(~address)) << 8 | uint32_t(command) << 16 |
                                     uint32_t(uint8_t(~command)) << 24;
                const unsigned rc5 = 0x3000u | (0x5A5u * unsigned(phase + 1) & 0xFFFu);
                Signal s;
                us(s, true, 6000 + phase * period / 16.0);
                necFrame(s, nec, stretch);
                us(s, true, 40000);
                necRepeat(s, stretch);
                us(s, true, 30000);
                rc5Frame(s, rc5, stretch);
                us(s, true, 30000);
                const double dt = period * 1e-6;
                Result r;
                decodeIr(digital(s, dt), dt, r);
                bool ok = r.events.size() == 3;
                if (ok)
                    ok = r.events[0].kind == ir::NecFrame && r.events[0].value == nec && !r.events[0].flags &&
                         r.events[1].kind == ir::NecRepeat && !r.events[1].flags &&
                         r.events[2].kind == ir::Rc5Frame && r.events[2].value == rc5 && !r.events[2].flags;
                wrong += !ok;
            }
            CHECK_EQ(wrong, 0);
        }
}
