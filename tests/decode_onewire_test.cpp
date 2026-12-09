// 1-Wire decoder (core/decode_onewire.cpp) on a synthetic DQ line, a sample a
// microsecond (1 MS/s) unless a test says otherwise. A transaction here is a
// 500 us reset, a 120 us presence pulse 30 us after it and slots of 70 us: a
// 1 is 5 us low, a 0 is 60 us low. The limits tested are the DS18B20
// datasheet's.
#include "check.h"
#include "core/decode_onewire.h"

#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

using namespace dec;

namespace {
// Note is none: the last transaction of every record carries it.
constexpr uint16_t Problems = ErrorFlags | NotChecked | Partial | Ambiguous;
// A ROM code with a right CRC: family 02h, serial 0000 01B8 1Ch, CRC A2h (LSB first on the line).
const uint8_t Rom[] = {0x02, 0x1C, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xA2};

// A line idling high, as runs of whole samples. unit: microseconds a sample.
struct Gen {
    Line line;
    bool level = true;
    int64_t unit = 1;
    void hold(bool l, int64_t us)
    {
        const int64_t n = us / unit;
        if (n <= 0)
            return;
        if (line.samples == 0)
            line.initial = l;
        else if (l != level)
            line.edges.push_back({line.samples, l});
        level = l;
        line.samples += n;
    }
    void reset(int64_t us = 500) { hold(false, us); }
    // The devices' answer, then idle to the end of the 500 us after the reset.
    void presence(int64_t delay = 30, int64_t low = 120)
    {
        hold(true, delay);
        hold(false, low);
        hold(true, 500 - delay - low);
    }
    void bit(int value)
    {
        hold(false, value ? 5 : 60);
        hold(true, value ? 65 : 10);
    }
    void byte(uint8_t value)
    {
        for (unsigned i = 0; i < 8; ++i)
            bit((value >> i) & 1);
    }
    void bytes(std::initializer_list<uint8_t> values)
    {
        for (const uint8_t value : values)
            byte(value);
    }
    void transaction(std::initializer_list<uint8_t> values)
    {
        reset();
        presence();
        bytes(values);
    }
    int64_t points() const { return line.samples; }
};

Result decode(const Gen &g)
{
    Result r;
    decodeOneWire(g.line, 1e-6 * double(g.unit), r);
    return r;
}
// The first of two transactions: closed by the second one's reset.
Gen closed(std::initializer_list<uint8_t> values, int64_t unit = 1)
{
    Gen g;
    g.unit = unit;
    g.hold(true, 100);
    g.transaction(values);
    g.hold(true, 100);
    g.transaction({0xCC});
    g.hold(true, 100);
    return g;
}
bool payloadIs(const Result &r, const Event &e, const uint8_t *want, size_t n)
{
    return e.count == n && (n == 0 || std::memcmp(r.payload(e), want, n) == 0);
}
} // namespace

// The CRC catalogue's check value of CRC-8/MAXIM-DOW: "123456789" gives A1h.
TEST(onewire_crc8_check_value)
{
    uint8_t crc = 0;
    for (const char c : std::string("123456789"))
        crc = onewire::crc8(crc, uint8_t(c));
    CHECK_EQ(crc, 0xA1);
    crc = 0;
    for (unsigned i = 0; i < 7; ++i)
        crc = onewire::crc8(crc, Rom[i]);
    CHECK_EQ(crc, Rom[7]);
}

TEST(onewire_transaction_with_reset_presence_and_bytes)
{
    const Result r = decode(closed({0xCC, 0x44, 0x00, 0xFF}));
    CHECK(r.protocol == "1-Wire");
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() != 2)
        return;
    const Event &e = r.events[0];
    const uint8_t data[] = {0x44, 0x00, 0xFF};
    CHECK(e.kind == onewire::Transaction);
    CHECK_EQ(e.bits, 8);
    CHECK_EQ(e.value, 0xCC); // Skip ROM
    CHECK(payloadIs(r, e, data, 3));
    CHECK(onewire::presence(e));
    CHECK_EQ(onewire::resetSamples(e), 500);
    CHECK_EQ(e.start, 100); // the reset's first sample
    CHECK_EQ(e.end, 100 + 500 + 500 + 31 * 70 + 60); // the last slot's start and 60 us (tSLOT)
    CHECK_EQ(onewire::spareBits(e), 0);
    CHECK_EQ(e.flags & Problems, 0);
    // Idle after the second transaction at the record's end: closed, no error.
    CHECK_EQ(r.events[1].value, 0xCC);
    CHECK_EQ(r.events[1].flags & Problems, 0);
    CHECK(r.notes.empty());
}

