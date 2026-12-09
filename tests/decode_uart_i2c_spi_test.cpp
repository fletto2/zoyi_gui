// UART, I2C and SPI decoders on synthetic signals built from the protocol
// specifications (tests/check.h: Signal, digital()).
#include "check.h"
#include "core/decode_i2c.h"
#include "core/decode_spi.h"
#include "core/decode_uart.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

using namespace dec;

// ---- UART ----
struct UartGen {
    Signal s;
    double bit;
    int n = 8;
    Parity parity = Parity::None;
    double stops = 1.0;
    bool msbFirst = false;
    explicit UartGen(double baud) : bit(1.0 / baud) {}
    void idle(double bits) { s.hold(true, bits * bit); }
    // flipParity: send the wrong parity; stopLow: a framing error.
    void ch(uint32_t value, bool flipParity = false, bool stopLow = false)
    {
        s.hold(false, bit);
        int ones = 0;
        for (int k = 0; k < n; ++k) {
            const bool b = msbFirst ? (value >> (n - 1 - k)) & 1 : (value >> k) & 1;
            ones += b;
            s.hold(b, bit);
        }
        if (parity != Parity::None) {
            bool p = false;
            if (parity == Parity::Even) p = ones & 1;
            if (parity == Parity::Odd) p = !(ones & 1);
            if (parity == Parity::Mark) p = true;
            s.hold(p != flipParity, bit);
        }
        s.hold(!stopLow, stops * bit);
    }
};

TEST(digitize_hysteresis)
{
    // 0 V, then noise around the 1.65 V threshold inside the band, then 3.3 V.
    const float v[] = {0.0f, 1.60f, 1.70f, 1.62f, 1.72f, 3.3f, 1.70f, 1.60f, 1.5f, 0.0f};
    const Line l = digitize(v, 10, 1.65f, 0.2f);
    CHECK(!l.initial);
    CHECK_EQ(l.edges.size(), 2);
    CHECK_EQ(l.edges[0].at, 5);
    CHECK(l.edges[0].high);
    CHECK_EQ(l.edges[1].at, 8);
    CHECK(l.levelAt(4) == false);
    CHECK(l.levelAt(7) == true);
    CHECK(l.levelAt(9) == false);
    const Line inv = digitize(v, 10, 1.65f, 0.2f, true);
    CHECK(inv.initial);
    CHECK_EQ(inv.edges.size(), 2);
    CHECK(!inv.edges.empty() && !inv.edges[0].high);
}

// ---- levels (the automatic threshold) ----
// What the panel does with a line: levels, their middle, a tenth of the
// swing as hysteresis.
static Line autoDigitize(const std::vector<float> &v, float *threshold = nullptr)
{
    float lo = 0.0f, hi = 0.0f;
    levels(v.data(), v.size(), lo, hi);
    if (threshold)
        *threshold = (lo + hi) / 2.0f;
    return digitize(v.data(), v.size(), (lo + hi) / 2.0f, std::max(0.02f, 0.1f * (hi - lo)));
}

// A little noise on every point, the same on every run.
static void addNoise(std::vector<float> &v, float volts)
{
    uint32_t x = 2463534242u;
    for (float &p : v) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        p += volts * (float(x & 0xFFFF) / 32768.0f - 1.0f);
    }
}

TEST(levels_of_plain_signals)
{
    float lo = 1.0f, hi = 1.0f;
    levels(nullptr, 0, lo, hi);
    CHECK_EQ(lo, 0.0f);
    CHECK_EQ(hi, 0.0f);
    const std::vector<float> flat(1000, 2.5f);
    levels(flat.data(), flat.size(), lo, hi);
    CHECK_EQ(lo, 2.5f);
    CHECK_EQ(hi, 2.5f);
    // A square wave with overshoot on every edge: the levels, not the peaks.
    std::vector<float> sq;
    for (int k = 0; k < 200; ++k) {
        sq.push_back(-0.6f);
        sq.insert(sq.end(), 49, 0.0f);
        sq.push_back(4.1f);
        sq.insert(sq.end(), 49, 3.3f);
    }
    levels(sq.data(), sq.size(), lo, hi);
    CHECK_NEAR(lo, 0.0, 0.01);
    CHECK_NEAR(hi, 3.3, 0.01);
    // A sine: the threshold is its middle.
    std::vector<float> sine(10000);
    for (size_t i = 0; i < sine.size(); ++i)
        sine[i] = 1.0f + 2.0f * float(std::sin(double(i) * 0.05));
    levels(sine.data(), sine.size(), lo, hi);
    CHECK_NEAR((lo + hi) / 2.0f, 1.0, 0.05);
    CHECK(hi - lo > 2.0f);
    // Not-a-number points are skipped.
    std::vector<float> nan = {0.0f, 0.0f, std::nanf(""), 3.3f, 3.3f, 0.0f, 3.3f};
    levels(nan.data(), nan.size(), lo, hi);
    CHECK_NEAR(lo, 0.0, 0.01);
    CHECK_NEAR(hi, 3.3, 0.01);
}

