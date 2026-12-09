// Modbus RTU decoder (core/decode_modbus.cpp) on a synthetic line, MARK = 1:
// 384 kS/s at 19200 Bd, 20 samples a bit, 8E1 (220 samples a character: t1.5
// is 330 samples, t3.5 is 770). The line is built from whole-sample runs so
// the gap limits are tested to the sample.
#include "check.h"
#include "core/decode_modbus.h"

#include <cstring>
#include <string>
#include <vector>

using namespace dec;

namespace {
constexpr int64_t Bit = 20, Char = 11 * Bit;
const double Dt = 1.0 / 384000.0;
constexpr uint16_t Problems = ErrorFlags | NotChecked | Note | Partial | Ambiguous;
using Bytes = std::vector<uint8_t>;
// Read Holding Registers from slave 17, three registers from 006Bh, with its
// CRC 8776h (low byte first).
const Bytes Request = {0x11, 0x03, 0x00, 0x6B, 0x00, 0x03, 0x76, 0x87};

// The test's own CRC: the register from FFFFh, each byte XORed in, eight
// shifts right with A001h.
uint16_t crcOf(const Bytes &bytes)
{
    uint16_t value = 0xFFFF;
    for (const uint8_t byte : bytes) {
        value ^= byte;
        for (unsigned i = 0; i < 8; ++i)
            value = uint16_t(value & 1u ? (value >> 1) ^ 0xA001u : value >> 1);
    }
    return value;
}
Bytes withCrc(Bytes bytes)
{
    const uint16_t value = crcOf(bytes);
    bytes.push_back(uint8_t(value));
    bytes.push_back(uint8_t(value >> 8));
    return bytes;
}

// A line as runs of whole samples.
struct Gen {
    Line line;
    bool level = true;
    int64_t bit = Bit;
    bool parity = true; // even parity and one stop bit, else no parity and two
    void hold(bool l, int64_t n)
    {
        if (n <= 0)
            return;
        if (line.samples == 0)
            line.initial = l;
        else if (l != level)
            line.edges.push_back({line.samples, l});
        level = l;
        line.samples += n;
    }
    void idle(int64_t characters = 4) { hold(true, characters * 11 * bit); }
    // last: the level of the character's last bit (the stop bit, or the second of two).
    void character(uint8_t value, int parityFlip = 0, int last = 1)
    {
        hold(false, bit);
        unsigned ones = 0;
        for (unsigned i = 0; i < 8; ++i) {
            hold((value >> i) & 1, bit);
            ones += (value >> i) & 1;
        }
        hold(parity ? bool((ones & 1) ^ unsigned(parityFlip)) : true, bit);
        hold(last != 0, bit);
    }
    void frame(const Bytes &bytes)
    {
        for (const uint8_t byte : bytes)
            character(byte);
    }
    int64_t points() const { return line.samples; }
};

Result decode(const Gen &g, const ModbusOptions &o = ModbusOptions{}, double dt = Dt)
{
    Result r;
    decodeModbus(g.line, dt, o, r);
    return r;
}
// One frame with four characters of idle on both sides.
Gen one(const Bytes &bytes)
{
    Gen g;
    g.idle();
    g.frame(bytes);
    g.idle();
    return g;
}
void checkRequest(const Result &r, const Event &e)
{
    const uint8_t pdu[] = {0x03, 0x00, 0x6B, 0x00, 0x03};
    CHECK(e.kind == modbus::Frame);
    CHECK_EQ(e.value, 0x11);
    CHECK_EQ(e.count, 5); // the function code and its data
    CHECK(e.count == 5 && std::memcmp(r.payload(e), pdu, 5) == 0);
    CHECK_EQ(e.aux, 8);
    CHECK_EQ(e.check, 0x8776);
    CHECK_EQ(e.checkCalc, 0x8776);
    CHECK_EQ(e.flags & Problems, 0);
}
} // namespace

