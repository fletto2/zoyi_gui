// MDIO decoder (core/decode_mdio.cpp) on synthetic MDC and MDIO lines: 20
// samples a clock period, MDIO set 5 samples after MDC falls and latched when
// it rises 5 samples later. The example frames are TI DP83848 (SNLS266E)
// Figures 6-2 and 6-3.
#include "check.h"
#include "core/decode_mdio.h"

#include <string>
#include <vector>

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

// Before 32 ones, where a frame starts is not known: Ambiguous. A whole frame
// does not change that (it may have been read from the wrong bit); 32 ones do.
TEST(mdio_frames_before_32_ones_are_ambiguous)
{
    Bus bus;
    bus.ones(3);
    bus.bits(ReadFrame);
    bus.ones(1);
    bus.bits(WriteFrame);
    bus.ones(32);
    bus.bits(WriteFrame);
    bus.ones(1);
    bus.bits(ReadFrame); // preamble suppressed, after a frame whose start was known
    bus.ones(2);
    const Result r = decode(bus);
    CHECK_EQ(r.events.size(), 4);
    if (r.events.size() != 4)
        return;
    CHECK(r.events[0].flags & Ambiguous);
    CHECK_EQ(r.events[0].value, 0x3100);
    CHECK_EQ(r.events[1].flags & Problems, Ambiguous); // a whole frame before it is no proof
    CHECK_EQ(r.events[2].flags & Problems, 0);
    CHECK_EQ(r.events[3].flags & Problems, 0);
    CHECK_EQ(r.events[3].value, 0x3100);
}

// It takes 32 ones, not fewer: an unanswered read of register 1Fh of PHY 1Fh
// ends in 28 of them.
TEST(mdio_alignment_needs_32_ones)
{
    for (const unsigned ones : {16u, 28u, 31u, 32u, 40u}) {
        Bus bus;
        bus.ones(ones);
        bus.bits(ReadFrame);
        bus.ones(2);
        const Result r = decode(bus);
        CHECK_EQ(r.events.size(), 1);
        if (r.events.size() != 1)
            continue;
        CHECK_EQ((r.events[0].flags & Ambiguous) != 0, ones < 32);
        CHECK_EQ(mdio::preamble(r.events[0]), ones);
    }
}

// A record that begins inside a stream with its preambles suppressed (one
// idle bit between frames): the decoder may start on any 0 after a 1. No
// frame it reports from the wrong bit may pass for a sound one.
TEST(mdio_misaligned_frames_are_flagged)
{
    uint32_t state = 7;
    const auto random = [&state] {
        state = state * 1664525u + 1013904223u;
        return state >> 8;
    };
    int misalignedUnflagged = 0, frames = 0;
    for (int record = 0; record < 200; ++record) {
        std::string stream;
        std::vector<size_t> starts;
        for (int f = 0; f < 10; ++f) {
            starts.push_back(stream.size());
            stream += random() & 1 ? "0110" : "0101";
            for (int i = 0; i < 10; ++i)
                stream += random() & 1 ? '1' : '0';
            stream += "10";
            for (int i = 0; i < 16; ++i)
                stream += random() & 1 ? '1' : '0';
            stream += '1'; // the one idle bit
        }
        const size_t skip = 1 + random() % 31; // the record begins inside the first frame
        Bus bus(stream[skip - 1] == '1');
        std::vector<int64_t> rises;
        for (size_t i = skip; i < stream.size(); ++i) {
            for (const size_t start : starts)
                if (start == i)
                    rises.push_back(bus.rise(0));
            bus.bit(stream[i] == '1');
        }
        const Result r = decode(bus);
        for (const Event &e : r.events) {
            if (e.kind != mdio::Frame)
                continue;
            ++frames;
            bool sent = false;
            for (const int64_t at : rises)
                sent = sent || at == e.start;
            misalignedUnflagged += !sent && !(e.flags & (Ambiguous | Partial));
        }
    }
    CHECK(frames > 1000);
    CHECK_EQ(misalignedUnflagged, 0);
}