// One short burst in a long idle record: the line is low for 0.2% of it, or
// 0.01% (one character), and the threshold must still sit between the levels.
// (Percentiles of the whole record put both levels on the idle one.)
TEST(levels_of_a_short_burst)
{
    const double dt = 1e-6;
    for (const char *msg : {"Hello decoder burst!", "U"}) {
        for (int points : {32768, 524288}) {
            UartGen g(115200);
            g.idle(1000);
            for (const char *p = msg; *p; ++p)
                g.ch(uint8_t(*p));
            g.idle(10);
            for (float noise : {0.0f, 0.03f}) {
                std::vector<float> v = g.s.sample(dt, points * dt);
                addNoise(v, noise);
                float thr = 0.0f;
                const Line l = autoDigitize(v, &thr);
                CHECK_NEAR(thr, 1.65, 0.1);
                Result r;
                decodeUart(l, dt, UartOptions{}, r);
                std::string got;
                for (const Event &e : r.events)
                    got += e.flags ? '?' : char(e.value);
                CHECK(got == msg);
            }
        }
    }
    // The same for a line that idles low with rare high pulses (WS2812, IR).
    std::vector<float> v(200000, 0.0f);
    for (size_t i = 100000; i < 100040; ++i)
        v[i] = 5.0f;
    addNoise(v, 0.02f);
    float lo = 0.0f, hi = 0.0f;
    levels(v.data(), v.size(), lo, hi);
    CHECK_NEAR(lo, 0.0, 0.02);
    CHECK_NEAR(hi, 5.0, 0.02);
}

// A lone spike far outside the logic levels does not move the threshold out
// of them; nor does the stride of the points matter (a clock that toggles
// every sample).
TEST(levels_with_spikes_and_fast_clocks)
{
    std::vector<float> v;
    for (int k = 0; k < 2000; ++k) {
        v.insert(v.end(), 60, 0.0f);
        v.insert(v.end(), 60, 3.3f);
    }
    v[1234] = 25.0f;
    v[77777] = -18.0f;
    float lo = 0.0f, hi = 0.0f;
    levels(v.data(), v.size(), lo, hi);
    CHECK_NEAR(lo, 0.0, 0.05);
    CHECK_NEAR(hi, 3.3, 0.05);
    std::vector<float> fast(524288);
    for (size_t i = 0; i < fast.size(); ++i)
        fast[i] = i & 1 ? 3.3f : 0.0f;
    levels(fast.data(), fast.size(), lo, hi);
    CHECK_NEAR(lo, 0.0, 0.01);
    CHECK_NEAR(hi, 3.3, 0.01);
    CHECK_EQ(autoDigitize(fast).edges.size(), fast.size() - 1);
}

TEST(uart_text)
{
    const double dt = 1e-6; // 1 MS/s: 8.68 samples a bit at 115200
    UartGen g(115200);
    g.idle(3);
    const char *text = "Hello, world";
    for (const char *p = text; *p; ++p)
        g.ch(uint8_t(*p));
    g.idle(3);
    Result r;
    decodeUart(digital(g.s, dt), dt, UartOptions{}, r);
    CHECK_EQ(r.events.size(), std::strlen(text));
    for (size_t i = 0; i < r.events.size() && i < std::strlen(text); ++i) {
        CHECK_EQ(r.events[i].value, uint8_t(text[i]));
        CHECK_EQ(r.events[i].flags, 0);
        CHECK(r.events[i].kind == uart::Data);
    }
    CHECK(r.notes.empty());
    if (r.events.empty())
        return;
    // The first start bit begins 3 bits in: at 26.04 us, sample 27.
    CHECK_EQ(r.events[0].start, 27);
    CHECK(r.textOf(r.events[0]).data == "0x48 'H'");
}

