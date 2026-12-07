// MDIO decoder (core/decode_mdio.cpp) on synthetic MDC and MDIO lines: 20
// samples a clock period, MDIO set 5 samples after MDC falls and latched when
// it rises 5 samples later. The example frames are TI DP83848 (SNLS266E)
// Figures 6-2 and 6-3.
#include "check.h"
#include "core/decode_mdio.h"

#include <string>

using namespace dec;

namespace {
constexpr uint16_t Problems = ErrorFlags | NotChecked | Note | Partial | Ambiguous;
const double Dt = 1e-8; // 100 MS/s: MDC at 5 MHz
// Figure 6-2, read: start, op, PHY address 0Ch, register 00h (BMCR),
// turnaround (Z0; Z is the pullup's 1), data 3100h.
const char ReadFrame[] = "01" "10" "01100" "00000" "10" "0011000100000000";
// Figure 6-3, write: the same PHY and register, turnaround 10, data 0000h.
const char WriteFrame[] = "01" "01" "01100" "00000" "10" "0000000000000000";

struct Bus {
    Line mdc, mdio;
    int64_t t = 1000, half = 10;
    bool clock = false, data = true;
    explicit Bus(bool initialData = true) : data(initialData)
    {
        mdc.initial = false;
        mdio.initial = initialData;
    }
    static void set(Line &l, bool &now, bool level, int64_t at)
    {
        if (now == level)
            return;
        now = level;
        l.edges.push_back({at, level});
    }
    // One clock period: MDIO set while MDC is low, latched at its rising edge.
    void bit(int value, int64_t dataDelay = 5)
    {
        set(mdio, data, value != 0, t + dataDelay);
        set(mdc, clock, true, t + half);
        set(mdc, clock, false, t + 2 * half);
        t += 2 * half;
    }
    void bits(const char *s)
    {
        for (; *s; ++s)
            bit(*s == '1');
    }
    void ones(unsigned n)
    {
        for (unsigned i = 0; i < n; ++i)
            bit(1);
    }
    void pause(int64_t samples) { t += samples; }
    // The rising edge of the bit sent `k` bits from now.
    int64_t rise(unsigned k) const { return t + int64_t(k) * 2 * half + half; }
};

Result decode(Bus b, int window = 0)
{
    b.mdc.samples = b.mdio.samples = b.t + 1000;
    MdioOptions o;
    o.window = window;
    Result r;
    decodeMdio(b.mdc, b.mdio, Dt, o, r);
    return r;
}
} // namespace

TEST(mdio_ti_read_frame)
{
    Bus bus;
    bus.ones(32);
    const int64_t first = bus.rise(0);
    bus.bits(ReadFrame);
    const int64_t last = bus.t - bus.half; // the 16th data bit's rising edge
    bus.ones(4);
    const Result r = decode(bus);
    CHECK(r.protocol == "MDIO");
    CHECK_EQ(r.events.size(), 1);
    if (r.events.size() != 1)
        return;
    const Event &e = r.events[0];
    CHECK(e.kind == mdio::Frame);
    CHECK(mdio::whole(e));
    CHECK_EQ(mdio::phy(e), 0x0C);
    CHECK_EQ(mdio::reg(e), 0x00);
    CHECK_EQ(mdio::op(e), mdio::Read);
    CHECK_EQ(mdio::startBits(e), 1);
    CHECK_EQ(mdio::turnaround(e), 2);
    CHECK_EQ(mdio::preamble(e), 32);
    CHECK_EQ(e.value, 0x3100);
    CHECK_EQ(e.bits, 16);
    CHECK_EQ(e.start, first);
    CHECK_EQ(e.end, last + 1);
    CHECK_EQ(e.flags & Problems, 0);
    CHECK(mdio::direction(e) == 'R');
    CHECK(r.notes.empty());
}

