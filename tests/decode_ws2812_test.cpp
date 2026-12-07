// WS2812 decoder (core/decode_ws2812.cpp). Most cases build the DIN line in
// whole samples, 10 ns a sample (100 MS/s), so pulse widths sit exactly on the
// limits under test. A bit here has the WS2812B datasheet's times: a 0 is
// 400 ns high and 850 ns low, a 1 is 800 ns high and 450 ns low; a reset is
// 60 us of low.
#include "check.h"
#include "core/decode_ws2812.h"

#include <cstring>
#include <string>
#include <vector>

using namespace dec;

namespace {
constexpr uint16_t Problems = ErrorFlags | Ambiguous | NotChecked | Partial | Note;

// A line idling low, in whole samples. `unit`: nanoseconds a sample.
struct Wave {
    std::vector<uint8_t> levels;
    uint32_t unit = 10;
    void hold(int level, uint32_t ns) { levels.insert(levels.end(), ns / unit, uint8_t(level)); }
    void reset(uint32_t ns = 60000) { hold(0, ns); }
    void pulse(uint32_t high, uint32_t low)
    {
        hold(1, high);
        hold(0, low);
    }
    void bit(int value)
    {
        if (value)
            pulse(800, 450);
        else
            pulse(400, 850);
    }
    void bits(uint32_t value, unsigned count)
    {
        for (unsigned i = count; i-- > 0;)
            bit((value >> i) & 1);
    }
    void led(uint8_t green, uint8_t red, uint8_t blue) { bits(uint32_t(green) << 16 | uint32_t(red) << 8 | blue, 24); }
    int64_t points() const { return int64_t(levels.size()); }
    double dt() const { return unit * 1e-9; }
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
    decodeWs2812(w.line(), w.dt(), r);
    return r;
}

bool isLed(const Result &r, size_t i, unsigned number, uint8_t green, uint8_t red, uint8_t blue)
{
    if (i >= r.events.size())
        return false;
    const Event &e = r.events[i];
    const uint8_t *p = r.payload(e);
    return e.kind == ws2812::Led && e.aux == number && e.bits == 24 && e.count == 3 && p && p[0] == green &&
           p[1] == red && p[2] == blue && e.value == (uint32_t(green) << 16 | uint32_t(red) << 8 | blue);
}

// One LED made of 24 pulses of the same shape, between two resets.
Result same(uint32_t high, uint32_t low)
{
    Wave w;
    w.reset();
    for (unsigned i = 0; i < 24; ++i)
        w.pulse(high, low);
    w.reset();
    return decode(w);
}
} // namespace

TEST(ws2812_leds_in_two_refresh_cycles)
{
    Wave w;
    w.reset();
    w.led(0x12, 0x34, 0x56);
    w.led(0x00, 0xFF, 0x80);
    w.led(0xA5, 0x5A, 0x01);
    w.reset();
    w.led(0xC3, 0x3C, 0x0F);
    w.reset();
    const Result r = decode(w);
    CHECK_EQ(r.events.size(), 4);
    CHECK(isLed(r, 0, 1, 0x12, 0x34, 0x56)); // green, red, blue, each MSB first
    CHECK(isLed(r, 1, 2, 0x00, 0xFF, 0x80));
    CHECK(isLed(r, 2, 3, 0xA5, 0x5A, 0x01));
    CHECK(isLed(r, 3, 1, 0xC3, 0x3C, 0x0F)); // the reset starts the count again
    for (const Event &e : r.events)
        CHECK_EQ(e.flags & Problems, 0);
    CHECK(r.notes.empty());
    if (r.events.size() == 4) {
        CHECK_EQ(r.events[0].start, 6000);             // the first rise
        CHECK_EQ(r.events[0].end, 6000 + 24 * 125);    // the next LED's first rise
        CHECK_EQ(r.events[1].start, 6000 + 24 * 125);
        CHECK_EQ(r.events[2].end, 6000 + 3 * 24 * 125 - 45); // its last fall: a reset follows
    }
}