TEST(uart_beyond_512_events)
{
    const double dt = 1e-6;
    UartGen g(115200);
    g.idle(2);
    for (int i = 0; i < 3000; ++i)
        g.ch(uint32_t(i * 7) & 0xFF);
    g.idle(2);
    Result r;
    decodeUart(digital(g.s, dt), dt, UartOptions{}, r);
    CHECK_EQ(r.events.size(), 3000);
    int wrong = 0;
    for (size_t i = 0; i < r.events.size(); ++i)
        wrong += r.events[i].value != ((i * 7) & 0xFF) || r.events[i].flags;
    CHECK_EQ(wrong, 0);
}

// Back-to-back characters with no idle gap, the record starting inside a
// start bit: data-bit edges look like start bits until the decoder finds the
// alignment that reads without errors. A framing error later must not lose it.
TEST(uart_starts_inside_traffic)
{
    const double dt = 1e-7; // 86.8 samples a bit
    UartGen g(115200);
    const char *msg = "Hello OpenOSC desktop decoder! ";
    for (int i = 0; i < 120; ++i)
        g.ch(uint8_t(msg[i % 31]), false, i == 60);
    Signal cut; // drop the first 0.3 bit: the record starts in 'H''s start bit
    for (auto &sg : g.s.segs)
        if (sg.first > 0.3 * g.bit)
            cut.segs.push_back({sg.first - 0.3 * g.bit, sg.second});
    cut.t = g.s.t - 0.3 * g.bit;
    Result r;
    decodeUart(digital(cut, dt), dt, UartOptions{}, r);
    CHECK_EQ(r.notes.size(), 1);
    // 'H' is cut; the character after the low stop bit (i == 61) has no
    // falling edge to start on (its start bit joins the low stop bit), so a
    // receiver loses it too. Everything else reads.
    std::string want, got;
    for (int i = 1; i < 120; ++i)
        if (i != 61)
            want += msg[i % 31];
    int errors = 0;
    for (const Event &e : r.events) {
        got += char(e.value);
        errors += (e.flags & ErrorFlags) != 0;
    }
    CHECK(got == want);
    CHECK_EQ(errors, 1); // the stop bit sent low
    CHECK(!r.events.empty() && (r.events[0].flags & Ambiguous));
    CHECK(r.events.size() > 59 && (r.events[59].flags & FramingError));
}

TEST(uart_parity_and_framing)
{
    const double dt = 1.0 / 100e3; // 10.4 samples a bit at 9600
    UartGen g(9600);
    g.n = 7;
    g.parity = Parity::Even;
    g.idle(2);
    g.ch('A');
    g.ch('B', true); // wrong parity
    g.ch('C', false, true); // stop bit low
    g.idle(2);
    g.ch('D');
    g.idle(2);
    UartOptions o;
    o.baud = 9600;
    o.dataBits = 7;
    o.parity = Parity::Even;
    Result r;
    decodeUart(digital(g.s, dt), dt, o, r);
    CHECK_EQ(r.events.size(), 4);
    if (r.events.size() != 4)
        return;
    CHECK_EQ(r.events[0].value, 'A');
    CHECK_EQ(r.events[0].flags, 0);
    CHECK_EQ(r.events[1].value, 'B');
    CHECK_EQ(r.events[1].flags, ParityError);
    CHECK_EQ(r.events[2].value, 'C');
    CHECK_EQ(r.events[2].flags, FramingError);
    CHECK_EQ(r.events[3].value, 'D');
    CHECK_EQ(r.events[3].flags, 0);
}

TEST(uart_break_and_glitch)
{
    const double dt = 1e-6;
    UartGen g(115200);
    g.idle(2);
    g.ch('x');
    g.s.hold(false, 0.3 * g.bit); // a glitch shorter than half a bit
    g.idle(2);
    g.s.hold(false, 30 * g.bit); // a break: low for three characters
    g.idle(2);
    g.ch('y');
    g.idle(2);
    Result r;
    decodeUart(digital(g.s, dt), dt, UartOptions{}, r);
    CHECK_EQ(r.events.size(), 3);
    if (r.events.size() != 3)
        return;
    CHECK_EQ(r.events[0].value, 'x');
    CHECK(r.events[1].kind == uart::Break);
    CHECK_EQ(r.events[1].flags, 0);
    CHECK(double(r.events[1].end - r.events[1].start) * dt > 29 * g.bit);
    CHECK_EQ(r.events[2].value, 'y');
    CHECK_EQ(r.events[2].flags, 0);
}