// The CRC catalogue's check value of CRC-16/MODBUS: "123456789" gives 4B37h.
TEST(modbus_crc16_check_value)
{
    uint16_t value = 0xFFFF;
    for (const char c : std::string("123456789"))
        value = modbus::crc16(value, uint8_t(c));
    CHECK_EQ(value, 0x4B37);
    CHECK_EQ(crcOf({'1', '2', '3', '4', '5', '6', '7', '8', '9'}), 0x4B37); // the test's own
    CHECK_EQ(crcOf({0x11, 0x03, 0x00, 0x6B, 0x00, 0x03}), 0x8776);
}

TEST(modbus_frame_with_address_pdu_and_crc)
{
    const Result r = decode(one(Request));
    CHECK(r.protocol == "Modbus RTU");
    CHECK_EQ(r.events.size(), 1);
    if (r.events.size() == 1) {
        checkRequest(r, r.events[0]);
        CHECK_EQ(r.events[0].start, 4 * Char); // the first START
        CHECK_EQ(r.events[0].end, 12 * Char);  // the end of the last stop bit
    }
    CHECK(r.notes.empty());
}

TEST(modbus_inverted_line_and_no_parity_with_two_stop_bits)
{
    // An idle-low line: the panel digitizes it with invert.
    const Gen g = one(Request);
    std::vector<float> v(size_t(g.points()));
    for (size_t i = 0; i < v.size(); ++i)
        v[i] = g.line.levelAt(int64_t(i)) ? 0.0f : 3.3f;
    Result r;
    decodeModbus(digitize(v.data(), v.size(), 1.65f, 0.2f, true), Dt, ModbusOptions{}, r);
    CHECK_EQ(r.events.size(), 1);
    if (r.events.size() == 1)
        checkRequest(r, r.events[0]);

    ModbusOptions o;
    o.parity = Parity::None;
    o.stopBits = 2.0;
    Gen two;
    two.parity = false;
    two.idle();
    two.frame(Request);
    two.idle();
    const Result r2 = decode(two, o);
    CHECK_EQ(r2.events.size(), 1);
    if (r2.events.size() == 1)
        checkRequest(r2, r2.events[0]);

    Gen second; // the second stop bit is checked too
    second.parity = false;
    second.idle();
    second.frame({0x11, 0x03, 0x00, 0x6B, 0x00, 0x03, 0x76});
    second.character(0x87, 0, 0);
    second.idle();
    const Result r3 = decode(second, o);
    CHECK_EQ(r3.events.size(), 1);
    if (!r3.events.empty())
        CHECK(r3.events[0].flags & FramingError);
}

// 3.5 character times of silence end a frame; less keeps it open, and more
// than 1.5 is a timing error.
TEST(modbus_silent_intervals)
{
    const struct {
        int64_t gap;
        size_t frames;
        bool timing;
    } cases[] = {{0, 1, false},
                 {Char * 3 / 2, 1, false},
                 {Char * 3 / 2 + 2, 1, true},
                 {Char * 3, 1, true},
                 {Char * 7 / 2 - 2, 1, true},
                 {Char * 7 / 2, 2, false},
                 {Char * 5, 2, false}};
    for (const auto &c : cases) {
        Gen g;
        g.idle();
        g.frame({0x11, 0x03, 0x00, 0x6B});
        g.hold(true, c.gap);
        g.frame({0x00, 0x03, 0x76, 0x87});
        g.idle();
        const Result r = decode(g);
        CHECK_EQ(r.events.size(), c.frames);
        if (r.events.empty())
            continue;
        CHECK_EQ((r.events[0].flags & TimingError) != 0, c.timing);
        if (c.frames == 1) { // the gap changes no byte: the same frame, its CRC right
            CHECK_EQ(r.events[0].count, 5);
            CHECK_EQ(r.events[0].flags & (CheckError | NotChecked), 0);
        }
    }
}