TEST(onewire_rom_code_crc)
{
    const Result r = decode(closed({0x33, Rom[0], Rom[1], Rom[2], Rom[3], Rom[4], Rom[5], Rom[6], Rom[7]})); // Read ROM
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() == 2) {
        CHECK(payloadIs(r, r.events[0], Rom, 8));
        CHECK(onewire::romChecked(r.events[0]));
        CHECK_EQ(r.events[0].checkCalc, 0xA2);
        CHECK_EQ(r.events[0].check, 0xA2);
        CHECK_EQ(r.events[0].flags & Problems, 0);
    }

    // Match ROM, a wrong CRC.
    const Result m = decode(closed({0x55, Rom[0], Rom[1], Rom[2], Rom[3], Rom[4], Rom[5], Rom[6], 0xA3, 0xBE}));
    CHECK(!m.events.empty() && (m.events[0].flags & CheckError));
    if (!m.events.empty()) {
        CHECK_EQ(m.events[0].checkCalc, 0xA2); // as computed
        CHECK_EQ(m.events[0].check, 0xA3);     // as received
        CHECK_EQ(m.events[0].count, 9);
    }

    const Result p = decode(closed({0x33, Rom[0], Rom[1], Rom[2]})); // the ROM code not whole
    CHECK(!p.events.empty() && (p.events[0].flags & NotChecked));
    if (!p.events.empty()) {
        CHECK_EQ(p.events[0].flags & CheckError, 0);
        CHECK(!onewire::romChecked(p.events[0]));
    }

    // Skip ROM: no ROM code follows.
    const Result s = decode(closed({0xCC, Rom[0], Rom[1], Rom[2], Rom[3], Rom[4], Rom[5], Rom[6], 0x00}));
    if (!s.events.empty()) {
        CHECK(!onewire::romChecked(s.events[0]));
        CHECK_EQ(s.events[0].flags & Problems, 0);
    }
}

TEST(onewire_reset_without_presence_is_no_response)
{
    Gen g;
    g.hold(true, 100);
    g.reset();
    g.hold(true, 500); // nobody answers in the 480 us after it
    g.bytes({0xCC});
    g.hold(true, 100);
    g.transaction({0xCC});
    g.hold(true, 100);
    const Result r = decode(g);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() == 2) {
        CHECK(r.events[0].flags & NoResponse);
        CHECK(!onewire::presence(r.events[0]));
        CHECK_EQ(r.events[0].value, 0xCC); // the slots are still read
        CHECK_EQ(r.events[1].flags & NoResponse, 0);
    }

    Gen last; // the same when the record ends before another reset
    last.hold(true, 100);
    last.reset();
    last.hold(true, 500);
    last.bytes({0xCC});
    last.hold(true, 100);
    const Result l = decode(last);
    CHECK_EQ(l.events.size(), 1);
    if (!l.events.empty())
        CHECK(l.events[0].flags & NoResponse);

    Gen silent; // a reset and nothing after it, the 300 us long over
    silent.hold(true, 100);
    silent.reset();
    silent.hold(true, 600);
    const Result q = decode(silent);
    CHECK_EQ(q.events.size(), 1);
    if (!q.events.empty())
        CHECK_EQ(q.events[0].flags & (NoResponse | Partial), NoResponse);
}