TEST(uart_options_and_edges)
{
    const double dt = 1e-6;
    UartGen g(50000); // 20 samples a bit
    g.n = 9;
    g.stops = 2.0;
    g.msbFirst = true;
    g.idle(2);
    g.ch(0x1A5);
    g.ch(0x0FF);
    g.idle(2);
    g.ch(0x155); // cut: the record ends inside it
    UartOptions o;
    o.baud = 50000;
    o.dataBits = 9;
    o.stopBits = 2.0;
    o.msbFirst = true;
    Result r;
    const double total = g.s.t - 5.5 * g.bit; // stop 5.5 bits before its end
    decodeUart(digital(g.s, dt, total), dt, o, r);
    CHECK_EQ(r.events.size(), 3);
    if (r.events.size() != 3)
        return;
    CHECK_EQ(r.events[0].value, 0x1A5);
    CHECK_EQ(r.events[0].bits, 9);
    CHECK_EQ(r.events[1].value, 0x0FF);
    CHECK_EQ(r.events[2].flags, Partial);
    CHECK_EQ(r.events[2].bits, 5); // 6.5 bits fit: the start bit and five data bits' middles
    CHECK_EQ(r.events[2].value, 0x155 >> 4); // MSB first: the top five bits
    CHECK(r.textOf(r.events[0]).data == "0x1A5");

    // Under four samples a bit: a note; under two: nothing decoded.
    UartGen slow(115200);
    slow.idle(2);
    slow.ch('z');
    slow.idle(2);
    Result r3;
    const double dt3 = 1.0 / 400e3; // 3.5 samples a bit
    decodeUart(digital(slow.s, dt3), dt3, UartOptions{}, r3);
    CHECK_EQ(r3.notes.size(), 1);
    Result r1;
    const double dt1 = 1.0 / 200e3; // 1.7 samples a bit
    decodeUart(digital(slow.s, dt1), dt1, UartOptions{}, r1);
    CHECK_EQ(r1.events.size(), 0);
    CHECK_EQ(r1.notes.size(), 1);
}

// ---- I2C ----
// Built a quarter bit at a time: SDA changes in the middle of SCL low.
struct I2cGen {
    Signal scl, sda;
    double q; // quarter of a bit
    bool c = true, d = true;
    explicit I2cGen(double hz) : q(0.25 / hz) {}
    void step(bool clk, bool data)
    {
        c = clk;
        d = data;
        scl.hold(c, q);
        sda.hold(d, q);
    }
    void idle() { step(true, true); step(true, true); }
    void start()
    {
        step(true, true);
        step(true, false); // SDA falls, SCL high
        step(false, false);
    }
    void repeatedStart()
    {
        step(false, true);
        step(true, true);
        step(true, false);
        step(false, false);
    }
    void bit(bool b)
    {
        step(false, b);
        step(true, b);
        step(true, b);
        step(false, b);
    }
    void byte(uint8_t v, bool ack)
    {
        for (int k = 7; k >= 0; --k)
            bit((v >> k) & 1);
        bit(!ack);
    }
    void stop()
    {
        step(false, false);
        step(true, false);
        step(true, true); // SDA rises, SCL high
    }
};

TEST(i2c_write_then_read)
{
    const double dt = 1.0 / 4e6; // 4 MS/s at 100 kHz: 10 samples a quarter bit
    I2cGen g(100e3);
    g.idle();
    g.start();
    g.byte(0x50 << 1, true);  // address 0x50, write
    g.byte(0x00, true);
    g.byte(0xAB, false);      // the slave refuses it
    g.repeatedStart();
    g.byte((0x50 << 1) | 1, true); // read
    g.byte(0x5A, false);           // master NACKs the last byte
    g.stop();
    g.idle();
    Result r;
    decodeI2c(digital(g.scl, dt), digital(g.sda, dt), dt, r);
    const uint8_t want[] = {i2c::Start,   i2c::Address, i2c::Data, i2c::Data, i2c::Restart,
                            i2c::Address, i2c::Data,    i2c::Stop};
    CHECK_EQ(r.events.size(), 8);
    for (size_t i = 0; i < 8 && i < r.events.size(); ++i)
        CHECK(r.events[i].kind == want[i]);
    if (r.events.size() == 8) {
        CHECK_EQ(r.events[1].value, 0x50);
        CHECK(!r.events[1].aux);
        CHECK_EQ(r.events[1].flags, 0);
        CHECK_EQ(r.events[2].value, 0x00);
        CHECK_EQ(r.events[2].flags, 0);
        CHECK_EQ(r.events[3].value, 0xAB);
        CHECK_EQ(r.events[3].flags, Nack);
        CHECK_EQ(r.events[5].value, 0x50);
        CHECK(r.events[5].aux);
        CHECK_EQ(r.events[6].value, 0x5A);
        CHECK_EQ(r.events[6].flags, EndNack); // the master ends its read: not an error
        CHECK(!(r.events[6].flags & ErrorFlags));
        CHECK(r.textOf(r.events[6]).data.find("NACK") != std::string::npos);
        for (size_t i = 1; i < 8; ++i)
            CHECK(r.events[i].start >= r.events[i - 1].start);
        CHECK(r.events[2].end > r.events[2].start);
        CHECK(r.textOf(r.events[1]).label == "W 50");
    }
    CHECK(r.notes.empty());
}