TEST(mdio_ti_write_frame)
{
    Bus bus;
    bus.ones(32);
    bus.bits(WriteFrame);
    bus.ones(4);
    const Result r = decode(bus);
    CHECK_EQ(r.events.size(), 1);
    if (r.events.size() != 1)
        return;
    const Event &e = r.events[0];
    CHECK_EQ(mdio::op(e), mdio::Write);
    CHECK_EQ(mdio::phy(e), 0x0C);
    CHECK_EQ(mdio::turnaround(e), 2);
    CHECK_EQ(e.value, 0x0000);
    CHECK_EQ(e.flags & Problems, 0);
    CHECK(mdio::direction(e) == 'W');
}

// After the first frame one idle bit is enough (preamble suppression,
// 6.4.3.3); none is a framing error.
TEST(mdio_frames_without_preamble)
{
    Bus bus;
    bus.ones(32);
    bus.bits(ReadFrame);
    bus.ones(1);
    bus.bits("01" "01" "00001" "00100" "10" "1010101111001101"); // PHY 01h register 04h: ABCDh
    bus.bits(WriteFrame); // no idle bit before it
    bus.ones(2);
    const Result r = decode(bus);
    CHECK_EQ(r.events.size(), 3);
    if (r.events.size() != 3)
        return;
    CHECK_EQ(r.events[0].flags & Problems, 0);
    const Event &e = r.events[1];
    CHECK_EQ(mdio::phy(e), 0x01);
    CHECK_EQ(mdio::reg(e), 0x04);
    CHECK_EQ(e.value, 0xABCD);
    CHECK_EQ(mdio::preamble(e), 1);
    CHECK_EQ(e.flags & Problems, 0);
    CHECK(r.events[2].flags & FramingError);
}

// Before 32 ones or a whole frame, where a frame starts is not known: Ambiguous.
TEST(mdio_first_frame_without_preamble_is_ambiguous)
{
    Bus bus;
    bus.ones(3);
    bus.bits(ReadFrame);
    bus.ones(1);
    bus.bits(WriteFrame);
    bus.ones(2);
    const Result r = decode(bus);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() != 2)
        return;
    CHECK(r.events[0].flags & Ambiguous);
    CHECK_EQ(r.events[0].value, 0x3100);
    CHECK_EQ(r.events[1].flags & Problems, 0); // after a whole frame: aligned
}

TEST(mdio_frame_checks)
{
    const struct {
        const char *frame;
        uint16_t flags;
    } cases[] = {
        {"01" "10" "01100" "00000" "11" "1111111111111111", NoResponse},   // a read no PHY answered
        {"01" "00" "01100" "00000" "10" "0000000000000000", FramingError}, // op code 00
        {"01" "11" "01100" "00000" "10" "0000000000000000", FramingError}, // op code 11
        {"01" "01" "01100" "00000" "01" "0000000000000000", FramingError}, // a write turnaround of 01
        {"00" "01" "01100" "00000" "10" "0000000000000000", Note},         // start 00: clause 45
    };
    for (const auto &c : cases) {
        Bus bus;
        bus.ones(32);
        bus.bits(c.frame);
        bus.ones(4);
        const Result r = decode(bus);
        CHECK_EQ(r.events.size(), 1);
        if (r.events.size() != 1)
            continue;
        CHECK_EQ(r.events[0].flags & (ErrorFlags | Note), c.flags);
        CHECK(mdio::whole(r.events[0]));
    }
}

TEST(mdio_clock_pauses_end_nothing)
{
    Bus bus;
    bus.ones(32);
    bus.bits("01" "10" "01100" "00000");
    bus.pause(100000); // MDC stops inside the frame
    bus.bits("10" "0011000100000000");
    bus.pause(100000);
    bus.ones(4);
    const Result r = decode(bus);
    CHECK_EQ(r.events.size(), 1);
    if (r.events.size() == 1) {
        CHECK_EQ(r.events[0].value, 0x3100);
        CHECK_EQ(r.events[0].flags & Problems, 0);
    }
}