// Above 19200 Bd the two times are fixed: 750 us and 1.750 ms, whatever the
// character time.
TEST(modbus_fixed_times_above_19200_baud)
{
    ModbusOptions o;
    o.baud = 115200;
    const double dt = 1.0 / 1152000.0; // ten samples a bit: a character is 110, 1 ms is 1152
    const struct {
        int64_t gap;
        size_t frames;
        bool timing;
    } cases[] = {{385, 1, false},  // 3.5 characters at this rate, under 750 us (864 samples)
                 {1152, 1, true},  // 1 ms: over 750 us, under 1.750 ms (2016 samples)
                 {2014, 1, true},  // two samples under 1.750 ms
                 {2016, 2, false}};
    for (const auto &c : cases) {
        Gen g;
        g.bit = 10;
        g.hold(true, 3000);
        g.frame({0x11, 0x03, 0x00, 0x6B});
        g.hold(true, c.gap);
        g.frame({0x00, 0x03, 0x76, 0x87});
        g.hold(true, 3000);
        const Result r = decode(g, o, dt);
        CHECK_EQ(r.events.size(), c.frames);
        if (!r.events.empty())
            CHECK_EQ((r.events[0].flags & TimingError) != 0, c.timing);
    }
}

TEST(modbus_wrong_crc_parity_and_stop_bit)
{
    Bytes bad = Request;
    bad[7] ^= 0x01;
    const Result r = decode(one(bad));
    CHECK_EQ(r.events.size(), 1);
    if (r.events.size() == 1) {
        CHECK(r.events[0].flags & CheckError);
        CHECK_EQ(r.events[0].check, 0x8676);
        CHECK_EQ(r.events[0].checkCalc, 0x8776);
    }

    Gen parity;
    parity.idle();
    parity.frame({0x11, 0x03, 0x00});
    parity.character(0x6B, 1); // its parity bit the other way
    parity.frame({0x00, 0x03, 0x76, 0x87});
    parity.idle();
    const Result rp = decode(parity);
    CHECK_EQ(rp.events.size(), 1);
    if (rp.events.size() == 1) {
        CHECK(rp.events[0].flags & ParityError);
        CHECK_EQ(rp.events[0].flags & (CheckError | FramingError), 0); // the byte itself was right
    }

    Gen stop;
    stop.idle();
    stop.frame({0x11, 0x03, 0x00});
    stop.character(0x6B, 0, 0); // a stop bit at space
    stop.frame({0x00, 0x03, 0x76, 0x87});
    stop.idle();
    const Result rs = decode(stop);
    CHECK(rs.events.size() >= 1);
    if (!rs.events.empty())
        CHECK(rs.events[0].flags & FramingError);
}

TEST(modbus_exception_response_is_noted)
{
    const Result r = decode(one(withCrc({0x11, 0x83, 0x02}))); // function 03 with its top bit set, code 02
    CHECK_EQ(r.events.size(), 1);
    if (r.events.size() != 1)
        return;
    const Event &e = r.events[0];
    CHECK(e.flags & Note);
    CHECK_EQ(e.flags & (ErrorFlags | NotChecked), 0);
    CHECK_EQ(e.count, 2);
    if (e.count == 2) {
        CHECK_EQ(r.payload(e)[0], 0x83);
        CHECK_EQ(r.payload(e)[1], 0x02);
    }
}

TEST(modbus_frame_lengths)
{
    const Result r = decode(one({0x11, 0x03, 0x00})); // fewer than address, function and CRC
    CHECK_EQ(r.events.size(), 1);
    if (r.events.size() == 1) {
        CHECK_EQ(r.events[0].flags & (FramingError | NotChecked), FramingError | NotChecked);
        CHECK_EQ(r.events[0].value, 0x11);
        CHECK_EQ(r.events[0].count, 2); // every byte after the address is shown
    }

    Bytes longest = {0x11, 0x10};
    for (unsigned i = 0; i < 252; ++i)
        longest.push_back(uint8_t(i));
    const Result r2 = decode(one(withCrc(longest))); // 256 bytes: the largest frame
    CHECK_EQ(r2.events.size(), 1);
    if (r2.events.size() == 1) {
        CHECK_EQ(r2.events[0].count, 253);
        CHECK_EQ(r2.events[0].aux, 256);
        if (r2.events[0].count == 253)
            CHECK_EQ(r2.payload(r2.events[0])[252], 251);
        CHECK_EQ(r2.events[0].flags & Problems, 0);
    }

    longest.push_back(0xEE);
    const Result r3 = decode(one(withCrc(longest))); // 257 bytes
    CHECK_EQ(r3.events.size(), 1);
    if (r3.events.size() == 1) {
        CHECK(r3.events[0].flags & FramingError);
        CHECK_EQ(r3.events[0].count, 253);
        CHECK_EQ(r3.events[0].aux, 257);
    }
}

