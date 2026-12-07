// UART, I2C and SPI decoders on synthetic signals built from the protocol
// specifications (tests/check.h: Signal, digital()).
#include "check.h"
#include "core/decode_i2c.h"
#include "core/decode_spi.h"
#include "core/decode_uart.h"

#include <cmath>
#include <cstring>
#include <string>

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
    CHECK(!inv.edges[0].high);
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
    CHECK(r.events[0].flags & Ambiguous);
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
        CHECK_EQ(r.events[6].flags, Nack);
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