// The older WS2812's own times: a 0 is 350 ns high and 800 ns low, a 1 is
// 700 ns high and 600 ns low.
TEST(ws2812_older_ws2812_times)
{
    Wave w;
    w.reset();
    for (unsigned i = 24; i-- > 0;) {
        if ((0x1234A5u >> i) & 1)
            w.pulse(700, 600);
        else
            w.pulse(350, 800);
    }
    w.reset();
    const Result r = decode(w);
    CHECK_EQ(r.events.size(), 1);
    CHECK(isLed(r, 0, 1, 0x12, 0x34, 0xA5));
    if (!r.events.empty())
        CHECK_EQ(r.events[0].flags & Problems, 0);
}

// 0.6 us of high or more is a 1. Inside 0.4 us +-150 ns and 0.8 us +-150 ns
// nothing is flagged; between the two (0.55..0.65 us) the bit is Ambiguous;
// under 0.25 us or over 0.95 us is a timing error.
TEST(ws2812_bit_value_by_the_high_time)
{
    const struct {
        uint32_t high;
        bool one, ambiguous, timing;
    } cases[] = {{250, false, false, false}, {400, false, false, false}, {550, false, false, false},
                 {580, false, true, false},  {600, true, true, false},   {620, true, true, false},
                 {650, true, false, false},  {800, true, false, false},  {950, true, false, false},
                 {220, false, false, true},  {1000, true, false, true}};
    for (const auto &c : cases) {
        const Result r = same(c.high, 1250 - c.high);
        CHECK_EQ(r.events.size(), 1);
        if (r.events.size() != 1)
            continue;
        const Event &e = r.events[0];
        CHECK_EQ(e.value, c.one ? 0xFFFFFF : 0);
        CHECK_EQ(r.payload(e)[0], c.one ? 0xFF : 0x00);
        CHECK_EQ(r.payload(e)[2], c.one ? 0xFF : 0x00);
        if (((e.flags & Ambiguous) != 0) != c.ambiguous || ((e.flags & TimingError) != 0) != c.timing)
            std::printf("  high %u ns: flags %s\n", unsigned(c.high), flagText(e.flags).c_str());
        CHECK_EQ((e.flags & Ambiguous) != 0, c.ambiguous);
        CHECK_EQ((e.flags & TimingError) != 0, c.timing);
    }
}

// A bit, rise to rise, is 1.25 us +-600 ns.
TEST(ws2812_bit_length_limits)
{
    CHECK_EQ(same(400, 250).events[0].flags & TimingError, 0);  // 0.65 us
    CHECK(same(400, 220).events[0].flags & TimingError);        // 0.62 us
    CHECK_EQ(same(800, 1050).events[0].flags & TimingError, 0); // 1.85 us
    CHECK(same(800, 1100).events[0].flags & TimingError);       // 1.90 us
    const Result r = same(800, 20000);                          // 20 us of low: no reset, no bit
    CHECK(r.events[0].flags & TimingError);
    CHECK_EQ(r.payload(r.events[0])[1], 0xFF); // the bits are still read
}

TEST(ws2812_reset_length)
{
    for (const uint32_t low : {49990u, 50000u, 60000u}) { // 50 us or more, to a sample (10 ns)
        Wave w;
        w.reset();
        w.led(1, 2, 3);
        w.hold(0, low - 450); // after the last bit's own low time
        w.led(4, 5, 6);
        w.reset();
        const Result r = decode(w);
        CHECK_EQ(r.events.size(), 2);
        CHECK(isLed(r, 1, 1, 4, 5, 6)); // a new cycle
    }
    Wave w; // 40 us: the same cycle goes on
    w.reset();
    w.led(1, 2, 3);
    w.hold(0, 40000);
    w.led(4, 5, 6);
    w.reset();
    const Result r = decode(w);
    CHECK_EQ(r.events.size(), 2);
    CHECK(isLed(r, 1, 2, 4, 5, 6));
    if (!r.events.empty())
        CHECK(r.events[0].flags & TimingError); // the bit before the gap was too long
}