// More than 65535 characters with no silent interval: one frame, too long,
// that stays open to the end. Its counters do not wrap, so no second frame
// starts mid-stream and no data byte is taken for the address or (0x83 here)
// for an exception function code.
TEST(modbus_endless_frame_does_not_wrap)
{
    Gen g;
    g.idle();
    g.character(0x11);
    g.character(0x03);
    for (unsigned i = 0; i < 65540; ++i)
        g.character(0x83);
    g.idle();
    const Result r = decode(g);
    CHECK_EQ(r.events.size(), 1);
    if (r.events.size() != 1)
        return;
    const Event &e = r.events[0];
    CHECK(e.kind == modbus::Frame);
    CHECK_EQ(e.value, 0x11);
    CHECK_EQ(e.count, 253);
    if (e.count)
        CHECK_EQ(r.payload(e)[0], 0x03);
    CHECK_EQ(e.aux, 65542);
    CHECK(e.flags & FramingError);
    CHECK_EQ(e.flags & Note, 0);
    CHECK_EQ(e.end, g.points() - 4 * Char); // the end of the last stop bit
}

TEST(modbus_record_edges)
{
    Gen cut; // the record ends 1.5 characters after the last byte: more may follow
    cut.idle();
    cut.frame(Request);
    cut.hold(true, Char * 3 / 2);
    const Result r = decode(cut);
    CHECK_EQ(r.events.size(), 1);
    if (r.events.size() == 1) {
        CHECK_EQ(r.events[0].flags & (Partial | NotChecked), Partial | NotChecked);
        CHECK_EQ(r.events[0].flags & CheckError, 0);
        CHECK_EQ(r.events[0].count, 7); // no byte is known to be the CRC: all are data
    }

    Gen inside; // the record ends inside a character
    inside.idle();
    inside.frame({0x11, 0x03, 0x00});
    inside.hold(false, 3 * Bit);
    const Result ri = decode(inside);
    CHECK_EQ(ri.events.size(), 1);
    if (ri.events.size() == 1) {
        CHECK(ri.events[0].flags & Partial);
        CHECK_EQ(ri.events[0].count, 2);
        CHECK_EQ(ri.events[0].end, inside.points());
    }

    Gen begins; // the record begins inside a frame: no 3.5 characters of idle before these bytes
    begins.hold(true, Char);
    begins.frame({0x00, 0x03, 0x76, 0x87});
    begins.idle();
    const int64_t second = begins.points();
    begins.frame(Request);
    begins.idle();
    const Result rb = decode(begins);
    CHECK_EQ(rb.events.size(), 2);
    if (rb.events.size() == 2) {
        CHECK(rb.events[0].kind == modbus::Fragment);
        CHECK(rb.events[0].flags & Partial);
        CHECK_EQ(rb.events[0].start, Char);
        CHECK(rb.events[0].end <= second);
        CHECK_EQ(rb.events[1].start, second);
        checkRequest(rb, rb.events[1]);
        CHECK(rb.textOf(rb.events[0]).type == "Fragment");
    }

    Gen low; // the record begins low, inside a character
    low.hold(false, 3 * Bit);
    low.hold(true, 2 * Bit);
    low.idle();
    low.frame(Request);
    low.idle();
    const Result rl = decode(low);
    CHECK_EQ(rl.events.size(), 2);
    if (rl.events.size() == 2) {
        CHECK(rl.events[0].kind == modbus::Fragment);
        CHECK_EQ(rl.events[0].start, 0);
        checkRequest(rl, rl.events[1]);
    }
}