TEST(mdio_record_edges)
{
    Bus cut; // the record ends after 19 bits of the frame
    cut.ones(32);
    cut.bits("01" "10" "01100" "00000" "10" "001");
    const int64_t lastRise = cut.t - cut.half; // the 19th bit's rising edge
    const Result r = decode(cut);
    CHECK_EQ(r.events.size(), 1);
    if (r.events.size() == 1) {
        const Event &e = r.events[0];
        CHECK_EQ(e.end, lastRise + 1);
        CHECK(e.flags & Partial);
        CHECK_EQ(e.bits, 19);
        CHECK_EQ(e.value, 0x33011); // 0 1 10 01100 00000 10 001
        CHECK(!mdio::whole(e));
        CHECK_EQ(mdio::direction(e), 0);
        CHECK(r.textOf(e).data == "19 of 32 bits");
    }

    Bus begins(false); // the record begins inside a frame: zeros before the first idle bit are a fragment
    begins.bits("0000000");
    begins.ones(32);
    begins.bits(ReadFrame);
    begins.ones(2);
    const Result b = decode(begins);
    CHECK_EQ(b.events.size(), 2);
    if (b.events.size() == 2) {
        CHECK(b.events[0].kind == mdio::Fragment);
        CHECK(b.events[0].flags & Partial);
        CHECK_EQ(b.events[1].value, 0x3100);
        CHECK_EQ(b.events[1].flags & Problems, 0);
    }

    // A 1 inside the cut frame reads as an idle bit (preamble suppression
    // allows one), so a frame starts after it: Ambiguous, as its start is not
    // known. The frame after the preamble is read cleanly.
    Bus misread(false);
    misread.bits("0001000");
    misread.ones(32);
    misread.bits(ReadFrame);
    misread.ones(2);
    const Result m = decode(misread);
    CHECK_EQ(m.events.size(), 3);
    if (m.events.size() == 3) {
        CHECK(m.events[0].kind == mdio::Fragment);
        CHECK(m.events[1].flags & Ambiguous);
        CHECK_EQ(m.events[2].value, 0x3100);
        CHECK_EQ(m.events[2].flags & Problems, 0);
    }
}

// An MDIO edge within the window of a rising MDC edge: their order is not known.
TEST(mdio_data_edge_at_the_latch_is_ambiguous)
{
    Bus bus;
    bus.ones(32);
    bus.bits("01" "10" "01100" "00000" "10" "0011000");
    bus.bit(1, 8); // MDIO changes two samples before MDC rises
    bus.bits("00000000");
    bus.ones(2);
    const Result r = decode(bus, 2);
    CHECK_EQ(r.events.size(), 1);
    if (r.events.size() == 1)
        CHECK(r.events[0].flags & Ambiguous);
    const Result r1 = decode(bus, 1); // with a window of one sample, two apart are in order
    CHECK_EQ(r1.events.size(), 1);
    if (r1.events.size() == 1) {
        CHECK_EQ(r1.events[0].flags & Ambiguous, 0);
        CHECK_EQ(r1.events[0].value, 0x3100);
    }

    Bus tie; // on the same sample: ambiguous with the default window, the level before the edge taken
    tie.ones(32);
    tie.bits("01" "10" "01100" "00000" "10" "0011000");
    tie.bit(1, 10);
    tie.bits("00000000");
    tie.ones(2);
    const Result t = decode(tie);
    CHECK_EQ(t.events.size(), 1);
    if (t.events.size() == 1) {
        CHECK(t.events[0].flags & Ambiguous);
        CHECK_EQ(t.events[0].value, 0x3000);
    }
}

TEST(mdio_fast_clock_is_noted)
{
    Bus bus;
    bus.half = 2; // a half period of 2 samples
    bus.ones(32);
    for (const char *c = ReadFrame; *c; ++c)
        bus.bit(*c == '1', 1);
    bus.bit(1, 1);
    bus.bit(1, 1);
    const Result r = decode(bus);
    CHECK_EQ(r.notes.size(), 1);
    CHECK_EQ(r.events.size(), 1);
    if (r.events.size() == 1)
        CHECK_EQ(r.events[0].value, 0x3100); // on clean edges it still reads

    Bus middle; // the usual clock, then a fast stretch inside the frame
    middle.ones(32);
    middle.bits("01" "10" "01100" "00000" "10");
    middle.half = 2;
    for (const char *c = "00110001"; *c; ++c)
        middle.bit(*c == '1', 1);
    middle.half = 10;
    middle.bits("00000000");
    middle.ones(2);
    const Result m = decode(middle);
    CHECK_EQ(m.notes.size(), 1);
    CHECK_EQ(m.events.size(), 1);
    if (m.events.size() == 1)
        CHECK_EQ(m.events[0].value, 0x3100);
}