TEST(i2c_mid_transfer_and_cut_byte)
{
    const double dt = 1.0 / 4e6;
    I2cGen g(100e3);
    g.bit(1); // clocks before any START
    g.bit(0);
    g.idle();
    g.start();
    g.byte(0x3C << 1, true);
    g.bit(1); // three bits of a byte, then STOP
    g.bit(0);
    g.bit(1);
    g.stop();
    g.idle();
    Result r;
    decodeI2c(digital(g.scl, dt), digital(g.sda, dt), dt, r);
    CHECK_EQ(r.events.size(), 4); // START, address, the cut byte, STOP
    if (r.events.size() == 4) {
        CHECK_EQ(r.events[1].value, 0x3C);
        CHECK(r.events[2].kind == i2c::Data);
        CHECK_EQ(r.events[2].bits, 3);
        CHECK_EQ(r.events[2].value, 0x5);
        CHECK_EQ(r.events[2].flags, FramingError | Partial);
        CHECK(r.events[3].kind == i2c::Stop);
    }
    CHECK_EQ(r.notes.size(), 1); // clocks before the first START
}

// ---- SPI ----
struct SpiGen {
    Signal clk, data;
    double half;
    int mode;
    explicit SpiGen(double hz, int m) : half(0.5 / hz), mode(m) {}
    bool cpol() const { return mode >> 1; }
    bool cpha() const { return mode & 1; }
    void idle(double seconds)
    {
        clk.hold(cpol(), seconds);
        data.hold(false, seconds);
    }
    // One word, MSB first unless lsb. As a real device does, the data changes
    // on the shift edge: CPHA 0 sets each bit half a clock before its leading
    // (read) edge and changes it on the trailing edge; CPHA 1 sets it on the
    // leading edge and it is read on the trailing edge. Reading on the wrong
    // edge then gives the neighbouring bit or a change on the read sample.
    void word(uint32_t v, int bits, bool lsb = false)
    {
        auto bitOf = [&](int k) { return k < bits ? bool(lsb ? (v >> k) & 1 : (v >> (bits - 1 - k)) & 1) : false; };
        clk.hold(cpol(), half / 2); // setup before the first leading edge
        data.hold(cpha() ? !bitOf(0) : bitOf(0), half / 2);
        for (int k = 0; k < bits; ++k) {
            clk.hold(!cpol(), half); // leading edge at its start
            clk.hold(cpol(), half);  // trailing edge at its start
            if (!cpha()) {
                data.hold(bitOf(k), half);
                data.hold(k + 1 < bits ? bitOf(k + 1) : !bitOf(k), half);
            } else {
                data.hold(bitOf(k), half);
                data.hold(bitOf(k), half);
            }
        }
    }
};

TEST(spi_modes)
{
    const double dt = 1.0 / 10e6; // 10 MS/s at 500 kHz: 20 samples a bit
    for (int mode = 0; mode < 4; ++mode) {
        SpiGen g(500e3, mode);
        g.idle(20e-6);
        g.word(0xA5, 8);
        g.word(0x3C, 8);
        g.idle(50e-6);
        g.word(0x81, 8);
        g.idle(20e-6);
        SpiOptions o;
        o.mode = mode;
        Result r;
        decodeSpi(digital(g.clk, dt), digital(g.data, dt), dt, o, r);
        CHECK_EQ(r.events.size(), 3);
        if (r.events.size() == 3) {
            CHECK_EQ(r.events[0].value, 0xA5);
            CHECK_EQ(r.events[1].value, 0x3C);
            CHECK_EQ(r.events[2].value, 0x81);
            CHECK_EQ(r.events[0].flags | r.events[1].flags | r.events[2].flags, 0);
            CHECK(r.events[0].end <= r.events[1].start);
        }
        CHECK(r.notes.empty());
    }
}