TEST(modbus_beyond_512_frames)
{
    Gen g;
    g.idle();
    const int n = 600;
    for (int i = 0; i < n; ++i) {
        g.frame(withCrc({uint8_t(1 + i % 247), 0x03, uint8_t(i >> 8), uint8_t(i), 0x00, 0x01}));
        g.idle();
    }
    const Result r = decode(g);
    CHECK_EQ(r.events.size(), n);
    int wrong = 0;
    for (size_t i = 0; i < r.events.size(); ++i) {
        const Event &e = r.events[i];
        const uint8_t *p = r.payload(e);
        wrong += e.value != 1 + i % 247 || e.flags || e.count != 5 || !p || p[1] != uint8_t(i >> 8) ||
                 p[2] != uint8_t(i);
    }
    CHECK_EQ(wrong, 0);
}

TEST(modbus_sample_rate_and_options)
{
    Gen g; // 57.6 kS/s: three samples a bit
    g.bit = 3;
    g.idle();
    g.frame(Request);
    g.idle();
    const Result r = decode(g, ModbusOptions{}, 1.0 / 57600.0);
    CHECK_EQ(r.notes.size(), 1);
    CHECK_EQ(r.events.size(), 1); // on clean edges it still reads
    if (r.events.size() == 1)
        checkRequest(r, r.events[0]);

    const Result slow = decode(one(Request), ModbusOptions{}, 1.0 / 19200.0); // one sample a bit
    CHECK_EQ(slow.events.size(), 0);
    CHECK_EQ(slow.notes.size(), 1);
    ModbusOptions o;
    o.baud = 0;
    const Result none = decode(one(Request), o);
    CHECK_EQ(none.events.size(), 0);
}

TEST(modbus_text)
{
    Gen g;
    g.idle();
    g.frame(Request);
    g.idle();
    g.frame(withCrc({0x11, 0x83, 0x02}));
    g.idle();
    g.frame(withCrc({0x00, 0x06, 0x00, 0x01, 0x00, 0x02}));
    g.idle();
    const Result r = decode(g);
    CHECK_EQ(r.events.size(), 3);
    if (r.events.size() != 3)
        return;
    const Text t = r.textOf(r.events[0]);
    CHECK(t.type == "Frame");
    CHECK(t.data == "addr 17 fn 03 Read Holding Registers  03 00 6B 00 03  CRC rx 8776 calc 8776");
    CHECK(t.label == "11 F03");
    const Text x = r.textOf(r.events[1]);
    CHECK(x.type == "Exception");
    CHECK(x.data.find("addr 17 fn 03 exception 02") == 0);
    const Text b = r.textOf(r.events[2]);
    CHECK(b.data.find("broadcast fn 06 Write Single Register") == 0);
    Event bad = r.events[0];
    bad.flags |= NotChecked;
    CHECK(r.textOf(bad).data.find("CRC not received") != std::string::npos);
}

namespace {
// A line built in seconds, so a bit is no whole number of samples. 8E1.
void character(Signal &s, uint8_t value, double bit)
{
    s.hold(false, bit);
    unsigned ones = 0;
    for (unsigned i = 0; i < 8; ++i) {
        s.hold((value >> i) & 1, bit);
        ones += (value >> i) & 1;
    }
    s.hold(ones & 1, bit);
    s.hold(true, bit);
}
void frame(Signal &s, const Bytes &bytes, double bit)
{
    for (const uint8_t byte : bytes)
        character(s, byte, bit);
}
// The request in two halves with `gap` seconds between them, sent at `sent`
// Bd, the record's first sample `phase` of a sample early.
Result halves(double sent, double rate, double gap, double phase, const ModbusOptions &o)
{
    const double bit = 1.0 / sent, dt = 1.0 / rate;
    Signal s;
    s.hold(true, 5 * 11 * bit + 2e-3 + phase * dt);
    frame(s, {0x11, 0x03, 0x00, 0x6B}, bit);
    s.hold(true, gap);
    frame(s, {0x00, 0x03, 0x76, 0x87}, bit);
    s.hold(true, 5 * 11 * bit + 2e-3);
    Result r;
    decodeModbus(digital(s, dt), dt, o, r);
    return r;
}
} // namespace