TEST(onewire_presence_outside_its_limits_is_a_timing_error)
{
    const struct {
        int64_t delay, low;
        bool bad;
    } cases[] = {{30, 120, false}, {60, 60, false}, {15, 240, false}, // tPDHIGH 15..60 us, tPDLOW 60..240 us
                 {100, 120, true}, {30, 40, true},  {30, 300, true}};
    for (const auto &c : cases) {
        Gen g;
        g.hold(true, 100);
        g.reset();
        g.presence(c.delay, c.low);
        g.bytes({0xCC});
        g.hold(true, 100);
        const Result r = decode(g);
        CHECK_EQ(r.events.size(), 1);
        if (r.events.empty())
            continue;
        CHECK(onewire::presence(r.events[0]));
        CHECK_EQ((r.events[0].flags & TimingError) != 0, c.bad);
        CHECK_EQ(r.events[0].value, 0xCC);
    }
    Gen twice; // two separate pulses in the window: in-limit answers always overlap
    twice.hold(true, 100);
    twice.reset();
    twice.hold(true, 30);
    twice.hold(false, 60);
    twice.hold(true, 30);
    twice.hold(false, 60);
    twice.hold(true, 320);
    twice.bytes({0xCC});
    twice.hold(true, 100);
    const Result r = decode(twice);
    CHECK_EQ(r.events.size(), 1);
    if (!r.events.empty()) {
        CHECK(r.events[0].flags & TimingError);
        CHECK_EQ(r.events[0].value, 0xCC);
    }
}

// The first slot may begin 480 us (tRSTH) after the reset's release, where
// the answer's time has long ended: it is a slot, with every bit in its place.
// Earlier than that it is still a slot, begun too soon.
TEST(onewire_first_slot_after_the_reset)
{
    const struct {
        int64_t idle;
        bool presence, early;
    } cases[] = {{480, true, false}, {479, true, false}, {481, true, false},
                 {480, false, false}, {400, true, true}, {310, false, true}};
    for (const auto &c : cases) {
        Gen g;
        g.hold(true, 100);
        g.reset();
        if (c.presence) {
            g.hold(true, 30);
            g.hold(false, 120);
            g.hold(true, c.idle - 150);
        } else {
            g.hold(true, c.idle);
        }
        g.bytes({0x33, Rom[0], Rom[1], Rom[2], Rom[3], Rom[4], Rom[5], Rom[6], Rom[7]});
        g.hold(true, 100);
        const Result r = decode(g);
        CHECK_EQ(r.events.size(), 1);
        if (r.events.empty())
            continue;
        const Event &e = r.events[0];
        CHECK_EQ(e.value, 0x33);
        CHECK(payloadIs(r, e, Rom, 8));
        CHECK_EQ(onewire::presence(e), c.presence);
        CHECK_EQ((e.flags & NoResponse) != 0, !c.presence);
        CHECK_EQ((e.flags & TimingError) != 0, c.early);
        CHECK_EQ(e.flags & (CheckError | FramingError), 0);
    }
}

// Back high within 15 us is a 1; held longer, as a device does for a 0 it
// sends, is a 0. (At 15 us to the sample it is Ambiguous: see
// onewire_decision_at_15_us_has_no_tolerance.)
TEST(onewire_bit_value_by_the_low_time)
{
    Gen g;
    g.hold(true, 100);
    g.reset();
    g.presence();
    const int64_t lows[] = {1, 14, 16, 30, 60, 120, 14, 5}; // bits 0..7: 1 1 0 0 0 0 1 1
    for (const int64_t low : lows) {
        g.hold(false, low);
        g.hold(true, 130 - low);
    }
    g.hold(true, 100);
    const Result r = decode(g);
    CHECK_EQ(r.events.size(), 1);
    if (!r.events.empty()) {
        CHECK_EQ(r.events[0].value, 0xC3);
        CHECK_EQ(r.events[0].flags & Problems, 0);
    }
}

TEST(onewire_low_between_a_slot_and_a_reset_is_framing)
{
    Gen g;
    g.hold(true, 100);
    g.reset();
    g.presence();
    g.bytes({0xCC});
    g.hold(false, 200); // over the 120 us of a 0, under the 480 us of a reset
    g.hold(true, 100);
    const Result r = decode(g);
    CHECK_EQ(r.events.size(), 1);
    if (!r.events.empty()) {
        CHECK(r.events[0].flags & FramingError);
        CHECK_EQ(r.events[0].value, 0xCC);
    }

    Gen near; // 470 us: still under the 480 us of a reset
    near.hold(true, 100);
    near.reset();
    near.presence();
    near.bytes({0xCC});
    near.hold(false, 470);
    near.hold(true, 100);
    const Result n = decode(near);
    CHECK_EQ(n.events.size(), 1);
    if (!n.events.empty())
        CHECK(n.events[0].flags & FramingError);
}