// Read and write are clause 22's op codes 10 and 01. A clause 45 frame (start
// 00: its op codes 00 address, 01 write, 10 and 11 reads) and a clause 22
// frame with op code 00 or 11 get neither R nor W, and no turnaround check.
TEST(mdio_clause_45_and_bad_op_codes_are_not_read_or_write)
{
    const char *frames[] = {
        "00" "11" "01100" "00000" "10" "0011000100000000", // clause 45 read
        "00" "10" "01100" "00000" "11" "1111111111111111", // clause 45 read-increment, no answer
        "00" "00" "01100" "00000" "10" "0011000100000000", // clause 45 address
        "01" "11" "01100" "00000" "10" "0011000100000000", // clause 22, op code 11
    };
    for (const char *frame : frames) {
        Bus bus;
        bus.ones(32);
        bus.bits(frame);
        bus.ones(2);
        const Result r = decode(bus);
        CHECK_EQ(r.events.size(), 1);
        if (r.events.size() != 1)
            continue;
        const Event &e = r.events[0];
        CHECK_EQ(mdio::direction(e), 0);
        CHECK_EQ(e.flags & NoResponse, 0);
        const Text t = r.textOf(e);
        CHECK(t.label == "0C:?00");
        CHECK(t.data.find("PHY 0C reg 00 op?") == 0);
        CHECK(t.type == (mdio::startBits(e) ? "Frame" : "Clause 45"));
    }
    Bus bus; // clause 22 read and write
    bus.ones(32);
    bus.bits(ReadFrame);
    bus.ones(1);
    bus.bits(WriteFrame);
    bus.ones(2);
    const Result r = decode(bus);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() == 2) {
        CHECK(mdio::direction(r.events[0]) == 'R');
        CHECK(mdio::direction(r.events[1]) == 'W');
    }
}

TEST(mdio_beyond_512_frames)
{
    Bus bus;
    bus.ones(32);
    const int n = 600;
    for (int i = 0; i < n; ++i) {
        std::string f = "01";
        f += (i & 1) ? "01" : "10";
        for (int k = 4; k >= 0; --k)
            f += char('0' + ((i >> k) & 1)); // PHY i % 32
        f += "00010";
        f += "10";
        for (int k = 15; k >= 0; --k)
            f += char('0' + ((i >> k) & 1)); // data i
        bus.bits(f.c_str());
        bus.ones(1);
    }
    bus.ones(2);
    const Result r = decode(bus);
    CHECK_EQ(r.events.size(), n);
    int wrong = 0;
    for (size_t i = 0; i < r.events.size(); ++i) {
        const Event &e = r.events[i];
        wrong += e.value != i || mdio::phy(e) != (i & 31) || mdio::reg(e) != 2 || (e.flags & Problems) ||
                 mdio::direction(e) != ((i & 1) ? 'W' : 'R');
    }
    CHECK_EQ(wrong, 0);
}

TEST(mdio_text)
{
    Bus bus;
    bus.ones(32);
    bus.bits(ReadFrame);
    bus.ones(1);
    bus.bits(WriteFrame);
    bus.ones(2);
    const Result r = decode(bus);
    CHECK_EQ(r.events.size(), 2);
    if (r.events.size() != 2)
        return;
    const Text t = r.textOf(r.events[0]);
    CHECK(t.type == "Read");
    CHECK(t.data == "PHY 0C reg 00 read 0x3100  ST 01 OP 10 TA 10 pre 32");
    CHECK(t.label == "0C:R00");
    const Text w = r.textOf(r.events[1]);
    CHECK(w.type == "Write");
    CHECK(w.data.find("PHY 0C reg 00 write 0x0000") == 0);
    CHECK(w.label == "0C:W00");
}