// The two gap limits where a bit is no whole number of samples, at every
// phase of the sample clock: a gap of exactly t1.5 is no error, one of exactly
// t3.5 ends the frame, and three samples past either limit is past it.
TEST(modbus_gap_limits_at_fractional_samples_per_bit)
{
    const struct {
        double baud, rate;
    } rates[] = {{19200, 1e6},     // 52.08 samples a bit: t1.5 is 859.4 samples
                 {38400, 1.25e6},  // 1.750 ms is 2187.5 samples
                 {19200, 100e3},   // 5.21 samples a bit: t3.5 is 200.5
                 {9600, 500e3},
                 {2400, 125e3},
                 {115200, 1.25e6}, // 10.85 samples a bit
                 {4800, 25e3}};
    for (const auto &c : rates) {
        ModbusOptions o;
        o.baud = c.baud;
        const double dt = 1.0 / c.rate, character = 11.0 / c.baud;
        const double t15 = c.baud > 19200 ? 750e-6 : 1.5 * character;
        const double t35 = c.baud > 19200 ? 1750e-6 : 3.5 * character;
        const struct {
            double gap;
            size_t frames;
            bool timing;
        } cases[] = {{t15, 1, false}, {t15 + 3 * dt, 1, true}, {t35 - 3 * dt, 1, true}, {t35, 2, false}};
        for (const auto &k : cases) {
            int wrong = 0;
            for (int phase = 0; phase < 32; ++phase) {
                const Result r = halves(c.baud, c.rate, k.gap, phase / 32.0, o);
                bool ok = r.events.size() == k.frames;
                if (ok)
                    ok = ((r.events[0].flags & TimingError) != 0) == k.timing;
                if (ok && k.frames == 1) // one frame: the request, its CRC right
                    ok = r.events[0].count == 5 && !(r.events[0].flags & (CheckError | NotChecked | FramingError));
                wrong += !ok;
            }
            CHECK_EQ(wrong, 0);
        }
    }
}

// Whole frames at rates where a bit is no whole number of samples.
TEST(modbus_frames_at_fractional_samples_per_bit)
{
    const struct {
        double baud, rate;
    } rates[] = {{9600, 1e6}, {19200, 250e3}, {57600, 500e3}, {115200, 625e3}, {4800, 25e3}};
    for (const auto &c : rates) {
        const double bit = 1.0 / c.baud, dt = 1.0 / c.rate;
        const double idle = c.baud > 19200 ? 1750e-6 : 38.5 * bit;
        int wrong = 0;
        for (int phase = 0; phase < 16; ++phase) {
            Signal s;
            s.hold(true, idle + (4 + phase / 16.0) * dt);
            for (unsigned i = 0; i < 3; ++i) {
                frame(s, withCrc({uint8_t(0x21 + i), 0x04, uint8_t(phase), 0xA5, 0x00, uint8_t(i)}), bit);
                s.hold(true, idle + (3 + i) * dt);
            }
            ModbusOptions o;
            o.baud = c.baud;
            Result r;
            decodeModbus(digital(s, dt), dt, o, r);
            bool ok = r.events.size() == 3;
            for (size_t i = 0; ok && i < 3; ++i) {
                const Event &e = r.events[i];
                ok = e.kind == modbus::Frame && !e.flags && e.value == 0x21 + i && e.count == 5 &&
                     r.payload(e)[1] == phase && r.payload(e)[4] == i;
            }
            wrong += !ok;
        }
        CHECK_EQ(wrong, 0);
    }
}

// Above 19200 Bd t1.5 is 750 us to the sample: 864 samples here.
TEST(modbus_fixed_inter_character_time_is_750_us)
{
    ModbusOptions o;
    o.baud = 115200;
    const double dt = 1.0 / 1152000.0;
    const struct {
        int64_t gap;
        bool timing;
    } cases[] = {{864, false}, {865, false}, {866, true}, {900, true}}; // one sample of tolerance
    for (const auto &c : cases) {
        Gen g;
        g.bit = 10;
        g.hold(true, 3000);
        g.frame({0x11, 0x03, 0x00, 0x6B});
        g.hold(true, c.gap);
        g.frame({0x00, 0x03, 0x76, 0x87});
        g.hold(true, 3000);
        const Result r = decode(g, o, dt);
        CHECK_EQ(r.events.size(), 1);
        if (!r.events.empty())
            CHECK_EQ((r.events[0].flags & TimingError) != 0, c.timing);
    }
}