TEST(onewire_slots_closer_than_60_us_are_a_timing_error)
{
    Gen g;
    g.hold(true, 100);
    g.reset();
    g.presence();
    for (unsigned i = 0; i < 8; ++i) { // overdrive spacing: 15 us a slot
        g.hold(false, 5);
        g.hold(true, 10);
    }
    g.hold(true, 100);
    const Result r = decode(g);
    CHECK_EQ(r.events.size(), 1);
    if (!r.events.empty())
        CHECK(r.events[0].flags & TimingError);
    const Result ok = decode(closed({0xCC})); // 70 us a slot
    if (!ok.events.empty())
        CHECK_EQ(ok.events[0].flags & TimingError, 0);
}

TEST(onewire_slots_after_the_last_byte_are_kept_as_bits)
{
    Gen g;
    g.hold(true, 100);
    g.transaction({0xCC, 0x44});
    g.bit(1);
    g.bit(0);
    g.bit(1); // read slots: no whole byte
    g.hold(true, 100);
    g.transaction({0xCC});
    g.hold(true, 100);
    const Result r = decode(g);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() != 2)
        return;
    const Event &e = r.events[0];
    const uint8_t data[] = {0x44};
    CHECK(payloadIs(r, e, data, 1));
    CHECK_EQ(onewire::spareBits(e), 3);
    CHECK_EQ(onewire::spareValue(e), 0x05); // the first in bit 0
    CHECK_EQ(e.flags & Problems, 0);
    CHECK(r.textOf(e).data.find(" +3b 05") != std::string::npos);
}

TEST(onewire_slots_before_the_first_reset_are_a_fragment)
{
    Gen g;
    g.hold(true, 100);
    g.bytes({0x12});
    g.hold(true, 100);
    const int64_t reset = g.points();
    g.transaction({0xCC});
    g.hold(true, 100);
    const Result r = decode(g);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() != 2)
        return;
    CHECK(r.events[0].kind == onewire::Fragment);
    CHECK(r.events[0].flags & Partial);
    CHECK_EQ(r.events[0].start, 100);
    CHECK(r.events[0].end <= reset);
    CHECK(r.events[1].kind == onewire::Transaction);
    CHECK_EQ(r.events[1].start, reset);
}

TEST(onewire_record_edges)
{
    Gen begins; // low from the first sample: the reset may be longer
    begins.hold(false, 490);
    begins.presence();
    begins.bytes({0xCC});
    begins.hold(true, 100);
    const Result b = decode(begins);
    CHECK_EQ(b.events.size(), 1);
    if (!b.events.empty()) {
        CHECK(b.events[0].kind == onewire::Transaction);
        CHECK(b.events[0].flags & Note);
        CHECK_EQ(b.events[0].start, 0);
        CHECK_EQ(b.events[0].value, 0xCC);
        CHECK(b.textOf(b.events[0]).data.find("reset >=490us") != std::string::npos);
    }

    Gen mid; // the record begins inside a slot, then a whole transaction
    mid.hold(false, 40);
    mid.hold(true, 30);
    mid.bytes({0x5A});
    mid.hold(true, 100);
    const int64_t reset = mid.points();
    mid.transaction({0xCC, 0x44});
    mid.hold(true, 100);
    const Result m = decode(mid);
    CHECK_EQ(m.events.size(), 2);
    if (m.events.size() == 2) {
        CHECK(m.events[0].kind == onewire::Fragment);
        CHECK_EQ(m.events[0].start, 0);
        CHECK_EQ(m.events[1].start, reset);
        CHECK_EQ(m.events[1].value, 0xCC);
    }

    Gen waiting; // the record ends 100 us after the reset: the answer may still come
    waiting.hold(true, 100);
    waiting.reset();
    waiting.hold(true, 100);
    const Result w = decode(waiting);
    CHECK_EQ(w.events.size(), 1);
    if (!w.events.empty()) {
        CHECK(w.events[0].flags & Partial);
        CHECK_EQ(w.events[0].flags & NoResponse, 0);
    }

    Gen inside; // the record ends inside a slot
    inside.hold(true, 100);
    inside.transaction({0xCC, 0x44});
    inside.hold(false, 30);
    const Result i = decode(inside);
    CHECK_EQ(i.events.size(), 1);
    if (!i.events.empty()) {
        CHECK(i.events[0].flags & Partial);
        CHECK_EQ(i.events[0].count, 1);
        CHECK_EQ(i.events[0].end, inside.points());
    }

    Gen resetting; // the record ends inside a reset
    resetting.hold(true, 100);
    resetting.transaction({0xCC});
    resetting.hold(true, 100);
    resetting.hold(false, 490);
    const Result rs = decode(resetting);
    CHECK_EQ(rs.events.size(), 2);
    if (rs.events.size() == 2) {
        CHECK_EQ(rs.events[0].flags & Problems, 0);
        CHECK(rs.events[1].kind == onewire::Transaction);
        CHECK(rs.events[1].flags & Partial);
        CHECK_EQ(rs.events[1].bits, 0); // no ROM command
    }
}