TEST(ws2812_led_cut_short_by_a_reset)
{
    Wave w;
    w.reset();
    w.led(1, 2, 3);
    w.bits(0xABCDE, 20); // twenty of the second LED's bits
    w.reset();
    w.led(4, 5, 6);
    w.reset();
    const Result r = decode(w);
    CHECK_EQ(r.events.size(), 3);
    if (r.events.size() != 3)
        return;
    const Event &e = r.events[1];
    CHECK(e.flags & FramingError);
    CHECK_EQ(e.aux, 2);
    CHECK_EQ(e.bits, 20);
    CHECK_EQ(e.value, 0xABCDE);
    CHECK_EQ(e.count, 2); // the whole bytes
    CHECK_EQ(r.payload(e)[0], 0xAB);
    CHECK_EQ(r.payload(e)[1], 0xCD);
    CHECK(isLed(r, 2, 1, 4, 5, 6));
    CHECK_EQ(r.events[2].flags & Problems, 0);
    CHECK(r.textOf(e).data == "LED 2  20 of 24 bits  AB CD");
}

TEST(ws2812_record_edges)
{
    Wave open; // idle after the last LED, but no reset before the record ends
    open.reset();
    open.led(1, 2, 3);
    open.hold(0, 10000);
    Result r = decode(open);
    CHECK_EQ(r.events.size(), 1);
    CHECK(isLed(r, 0, 1, 1, 2, 3));
    if (!r.events.empty()) {
        CHECK(r.events[0].flags & Note);
        CHECK_EQ(r.events[0].flags & Partial, 0);
    }

    Wave inside; // Partial at the record end: it ends in the high time of a bit
    inside.reset();
    inside.led(1, 2, 3);
    inside.bits(0x5, 4);
    inside.hold(1, 300);
    r = decode(inside);
    CHECK_EQ(r.events.size(), 2);
    CHECK(isLed(r, 0, 1, 1, 2, 3));
    if (r.events.size() == 2) {
        CHECK(r.events[1].flags & Partial);
        CHECK_EQ(r.events[1].bits, 4);
        CHECK_EQ(r.events[1].value, 0x5);
        CHECK_EQ(r.events[1].end, inside.points());
    }

    Wave low; // Partial at the record end, in a low time shorter than a reset
    low.reset();
    low.led(1, 2, 3);
    low.bits(0x3, 2);
    low.hold(0, 5000);
    r = decode(low);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() == 2) {
        CHECK_EQ(r.events[1].flags & (Partial | FramingError), Partial);
        CHECK_EQ(r.events[1].bits, 2);
    }

    Wave begins; // the record begins inside a cycle: where a LED starts is not known
    begins.hold(0, 300);
    begins.bits(0x12345, 20);
    begins.reset();
    const int64_t first = begins.points();
    begins.led(7, 8, 9);
    begins.reset();
    r = decode(begins);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() == 2) {
        CHECK(r.events[0].kind == ws2812::Fragment);
        CHECK(r.events[0].flags & Partial);
        CHECK_EQ(r.events[0].start, 30);
        CHECK(isLed(r, 1, 1, 7, 8, 9));
        CHECK_EQ(r.events[1].start, first);
        CHECK(r.textOf(r.events[0]).label == "..");
    }

    Wave midBit; // the record begins inside a bit's high time
    midBit.hold(1, 200);
    midBit.hold(0, 850);
    midBit.bits(0xFF, 8);
    midBit.reset();
    midBit.led(0x10, 0x20, 0x30);
    midBit.reset();
    r = decode(midBit);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() == 2) {
        CHECK(r.events[0].kind == ws2812::Fragment);
        CHECK_EQ(r.events[0].start, 0);
        CHECK(isLed(r, 1, 1, 0x10, 0x20, 0x30));
    }

    Wave never; // no reset in the whole record: one fragment, ended by the record
    never.hold(0, 300);
    never.bits(0xABCDEF, 24);
    r = decode(never);
    CHECK_EQ(r.events.size(), 1);
    if (r.events.size() == 1) {
        CHECK(r.events[0].kind == ws2812::Fragment);
        CHECK_EQ(r.events[0].end, never.points());
    }
}