// An MDIO edge after the latching edge counts as one before it does: both
// ends of the window.
TEST(mdio_window_reaches_both_sides_of_the_latch)
{
    Bus bus;
    bus.ones(32);
    bus.bits("01" "10" "01100" "00000" "10" "0011000");
    bus.bit(1, 12); // MDIO rises two samples after MDC does: this bit is latched as the 0 before it
    bus.bits("00000000");
    bus.ones(2);
    const Result r = decode(bus, 2);
    CHECK_EQ(r.events.size(), 1);
    if (r.events.size() == 1) {
        CHECK(r.events[0].flags & Ambiguous);
        CHECK_EQ(r.events[0].value, 0x3000);
    }
    const Result r1 = decode(bus, 1);
    CHECK_EQ(r1.events.size(), 1);
    if (r1.events.size() == 1) {
        CHECK_EQ(r1.events[0].flags & Ambiguous, 0);
        CHECK_EQ(r1.events[0].value, 0x3000);
    }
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
// Clause 45 (start 00): the op code says what the 16 bits are, and the
// turnaround is checked by who drives them. Port address 0Ch, device address 03h.
TEST(mdio_clause_45_op_codes_and_turnaround)
{
    const struct {
        const char *frame;
        char direction;
        uint16_t flags; // beside Note
        const char *type, *data, *label;
    } cases[] = {
        {"00" "00" "01100" "00011" "10" "0011000100000000", 'A', 0, "C45 address",
         "PRT 0C DEV 03 address 0x3100  ST 00 OP 00 TA 10 pre 32", "0C.03 A"},
        {"00" "01" "01100" "00011" "10" "1010101111001101", 'W', 0, "C45 write",
         "PRT 0C DEV 03 write 0xABCD  ST 00 OP 01 TA 10 pre 32", "0C.03 W"},
        {"00" "11" "01100" "00011" "10" "0011000100000000", 'R', 0, "C45 read",
         "PRT 0C DEV 03 read 0x3100  ST 00 OP 11 TA 10 pre 32", "0C.03 R"},
        {"00" "10" "01100" "00011" "00" "0011000100000000", 'I', 0, "C45 read+inc",
         "PRT 0C DEV 03 read+inc 0x3100  ST 00 OP 10 TA 00 pre 32", "0C.03 I"},
        // No device answers a read or a read-increment: the turnaround's second bit stays high.
        {"00" "11" "01100" "00011" "11" "1111111111111111", 'R', NoResponse, "C45 read", nullptr, "0C.03 R"},
        {"00" "10" "01100" "00011" "11" "1111111111111111", 'I', NoResponse, "C45 read+inc", nullptr, "0C.03 I"},
        // The station drives an address or a write: its turnaround is 10.
        {"00" "00" "01100" "00011" "11" "0011000100000000", 'A', FramingError, "C45 address", nullptr, "0C.03 A"},
        {"00" "01" "01100" "00011" "00" "0011000100000000", 'W', FramingError, "C45 write", nullptr, "0C.03 W"},
    };
    for (const auto &c : cases) {
        Bus bus;
        bus.ones(32);
        bus.bits(c.frame);
        bus.ones(2);
        const Result r = decode(bus);
        CHECK_EQ(r.events.size(), 1);
        if (r.events.size() != 1)
            continue;
        const Event &e = r.events[0];
        CHECK(mdio::clause45(e));
        CHECK_EQ(mdio::direction(e), c.direction);
        CHECK_EQ(mdio::deviceDrives(e), c.direction == 'R' || c.direction == 'I');
        CHECK_EQ(e.flags, Note | c.flags);
        CHECK_EQ(mdio::phy(e), 0x0C);
        CHECK_EQ(mdio::reg(e), 0x03);
        const Text t = r.textOf(e);
        CHECK(t.type == c.type);
        CHECK(t.label == c.label);
        if (c.data)
            CHECK(t.data == c.data);
    }
    Bus bad; // clause 22 with op code 11: neither a read nor a write
    bad.ones(32);
    bad.bits("01" "11" "01100" "00000" "10" "0011000100000000");
    bad.ones(2);
    const Result rb = decode(bad);
    CHECK_EQ(rb.events.size(), 1);
    if (rb.events.size() == 1) {
        const Event &e = rb.events[0];
        CHECK(!mdio::clause45(e));
        CHECK_EQ(mdio::direction(e), 0);
        CHECK_EQ(e.flags, FramingError);
        const Text t = rb.textOf(e);
        CHECK(t.label == "0C:?00");
        CHECK(t.data.find("PHY 0C reg 00 op?") == 0);
        CHECK(t.type == "Frame");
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

// MDC at 2.5 MHz and MDIO changing 100 ns after each rising edge (a PHY may
// take up to 300 ns), sampled at periods that divide neither, at every phase
// of the sample clock: every frame reads, no flag.
TEST(mdio_frames_at_fractional_sample_periods)
{
    const char *frames[] = {ReadFrame, WriteFrame, "01" "01" "00001" "00100" "10" "1010101111001101"};
    for (const double period : {8.0, 13.0, 27.0, 37.0}) { // ns a sample
        int wrong = 0;
        for (int phase = 0; phase < 16; ++phase) {
            std::string stream(40, '1');
            for (const char *frame : frames)
                stream += std::string(frame) + std::string(33, '1');
            Signal mdc, mdio;
            const double start = (500 + phase * period / 16.0) * 1e-9;
            mdc.hold(false, start);
            mdio.hold(true, start + 300e-9); // each bit is on the line from 100 ns after the rise before its own
            for (const char bit : stream) {
                mdc.hold(false, 200e-9);
                mdc.hold(true, 200e-9);
                mdio.hold(bit == '1', 400e-9);
            }
            mdc.hold(false, 2000e-9);
            const double dt = period * 1e-9;
            Result r;
            decodeMdio(digital(mdc, dt, mdc.t), digital(mdio, dt, mdc.t), dt, MdioOptions{}, r);
            bool ok = r.events.size() == 3 && r.notes.empty();
            if (ok)
                ok = !r.events[0].flags && r.events[0].value == 0x3100 && mdio::direction(r.events[0]) == 'R' &&
                     !r.events[1].flags && r.events[1].value == 0x0000 && mdio::direction(r.events[1]) == 'W' &&
                     !r.events[2].flags && r.events[2].value == 0xABCD && mdio::phy(r.events[2]) == 0x01 &&
                     mdio::reg(r.events[2]) == 0x04 && mdio::preamble(r.events[2]) == 33;
            wrong += !ok;
        }
        CHECK_EQ(wrong, 0);
    }
}

// The 32 ones count in a row, also those read as the end of a frame that
// began on the wrong bit. A cut frame's 0 is taken for a start here. The 32
// bits read from it end in a 0, so the ones after it count from there; or
// they end in 20 ones, and 12 idle bits more make the 32.
TEST(mdio_ones_at_the_end_of_a_misread_frame_count)
{
    for (const unsigned ones : {31u, 32u}) {
        Bus bus(false);
        bus.bits("0010");
        bus.ones(30);
        bus.bits("0"); // the misread frame's last bit
        bus.ones(ones);
        bus.bits(ReadFrame);
        bus.ones(2);
        const Result r = decode(bus);
        CHECK_EQ(r.events.size(), 3);
        if (r.events.size() != 3)
            continue;
        CHECK(r.events[0].kind == mdio::Fragment);
        CHECK(r.events[1].flags & Ambiguous);
        CHECK_EQ(r.events[2].value, 0x3100);
        CHECK_EQ((r.events[2].flags & Ambiguous) != 0, ones < 32);
        CHECK_EQ(mdio::preamble(r.events[2]), ones);
    }
    Bus bus(false); // ones at the end of the misread frame and after it: 20 and 12 are 32
    bus.bits("0010");
    bus.ones(10);
    bus.bits("0");
    bus.ones(20);  // the misread frame ends here: 0, 10 ones, 0, 20 ones
    bus.ones(12);
    bus.bits(ReadFrame);
    bus.ones(2);
    const Result r = decode(bus);
    CHECK_EQ(r.events.size(), 3);
    if (r.events.size() == 3) {
        CHECK_EQ(r.events[2].flags & Problems, 0);
        CHECK_EQ(mdio::preamble(r.events[2]), 12);
    }
}