TEST(onewire_beyond_512_transactions)
{
    Gen g;
    g.hold(true, 100);
    const int n = 600;
    for (int i = 0; i < n; ++i) {
        g.transaction({0xCC, uint8_t(i), uint8_t(i >> 8)});
        g.hold(true, 100);
    }
    const Result r = decode(g);
    CHECK_EQ(r.events.size(), n);
    int wrong = 0;
    for (size_t i = 0; i < r.events.size(); ++i) {
        const Event &e = r.events[i];
        const uint8_t want[] = {uint8_t(i), uint8_t(i >> 8)};
        wrong += e.value != 0xCC || (e.flags & Problems) || !payloadIs(r, e, want, 2) || !onewire::presence(e);
    }
    CHECK_EQ(wrong, 0);
}

TEST(onewire_sample_rate_limits)
{
    const Result r = decode(closed({0xCC, 0x44}, 5)); // 200 kS/s: 15 us are three samples
    CHECK_EQ(r.notes.size(), 1);
    CHECK_EQ(r.events.size(), 2);
    if (!r.events.empty()) {
        CHECK_EQ(r.events[0].value, 0xCC); // on clean edges it still reads
        CHECK(r.events[0].count == 1 && r.payload(r.events[0])[0] == 0x44);
    }
    const Result fast = decode(closed({0xCC, 0x44})); // 1 MS/s: fifteen
    CHECK(fast.notes.empty());
    Result slow; // 50 kS/s: 15 us under two samples
    decodeOneWire(closed({0xCC, 0x44}).line, 20e-6, slow);
    CHECK_EQ(slow.events.size(), 0);
    CHECK_EQ(slow.notes.size(), 1);
    Result none;
    decodeOneWire(closed({0xCC}).line, 0.0, none);
    CHECK_EQ(none.events.size(), 0);
}

TEST(onewire_text)
{
    const Result r = decode(closed({0x33, Rom[0], Rom[1], Rom[2], Rom[3], Rom[4], Rom[5], Rom[6], Rom[7]}));
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() != 2)
        return;
    const Text t = r.textOf(r.events[0]);
    CHECK(t.type == "Transaction");
    CHECK(t.data == "ROM 33 Read ROM  02 1C B8 01 00 00 00 A2  reset 500us pres yes CRC A2 ok");
    CHECK(t.label == "33");
    CHECK(r.textOf(r.events[1]).data == "ROM CC Skip ROM  reset 500us pres yes");
    Event bad = r.events[0];
    bad.flags |= CheckError;
    CHECK(r.textOf(bad).data.find("CRC A2 bad") != std::string::npos);
}