// Before the first frame the idle is counted from the end of the character
// before it. FEh with even parity ends in nine high bits (seven data bits, the
// parity bit and the stop bit): counted from the line's last rise, a gap five
// bits short of t3.5 would pass for one.
TEST(modbus_first_frame_needs_t35_after_the_character_before_it)
{
    const struct {
        int64_t gap;
        size_t events; // the fragment, a frame of the two bytes after the gap when it is t3.5, the request
    } cases[] = {{Char * 5 / 2, 2}, {Char * 7 / 2 - 5 * Bit, 2}, {Char * 7 / 2 - 2, 2}, {Char * 7 / 2, 3}};
    for (const auto &c : cases) {
        Gen g;
        g.hold(true, Char);
        g.frame({0x03, 0xFE});
        g.hold(true, c.gap);
        g.frame({0x76, 0x87});
        g.idle();
        const int64_t request = g.points();
        g.frame(Request);
        g.idle();
        const Result r = decode(g);
        CHECK_EQ(r.events.size(), c.events);
        if (r.events.size() != c.events)
            continue;
        CHECK(r.events[0].kind == modbus::Fragment);
        CHECK_EQ(r.events[0].start, Char);
        CHECK_EQ(r.events.back().start, request);
        checkRequest(r, r.events.back());
        if (c.events == 3) { // two bytes with t3.5 on both sides: a frame, too short
            CHECK(r.events[1].kind == modbus::Frame);
            CHECK_EQ(r.events[1].aux, 2);
            CHECK(r.events[1].flags & FramingError);
        }
    }
}

// A break that begins t3.5 or more after a frame ends it whole; one that
// begins sooner is a FramingError of that frame.
TEST(modbus_break_after_the_silent_interval_ends_the_frame)
{
    const struct {
        int64_t gap;
        bool whole;
    } cases[] = {{Char * 7 / 2, true}, {Char * 5, true}, {Char * 2, false}};
    for (const auto &c : cases) {
        Gen g;
        g.idle();
        g.frame(Request);
        g.hold(true, c.gap);
        g.hold(false, 2 * Char); // a break
        g.idle();
        const Result r = decode(g);
        CHECK_EQ(r.events.size(), 1);
        if (r.events.size() != 1)
            continue;
        if (c.whole) {
            checkRequest(r, r.events[0]);
            CHECK_EQ(r.events[0].end, 12 * Char);
        } else {
            CHECK(r.events[0].flags & FramingError);
        }
    }
}

// The line falls a quarter of a bit before the record's end: a START too
// short for decodeUart to read. The frame before it is whole when the line
// was silent for t3.5 up to that fall, cut when it was not.
TEST(modbus_line_low_at_the_record_end)
{
    Gen whole;
    whole.idle();
    whole.frame(Request);
    whole.idle(); // 4 characters
    whole.hold(false, Bit / 4);
    const Result r = decode(whole);
    CHECK_EQ(r.events.size(), 1);
    if (r.events.size() == 1)
        checkRequest(r, r.events[0]);

    Gen cut;
    cut.idle();
    cut.frame(Request);
    cut.hold(true, 3 * Char);
    cut.hold(false, Bit / 4);
    const Result rc = decode(cut);
    CHECK_EQ(rc.events.size(), 1);
    if (rc.events.size() == 1) {
        CHECK_EQ(rc.events[0].flags & (Partial | NotChecked), Partial | NotChecked);
        CHECK_EQ(rc.events[0].count, 7);
    }

    // The silence is counted up to the fall, not up to the record's end: the
    // fall comes 3 samples short of t3.5 and the record ends 2 samples past it.
    Gen late;
    late.idle();
    late.frame(Request);
    late.hold(true, 7 * Char / 2 - 3);
    late.hold(false, Bit / 4);
    const Result rl = decode(late);
    CHECK_EQ(rl.events.size(), 1);
    if (rl.events.size() == 1) {
        CHECK_EQ(rl.events[0].flags & (Partial | NotChecked), Partial | NotChecked);
        CHECK_EQ(rl.events[0].count, 7);
    }
}