TEST(spi_words_partial_and_mode_check)
{
    const double dt = 1.0 / 10e6;
    SpiGen g(500e3, 0);
    g.idle(20e-6);
    g.word(0xABC, 12, true); // 12-bit LSB first
    g.idle(50e-6);
    g.word(0x5, 3); // three clocks, then a pause: a partial word
    g.idle(50e-6);
    SpiOptions o;
    o.bits = 12;
    o.msbFirst = false;
    Result r;
    decodeSpi(digital(g.clk, dt), digital(g.data, dt), dt, o, r);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() == 2) {
        CHECK_EQ(r.events[0].value, 0xABC);
        CHECK_EQ(r.events[0].bits, 12);
        CHECK_EQ(r.events[1].bits, 3);
        CHECK_EQ(r.events[1].flags, Partial);
        CHECK(r.textOf(r.events[0]).data == "0xABC");
    }
    // Mode 0 chosen for a clock that idles high (mode 3 signal): noted.
    SpiGen h(500e3, 3);
    h.idle(20e-6);
    h.word(0x42, 8);
    h.idle(20e-6);
    Result r2;
    decodeSpi(digital(h.clk, dt), digital(h.data, dt), dt, SpiOptions{}, r2);
    CHECK_EQ(r2.notes.size(), 1);
}

// ---- regressions ----
// Two lines built sample by sample: transitions land on exact samples, so
// two lines can change on the same one (tests/check.h's Signal cannot say).
struct Samples {
    std::vector<float> a, b;
    void push(bool la, bool lb, int n)
    {
        a.insert(a.end(), size_t(n), la ? 3.3f : 0.0f);
        b.insert(b.end(), size_t(n), lb ? 3.3f : 0.0f);
    }
    Line lineA() const { return digitize(a.data(), a.size(), 1.65f, 0.2f); }
    Line lineB() const { return digitize(b.data(), b.size(), 1.65f, 0.2f); }
};

// SDA takes its next bit on the very sample SCL falls (a hold time under one
// sample interval, as most masters have at 10 samples a bit): a data change,
// not a START or a STOP.
TEST(i2c_sda_changes_on_the_scl_fall_sample)
{
    Samples s; // a = SCL, b = SDA
    s.push(1, 1, 10);
    s.push(1, 0, 5); // START
    auto byte = [&](uint8_t v, bool ack) {
        for (int k = 8; k >= 0; --k) {
            const bool b = k ? (v >> (k - 1)) & 1 : !ack;
            s.push(0, b, 5); // SCL falls, SDA changes: the same sample
            s.push(1, b, 5);
        }
    };
    byte(0x50 << 1, true);
    byte(0xA5, true);
    byte(0x5A, false);
    s.push(0, 0, 5);
    s.push(1, 0, 5);
    s.push(1, 1, 10); // STOP
    Result r;
    decodeI2c(s.lineA(), s.lineB(), 1e-6, r);
    CHECK_EQ(r.events.size(), 5); // START, address, two bytes, STOP
    if (r.events.size() == 5) {
        CHECK(r.events[0].kind == i2c::Start);
        CHECK(r.events[1].kind == i2c::Address);
        CHECK_EQ(r.events[1].value, 0x50);
        CHECK_EQ(r.events[1].flags, 0);
        CHECK_EQ(r.events[2].value, 0xA5);
        CHECK_EQ(r.events[2].flags, 0);
        CHECK_EQ(r.events[3].value, 0x5A);
        CHECK_EQ(r.events[3].flags, Nack);
        CHECK(r.events[4].kind == i2c::Stop);
    }
    CHECK(r.notes.empty());
}