namespace {
// One transaction of eight slots with the given low times (us), closed by a
// second transaction's reset. unit: microseconds a sample.
Result slotsOf(const int64_t lows[8], int64_t unit)
{
    Gen g;
    g.unit = unit;
    g.hold(true, 100);
    g.reset();
    g.presence();
    for (unsigned i = 0; i < 8; ++i) {
        g.hold(false, lows[i]);
        g.hold(true, 130 - lows[i]);
    }
    g.hold(true, 100);
    g.transaction({0xCC});
    g.hold(true, 100);
    return decode(g);
}
void us(Signal &s, bool level, double microseconds) { s.hold(level, microseconds * 1e-6); }
// A small generator of its own (not the library's, so the stream is the same everywhere).
struct Random {
    uint32_t state;
    uint32_t next()
    {
        state = state * 1664525u + 1013904223u;
        return state >> 8;
    }
    double real() { return double(next() % 10000) / 10000.0; } // 0 .. 1
};
} // namespace

// The 1 / 0 decision is taken on the low time as measured, with no sample of
// tolerance: a low of n samples lasted between n - 1 and n + 1, so one within
// a sample of 15 us may be either and is Ambiguous.
TEST(onewire_decision_at_15_us_has_no_tolerance)
{
    const struct {
        int64_t unit, low;
        bool one, ambiguous;
    } cases[] = {{1, 14, true, false}, {1, 15, true, true},  {1, 16, false, false}, {1, 17, false, false},
                 // 500 kS/s: 15 us are 7.5 samples
                 {2, 12, true, false}, {2, 14, true, true},  {2, 16, false, true},  {2, 18, false, false},
                 // 250 kS/s: 3.75 samples
                 {4, 8, true, false},  {4, 12, true, true},  {4, 16, false, true},  {4, 20, false, false}};
    for (const auto &c : cases) {
        const int64_t lows[8] = {c.low, c.low, c.low, c.low, c.low, c.low, c.low, c.low};
        const Result r = slotsOf(lows, c.unit);
        CHECK_EQ(r.events.size(), 2);
        if (r.events.size() != 2)
            continue;
        CHECK_EQ(r.events[0].value, c.one ? 0xFF : 0x00);
        CHECK_EQ((r.events[0].flags & Ambiguous) != 0, c.ambiguous);
        CHECK_EQ(r.events[0].flags & ErrorFlags, 0);
    }
}

// Nothing but the next reset ends a transaction, so the last one of a record
// may go on past it: Note, and LastBit in aux. The ones before it have neither.
TEST(onewire_last_transaction_of_the_record_is_noted)
{
    Gen g;
    g.hold(true, 100);
    g.transaction({0xCC, 0x44});
    g.hold(true, 100);
    g.reset();
    g.presence();
    g.bytes({0xCC, 0xBE});
    for (unsigned i = 0; i < 5; ++i) // the record ends 20 us after the 21st slot, DQ high
        g.bit(0);
    g.hold(true, 10);
    const Result r = decode(g);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() != 2)
        return;
    CHECK_EQ(r.events[0].flags & (Problems | Note), 0);
    CHECK(!onewire::last(r.events[0]));
    const Event &e = r.events[1];
    CHECK_EQ(e.flags, Note);
    CHECK(onewire::last(e));
    CHECK_EQ(e.value, 0xCC);
    CHECK_EQ(e.count, 1);
    CHECK_EQ(onewire::spareBits(e), 5);
    CHECK_EQ(onewire::resetSamples(e), 500);
    CHECK(r.textOf(e).data.find("reset 500us") != std::string::npos); // no ">=": its reset is whole

    Gen none; // a reset no device answers, and nothing after it
    none.hold(true, 100);
    none.reset();
    none.hold(true, 1000);
    const Result rn = decode(none);
    CHECK_EQ(rn.events.size(), 1);
    if (rn.events.size() == 1) {
        CHECK_EQ(rn.events[0].flags, Note | NoResponse);
        CHECK(onewire::last(rn.events[0]));
    }

    Gen whole; // a reset as long as the field holds: it saturates, the bit beside it stays clear
    whole.hold(true, 100);
    whole.hold(false, 600000);
    whole.hold(true, 100);
    whole.transaction({0xCC});
    whole.hold(true, 100);
    const Result rw = decode(whole);
    CHECK_EQ(rw.events.size(), 2);
    if (rw.events.size() == 2) {
        CHECK_EQ(onewire::resetSamples(rw.events[0]), onewire::ResetMask);
        CHECK(!onewire::last(rw.events[0]));
        CHECK(onewire::last(rw.events[1]));
    }
}