// The record ends inside a frame's first character: a frame of no bytes,
// Partial, so the activity at the record's end is not left without an event.
TEST(modbus_record_ends_in_a_frame_first_character)
{
    Gen g;
    g.idle();
    g.frame(Request);
    g.idle();
    const int64_t start = g.points();
    g.hold(false, Bit);     // START
    g.hold(true, 3 * Bit);  // three data bits, then the record ends
    const Result r = decode(g);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() != 2)
        return;
    checkRequest(r, r.events[0]);
    const Event &e = r.events[1];
    CHECK(e.kind == modbus::Frame);
    CHECK_EQ(e.start, start);
    CHECK_EQ(e.end, g.points());
    CHECK_EQ(e.flags, Partial | NotChecked);
    CHECK_EQ(e.bits, 0);
    CHECK_EQ(e.aux, 0);
    CHECK_EQ(e.count, 0);
    CHECK(r.textOf(e).data == "the record ends in its first character");

    Gen only; // nothing but idle and the cut character
    only.idle();
    only.hold(false, Bit);
    only.hold(true, 3 * Bit);
    const Result ro = decode(only);
    CHECK_EQ(ro.events.size(), 1);
    if (ro.events.size() == 1)
        CHECK_EQ(ro.events[0].flags, Partial | NotChecked);
}

// A sender whose clock is 1 % fast replies after its own 3.5 characters:
// 3.455 of the configured baud rate's, less the 0.01 character its last
// character ended early. clockTolerance allows for it; the default does not.
TEST(modbus_clock_tolerance)
{
    const double baud = 9600, rate = 1e6;
    ModbusOptions exact, lenient;
    exact.baud = lenient.baud = baud;
    lenient.clockTolerance = 0.02;
    int merged = 0, split = 0, late = 0, slow = 0, slowAllowed = 0;
    for (int phase = 0; phase < 16; ++phase) {
        const double fast = baud * 1.01, character = 11.0 / fast;
        merged += halves(fast, rate, 3.5 * character, phase / 16.0, exact).events.size() == 1;
        const Result r = halves(fast, rate, 3.5 * character, phase / 16.0, lenient);
        split += r.events.size() == 2 && !(r.events[0].flags & TimingError);
        // 3.3 characters is under t3.5 on any clock within 2 %.
        const Result l = halves(baud, rate, 3.3 * 11.0 / baud, phase / 16.0, lenient);
        late += l.events.size() == 1 && (l.events[0].flags & TimingError);
        // 1.5 characters of a clock 1.5 % slow.
        const double slowBaud = baud / 1.015;
        const Result s = halves(slowBaud, rate, 1.5 * 11.0 / slowBaud, phase / 16.0, exact);
        slow += s.events.size() == 1 && (s.events[0].flags & TimingError);
        const Result sa = halves(slowBaud, rate, 1.5 * 11.0 / slowBaud, phase / 16.0, lenient);
        slowAllowed += sa.events.size() == 1 && !(sa.events[0].flags & TimingError);
    }
    CHECK_EQ(merged, 16);
    CHECK_EQ(split, 16);
    CHECK_EQ(late, 16);
    CHECK_EQ(slow, 16);
    CHECK_EQ(slowAllowed, 16);

    ModbusOptions wild = exact; // out of range: held to ClockToleranceMax, a negative one to 0
    wild.clockTolerance = 10.0;
    CHECK_EQ(halves(baud, rate, 3.0 * 11.0 / baud, 0, wild).events.size(), 1);
    wild.clockTolerance = -1.0;
    CHECK_EQ(halves(baud, rate, 3.5 * 11.0 / baud, 0, wild).events.size(), 2);
}