TEST(ws2812_sample_rate_limits)
{
    Wave w; // 10 MS/s: 0.4 us are four samples
    w.unit = 100;
    w.reset();
    for (unsigned i = 24; i-- > 0;) {
        if ((0x1234A5u >> i) & 1)
            w.pulse(800, 500);
        else
            w.pulse(400, 900);
    }
    w.reset();
    Result r = decode(w);
    CHECK_EQ(r.events.size(), 1);
    CHECK(isLed(r, 0, 1, 0x12, 0x34, 0xA5)); // on clean edges it still reads
    CHECK_EQ(r.notes.size(), 1);

    Wave fast = w; // 12.5 MS/s: five samples in 0.4 us, no note
    fast.levels.clear();
    fast.unit = 80;
    fast.reset();
    for (unsigned i = 24; i-- > 0;) {
        if ((0x1234A5u >> i) & 1)
            fast.pulse(800, 480);
        else
            fast.pulse(400, 880);
    }
    fast.reset();
    r = decode(fast);
    CHECK(isLed(r, 0, 1, 0x12, 0x34, 0xA5));
    CHECK(r.notes.empty());

    Signal s; // 4 MS/s: under two samples in 0.4 us, nothing decoded
    s.hold(false, 60e-6);
    for (int i = 0; i < 24; ++i) {
        s.hold(true, 0.8e-6);
        s.hold(false, 0.45e-6);
    }
    s.hold(false, 60e-6);
    const double dt4 = 1.0 / 4e6;
    Result r4;
    decodeWs2812(digital(s, dt4), dt4, r4);
    CHECK_EQ(r4.events.size(), 0);
    CHECK_EQ(r4.notes.size(), 1);
    if (!r4.notes.empty())
        CHECK(r4.notes[0].find("nothing decoded") != std::string::npos);

    Result r0; // no sample rate: nothing at all
    decodeWs2812(w.line(), 0.0, r0);
    CHECK_EQ(r0.events.size(), 0);
    CHECK(r0.protocol == "WS2812");
}

TEST(ws2812_text)
{
    Wave w;
    w.reset();
    w.led(0x12, 0x34, 0x56);
    w.led(0x00, 0xFF, 0x80);
    w.reset();
    const Result r = decode(w);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() != 2)
        return;
    const Text t = r.textOf(r.events[1]);
    CHECK(t.type == "LED");
    CHECK(t.data == "LED 2  G 00 R FF B 80  RGB #FF0080"); // the LED number, then green, red, blue
    CHECK(t.label == "2");
}

// A 600-LED strip sampled as on the meter: 24 MS/s, so the bit times are not
// whole numbers of samples (0.4 us is 9.6 samples).
TEST(ws2812_600_led_strip)
{
    Signal s;
    s.hold(false, 80e-6);
    auto colour = [](unsigned i) { return (i * 0x9E3779B1u) >> 8 & 0xFFFFFFu; };
    for (unsigned i = 0; i < 600; ++i) {
        const uint32_t v = colour(i);
        for (int k = 23; k >= 0; --k) {
            const bool b = (v >> k) & 1;
            s.hold(true, b ? 0.8e-6 : 0.4e-6);
            s.hold(false, b ? 0.45e-6 : 0.85e-6);
        }
    }
    s.hold(false, 80e-6);
    const double dt = 1.0 / 24e6;
    Result r;
    decodeWs2812(digital(s, dt), dt, r);
    CHECK_EQ(r.events.size(), 600);
    int wrong = 0;
    for (size_t i = 0; i < r.events.size(); ++i) {
        const Event &e = r.events[i];
        wrong += e.value != colour(unsigned(i)) || e.aux != i + 1 || e.bits != 24 || e.flags != 0;
    }
    CHECK_EQ(wrong, 0);
    CHECK(r.notes.empty());
}