// A low pulse that starts within 300 us of the reset's release is the devices'
// answer, late past 60 us; one that starts after 300 us is a slot.
TEST(onewire_answer_window_is_300_us)
{
    const struct {
        int64_t delay;
        bool presence;
    } cases[] = {{250, true}, {280, true}, {300, true}, {301, true}, {302, false}, {350, false}};
    for (const auto &c : cases) {
        Gen g;
        g.hold(true, 100);
        g.reset();
        g.hold(true, c.delay);
        g.hold(false, 60); // an answer when it is in the window, else the first slot: a 0
        g.hold(true, 600 - c.delay);
        g.bytes({0xFF});
        g.hold(true, 100);
        g.transaction({0xCC});
        g.hold(true, 100);
        const Result r = decode(g);
        CHECK_EQ(r.events.size(), 2);
        if (r.events.size() != 2)
            continue;
        const Event &e = r.events[0];
        CHECK_EQ(onewire::presence(e), c.presence);
        CHECK(e.flags & TimingError); // a late answer, or a slot before tRSTH is over
        CHECK_EQ((e.flags & NoResponse) != 0, !c.presence);
        CHECK_EQ(e.value, c.presence ? 0xFF : 0xFE); // the slot is the command's first bit
        CHECK_EQ(onewire::spareBits(e), c.presence ? 0 : 1);
    }
}

// In-limit traffic at sample periods that are no whole number of microseconds,
// the record's first sample anywhere in a period: every byte reads, no flag.
TEST(onewire_in_limit_traffic_at_fractional_sample_periods)
{
    Random random{12345};
    for (const double period : {0.4, 1.0, 1.3, 2.7, 3.3, 3.75}) { // us a sample
        int wrong = 0;
        for (int record = 0; record < 60; ++record) {
            Signal s;
            us(s, true, 200 + random.real() * period);
            std::vector<std::vector<uint8_t>> sent;
            for (int t = 0; t < 3; ++t) {
                us(s, false, 480 + random.next() % 160);
                const double delay = 15 + random.next() % 45, low = 60 + random.next() % 180;
                us(s, true, delay);
                us(s, false, low);
                us(s, true, 485 - delay - low > 5 ? 485 - delay - low : 5);
                std::vector<uint8_t> bytes(1 + random.next() % 10);
                for (uint8_t &b : bytes)
                    b = uint8_t(random.next());
                if (bytes[0] == onewire::ReadRom || bytes[0] == onewire::MatchRom)
                    bytes[0] = onewire::SkipRom; // no ROM code to check
                // A 1 from two samples (6 us at least) to 15 us less two samples; a 0 from 15 us
                // and 2.5 samples to 120 us: clear of the two samples around the decision
                // that are Ambiguous.
                const double oneMin = std::max(6.0, 2 * period), oneMax = 15 - 2 * period,
                             zeroMin = 15 + 2.5 * period;
                for (const uint8_t byte : bytes)
                    for (unsigned i = 0; i < 8; ++i) {
                        const bool one = (byte >> i) & 1;
                        const double l = one ? oneMin + random.real() * (oneMax - oneMin)
                                             : zeroMin + random.real() * (120 - zeroMin);
                        const double slot = std::max(61 + 1.5 * period, l + 2 + 2 * period) + random.next() % 30;
                        us(s, false, l);
                        us(s, true, slot - l);
                    }
                sent.push_back(bytes);
                us(s, true, 100 + random.next() % 100);
            }
            us(s, true, 1000);
            const double dt = period * 1e-6;
            Result r;
            decodeOneWire(digital(s, dt), dt, r);
            bool ok = r.events.size() == sent.size();
            for (size_t i = 0; ok && i < sent.size(); ++i) {
                const Event &e = r.events[i];
                ok = e.kind == onewire::Transaction && !(e.flags & Problems) && onewire::presence(e) && e.bits == 8 &&
                     e.value == sent[i][0] && payloadIs(r, e, sent[i].data() + 1, sent[i].size() - 1) &&
                     onewire::spareBits(e) == 0 && ((e.flags & Note) != 0) == (i + 1 == sent.size());
            }
            wrong += !ok;
        }
        CHECK_EQ(wrong, 0);
    }
}