// The same on signals with times that are not whole samples: 100 kHz, SDA
// changing 300 ns after SCL falls, at 1 and 2 MS/s and two sampling phases.
TEST(i2c_hold_time_under_a_sample)
{
    for (double rate : {1e6, 2e6}) {
        for (double phase : {130e-9, 420e-9}) {
            Signal scl, sda;
            bool d = true;
            double t = 50e-6 + phase, lastC = 0.0, lastD = 0.0;
            bool c = true;
            auto setC = [&](bool v, double at) { scl.hold(c, at - lastC); lastC = at; c = v; };
            auto setD = [&](bool v, double at) { sda.hold(d, at - lastD); lastD = at; d = v; };
            setD(false, t); // START
            t += 5e-6;
            auto bit = [&](bool b) {
                setC(false, t);
                if (b != d)
                    setD(b, t + 300e-9);
                t += 5e-6;
                setC(true, t);
                t += 5e-6;
            };
            const uint8_t bytes[] = {0xA0, 0x00, 0xFF, 0x55, 0xAA, 0x81, 0x7E, 0x33};
            for (uint8_t v : bytes) {
                for (int k = 7; k >= 0; --k)
                    bit((v >> k) & 1);
                bit(false); // ACK
            }
            setC(false, t);
            if (d)
                setD(false, t + 300e-9);
            t += 5e-6;
            setC(true, t);
            t += 5e-6;
            setD(true, t); // STOP
            t += 50e-6;
            scl.hold(c, t - lastC);
            sda.hold(d, t - lastD);
            const double dt = 1.0 / rate;
            Result r;
            decodeI2c(digital(scl, dt, t), digital(sda, dt, t), dt, r);
            CHECK_EQ(r.events.size(), 10); // START, 8 bytes, STOP
            int wrong = 0;
            for (size_t i = 1; i + 1 < r.events.size() && i <= 8; ++i) {
                const Event &e = r.events[i];
                const uint32_t want = i == 1 ? uint32_t(bytes[0] >> 1) : uint32_t(bytes[i - 1]);
                wrong += e.value != want || (e.flags & (ErrorFlags | Partial)) != 0;
            }
            CHECK_EQ(wrong, 0);
        }
    }
}

// SDA changing on the very sample SCL rises: the bit read is a guess, and its
// byte says so.
TEST(i2c_sda_changes_on_the_scl_rise_sample)
{
    Samples s;
    s.push(1, 1, 10);
    s.push(1, 0, 5); // START
    s.push(0, 0, 5);
    auto byte = [&](uint8_t v, bool ack, bool late) {
        for (int k = 8; k >= 0; --k) {
            const bool b = k ? (v >> (k - 1)) & 1 : !ack;
            if (!late)
                s.push(0, b, 2); // set up two samples before the rise
            s.push(1, b, 5);     // late: changes on the rise sample itself
            s.push(0, b, late ? 5 : 3);
        }
    };
    byte(0x50 << 1, true, false);
    byte(0xA5, true, true);
    byte(0x3C, true, false);
    s.push(0, 0, 5);
    s.push(1, 0, 5);
    s.push(1, 1, 10); // STOP
    Result r;
    decodeI2c(s.lineA(), s.lineB(), 1e-6, r);
    CHECK_EQ(r.events.size(), 5);
    if (r.events.size() == 5) {
        CHECK_EQ(r.events[1].value, 0x50);
        CHECK_EQ(r.events[1].flags, 0);
        CHECK_EQ(r.events[2].value, 0xA5);
        CHECK_EQ(r.events[2].flags, Ambiguous);
        CHECK_EQ(r.events[3].value, 0x3C);
        CHECK_EQ(r.events[3].flags, 0);
    }
}

// A byte cut by a STOP has no acknowledge bit and, as an address, no R/W bit:
// its text must not claim either.
TEST(i2c_text_of_a_cut_byte)
{
    I2cGen g(100e3);
    g.idle();
    g.start();
    g.bit(1); // three address bits, then STOP
    g.bit(0);
    g.bit(1);
    g.stop();
    g.idle();
    g.start();
    g.byte(0x3C << 1, true);
    g.bit(1);
    g.bit(1);
    g.stop();
    g.idle();
    const double dt = 1.0 / 4e6;
    Result r;
    decodeI2c(digital(g.scl, dt), digital(g.sda, dt), dt, r);
    CHECK_EQ(r.events.size(), 7); // S, cut address, P, S, address, cut data, P
    if (r.events.size() == 7) {
        const Text a = r.textOf(r.events[1]), d = r.textOf(r.events[5]);
        CHECK(r.events[1].kind == i2c::Address);
        CHECK_EQ(r.events[1].flags, FramingError | Partial);
        CHECK(a.data == "0x5 (3 bits)");
        CHECK(a.label == "5");
        CHECK(d.data == "0x3 (2 bits)");
        CHECK(r.textOf(r.events[4]).data == "write 0x3C ACK");
    }
}

// A word after a pause starts at its own first clock edge, in every mode
// (modes 0 and 2 have a trailing edge after the last bit of the word before).
TEST(spi_word_start_after_a_pause)
{
    const double dt = 1.0 / 10e6;
    for (int mode = 0; mode < 4; ++mode) {
        SpiGen g(500e3, mode);
        g.idle(20e-6);
        g.word(0xA5, 8);
        g.idle(500e-6);
        g.word(0x81, 8);
        g.idle(20e-6);
        SpiOptions o;
        o.mode = mode;
        Result r;
        decodeSpi(digital(g.clk, dt), digital(g.data, dt), dt, o, r);
        CHECK_EQ(r.events.size(), 2);
        if (r.events.size() == 2) {
            CHECK_EQ(r.events[1].value, 0x81);
            // 20 us + 16.5 us of word + 500 us of idle + half a clock: sample 5370.
            CHECK(r.events[1].start >= 5365 && r.events[1].start <= 5375);
            CHECK(r.events[1].end - r.events[1].start < 200); // 16 us, not 516
            CHECK(r.events[0].end <= r.events[1].start);
        }
    }
}

// A slow clock: the default word gap follows the clock, so 20 kHz reads as
// words and not as one bit a word. A fixed gap shorter than the clock's own
// half period cannot work and says so.
TEST(spi_slow_clock)
{
    const double dt = 1e-6;
    SpiGen g(20e3, 0); // 25 us a half period
    g.idle(200e-6);
    g.word(0xA5, 8);
    g.word(0x3C, 8);
    g.idle(400e-6);
    g.word(0x0F, 8);
    g.idle(200e-6);
    Result r;
    decodeSpi(digital(g.clk, dt), digital(g.data, dt), dt, SpiOptions{}, r);
    CHECK_EQ(r.events.size(), 3);
    if (r.events.size() == 3) {
        CHECK_EQ(r.events[0].value, 0xA5);
        CHECK_EQ(r.events[1].value, 0x3C);
        CHECK_EQ(r.events[2].value, 0x0F);
        CHECK_EQ(r.events[0].flags | r.events[1].flags | r.events[2].flags, 0);
    }
    CHECK(r.notes.empty());
    SpiOptions fixed;
    fixed.gap = 10e-6;
    Result r2;
    decodeSpi(digital(g.clk, dt), digital(g.data, dt), dt, fixed, r2);
    CHECK_EQ(r2.notes.size(), 1);
}

// The waveform strip finds the events in view with a binary search on their
// start: every decoder must give them in start order, inside the record, on
// any input.
TEST(events_in_start_order_on_garbage)
{
    const size_t n = 60000;
    for (int maxRun : {1, 3, 8, 40}) {
        std::vector<float> va(n), vb(n);
        uint32_t x = 12345u + uint32_t(maxRun);
        auto fill = [&](std::vector<float> &v) {
            bool level = true;
            size_t i = 0;
            while (i < n) {
                x = x * 1664525u + 1013904223u;
                const int run = 1 + int((x >> 16) % uint32_t(maxRun));
                for (int k = 0; k < run && i < n; ++k)
                    v[i++] = level ? 3.3f : 0.0f;
                level = !level;
            }
        };
        fill(va);
        fill(vb);
        const Line a = digitize(va.data(), n, 1.65f, 0.2f), b = digitize(vb.data(), n, 1.65f, 0.2f);
        auto bad = [&](const Result &r) {
            int count = 0;
            for (size_t i = 0; i < r.events.size(); ++i) {
                const Event &e = r.events[i];
                count += (i && e.start < r.events[i - 1].start) || e.start < 0 || e.end < e.start ||
                         e.end > int64_t(n);
            }
            return count;
        };
        for (double spb : {2.5, 4.0, 8.7}) {
            UartOptions o;
            o.baud = 1.0 / (spb * 1e-6);
            Result r;
            decodeUart(a, 1e-6, o, r);
            CHECK_EQ(bad(r), 0);
        }
        Result ri;
        decodeI2c(a, b, 1e-6, ri);
        CHECK(maxRun == 1 || !ri.events.empty()); // runs of 1: both lines toggle together
        CHECK_EQ(bad(ri), 0);
        for (int mode = 0; mode < 4; ++mode) {
            SpiOptions o;
            o.mode = mode;
            Result r;
            decodeSpi(a, b, 1e-6, o, r);
            CHECK(!r.events.empty());
            CHECK_EQ(bad(r), 0);
        }
    }
}
