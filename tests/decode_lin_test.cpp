// LIN decoder on synthetic bus signals built from the LIN 2.2A frame format
// (tests/check.h: Signal, digital()). PIDs and checksums are computed here
// independently of core/decode_lin.cpp, and checked against fixed vectors.
#include "check.h"
#include "core/decode_lin.h"

#include <string>
#include <vector>

using namespace dec;

namespace {

// PID from the parity equations, written as masks: P0 covers ID bits 0,1,2,4;
// P1 is the inverted parity of ID bits 1,3,4,5.
uint8_t refPid(int id)
{
    auto parity = [](int v) {
        int p = 0;
        for (; v; v &= v - 1)
            p ^= 1;
        return p;
    };
    const int p0 = parity(id & 0x17);
    const int p1 = 1 - parity(id & 0x3A);
    return uint8_t((id & 0x3F) | (p0 << 6) | (p1 << 7));
}

// Sum in 16 bits, then fold the carries back in until it fits a byte; invert.
uint8_t refSum(const std::vector<uint8_t> &bytes)
{
    unsigned s = 0;
    for (uint8_t b : bytes)
        s += b;
    while (s > 0xFF)
        s = (s & 0xFF) + (s >> 8);
    return uint8_t(~s);
}
uint8_t classicOf(const std::vector<uint8_t> &d) { return refSum(d); }
uint8_t enhancedOf(uint8_t pid, std::vector<uint8_t> d)
{
    d.insert(d.begin(), pid);
    return refSum(d);
}

struct LinGen {
    Signal s;
    double bit;
    explicit LinGen(double baud) : bit(1.0 / baud) {}
    void idle(double bits) { s.hold(true, bits * bit); }
    void ch(uint8_t v, bool stopLow = false)
    {
        s.hold(false, bit);
        for (int k = 0; k < 8; ++k)
            s.hold((v >> k) & 1, bit);
        s.hold(!stopLow, bit);
    }
    void brk(double bits = 13.0, double delimiter = 1.0)
    {
        s.hold(false, bits * bit);
        s.hold(true, delimiter * bit);
    }
    void header(uint8_t pid, uint8_t sync = 0x55)
    {
        brk();
        ch(sync);
        ch(pid);
    }
    // A response: data bytes then the checksum, `space` bits of response space.
    void response(const std::vector<uint8_t> &d, uint8_t chk, double space = 1.0, double interByte = 0.0)
    {
        idle(space);
        for (uint8_t b : d) {
            ch(b);
            if (interByte > 0.0)
                idle(interByte);
        }
        ch(chk);
    }
    void frame(uint8_t pid, const std::vector<uint8_t> &d, uint8_t chk)
    {
        header(pid);
        response(d, chk);
        idle(10);
    }
};

std::vector<uint8_t> payloadOf(const Result &r, const Event &e)
{
    const uint8_t *p = r.payload(e);
    return p ? std::vector<uint8_t>(p, p + e.count) : std::vector<uint8_t>();
}

const double kDt = 1.0 / 500e3; // 500 kS/s: 26.04 samples a bit at 19200

} // namespace

TEST(lin_pid_and_checksum_vectors)
{
    // PIDs worked by hand from the parity equations (0x3C -> 0x3C and
    // 0x3D -> 0x7D are the diagnostic frames' PIDs).
    CHECK_EQ(refPid(0x00), 0x80);
    CHECK_EQ(refPid(0x01), 0xC1);
    CHECK_EQ(refPid(0x10), 0x50);
    CHECK_EQ(refPid(0x3C), 0x3C);
    CHECK_EQ(refPid(0x3D), 0x7D);
    // Microchip online docs, section 18.4.2.2 "LIN/J2602", Table 18-17 "LIN
    // Checksum Example": data 4A 55 93 E5 sum to 0x19 with the carries added
    // back (two carries), inverted 0xE6 (a checksum example, no PID).
    // https://onlinedocs.microchip.com/oxy/GUID-04B5982F-17EC-4A6E-B7FE-72DF0A5463B9-en-US-3/GUID-AFBB27D1-0D1C-44AC-88E7-779B443C263E.html
    CHECK_EQ(refSum({0x4A, 0x55, 0x93, 0xE5}), 0xE6);
}

TEST(lin_valid_frames)
{
    LinGen g(19200);
    g.idle(20);
    const std::vector<uint8_t> d1 = {0x01, 0x02, 0x03, 0x04};
    const uint8_t p1 = refPid(0x12);
    g.frame(p1, d1, enhancedOf(p1, d1));
    // The published classic vector as a frame (ID 0x20, classic).
    const std::vector<uint8_t> d2 = {0x4A, 0x55, 0x93, 0xE5};
    g.frame(refPid(0x20), d2, 0xE6);
    const std::vector<uint8_t> d3 = {0xFF};
    const uint8_t p3 = refPid(0x01);
    g.frame(p3, d3, enhancedOf(p3, d3));
    Result r;
    decodeLin(digital(g.s, kDt), kDt, LinOptions{}, r);
    CHECK_EQ(r.events.size(), 9);
    CHECK(r.notes.empty());
    if (r.events.size() != 9)
        return;
    for (int f = 0; f < 3; ++f) {
        CHECK(r.events[3 * f].kind == lin::Break);
        CHECK(r.events[3 * f + 1].kind == lin::Sync);
        CHECK(r.events[3 * f + 2].kind == lin::Frame);
        CHECK_EQ(r.events[3 * f].flags | r.events[3 * f + 1].flags | r.events[3 * f + 2].flags, 0);
        CHECK_EQ(r.events[3 * f + 1].value, 0x55);
        CHECK(r.events[3 * f + 1].aux > 19000 && r.events[3 * f + 1].aux < 19400);
        CHECK(r.events[3 * f].value >= 128 && r.events[3 * f].value <= 132); // 13.0 bits
    }
    const Event &a = r.events[2];
    CHECK_EQ(a.value, 0x12);
    CHECK_EQ(a.aux, p1);
    CHECK(payloadOf(r, a) == d1);
    CHECK_EQ(a.check, enhancedOf(p1, d1));
    CHECK_EQ(a.checkCalc, a.check);
    const Text t = r.textOf(a);
    CHECK(t.type == "Frame");
    CHECK(t.data == "ID 0x12 [4] 01 02 03 04 chk " + hex(enhancedOf(p1, d1), 8) + " enhanced");
    CHECK(t.label == "ID 12");
    const Event &b = r.events[5];
    CHECK_EQ(b.value, 0x20);
    CHECK_EQ(b.check, 0xE6);
    CHECK_EQ(b.checkCalc, 0xE6);
    CHECK(r.textOf(b).data == "ID 0x20 [4] 4A 55 93 E5 chk 0xE6 classic");
    CHECK(payloadOf(r, r.events[8]) == d3);
    CHECK(r.events[2].start > r.events[1].start && r.events[1].start > r.events[0].start);
    CHECK(r.events[0].end <= r.events[1].start);
    CHECK(r.textOf(r.events[0]).label == "BRK");
    CHECK(r.textOf(r.events[1]).label == "SYNC");
}

TEST(lin_checksum_models)
{
    const std::vector<uint8_t> d = {0x10, 0x20, 0x30};
    const uint8_t pid = refPid(0x05);
    const uint8_t enh = enhancedOf(pid, d), cls = classicOf(d);
    CHECK(enh != cls);
    LinGen g(19200);
    g.idle(5);
    g.frame(pid, d, enh);
    g.frame(pid, d, cls);
    g.idle(200); // past the frame slot: the last frame is known to be complete
    LinOptions o;
    for (int m = 0; m < 3; ++m) {
        o.checksum = m == 0 ? LinChecksum::Classic : m == 1 ? LinChecksum::Enhanced : LinChecksum::Auto;
        Result r;
        decodeLin(digital(g.s, kDt), kDt, o, r);
        CHECK_EQ(r.events.size(), 6);
        if (r.events.size() != 6)
            continue;
        const Event &e1 = r.events[2], &e2 = r.events[5];
        CHECK_EQ(e1.flags, m == 0 ? CheckError : 0);
        CHECK_EQ(e2.flags, m == 1 ? CheckError : 0);
        CHECK_EQ(e1.checkCalc, m == 0 ? cls : enh);
        CHECK_EQ(e2.checkCalc, m == 1 ? enh : cls);
        if (m == 2) {
            CHECK(r.textOf(e1).data.find(" enhanced") != std::string::npos);
            CHECK(r.textOf(e2).data.find(" classic") != std::string::npos);
        }
    }
}

TEST(lin_diagnostic_ids_classic)
{
    // IDs 60 and 61 always use the classic checksum and carry 8 bytes.
    const std::vector<uint8_t> req = {0x7F, 0x06, 0xB2, 0x00, 0xFF, 0x7F, 0xFF, 0xFF};
    const std::vector<uint8_t> rsp = {0x01, 0x06, 0xF2, 0xFF, 0x7F, 0x01, 0x02, 0x03};
    LinGen g(19200);
    g.idle(5);
    g.frame(0x3C, req, classicOf(req));
    g.frame(0x7D, rsp, classicOf(rsp));
    g.frame(0x3C, req, enhancedOf(0x3C, req)); // wrong model for a diagnostic frame
    LinOptions o;
    o.checksum = LinChecksum::Enhanced;
    Result r;
    decodeLin(digital(g.s, kDt), kDt, o, r);
    CHECK_EQ(r.events.size(), 9);
    if (r.events.size() != 9)
        return;
    CHECK_EQ(r.events[2].value, 60);
    CHECK_EQ(r.events[2].flags, 0);
    CHECK(payloadOf(r, r.events[2]) == req);
    CHECK_EQ(r.events[5].value, 61);
    CHECK_EQ(r.events[5].aux, 0x7D);
    CHECK_EQ(r.events[5].flags, 0);
    CHECK(r.textOf(r.events[5]).data.find("classic") != std::string::npos);
    CHECK_EQ(r.events[8].flags, CheckError);
    CHECK_EQ(r.events[8].checkCalc, classicOf(req));
}

TEST(lin_parity_and_checksum_errors)
{
    const std::vector<uint8_t> d = {0xAA, 0x55};
    const uint8_t good = refPid(0x12);
    const uint8_t bad = good ^ 0x40; // P0 flipped
    const uint8_t bad2 = good ^ 0x80; // P1 flipped
    LinGen g(19200);
    g.idle(5);
    g.frame(bad, d, enhancedOf(bad, d));
    g.frame(bad2, d, enhancedOf(bad2, d));
    g.frame(good, d, uint8_t(enhancedOf(good, d) ^ 0x01)); // checksum off by one bit
    g.header(good);
    g.response(d, enhancedOf(good, d));
    g.s.hold(false, 0.4 * g.bit); // part of the last stop bit low: still high at its middle
    g.idle(5);
    g.header(good);
    g.idle(1);
    g.ch(0xAA, true); // stop bit low
    g.idle(2);
    g.ch(0x55);
    g.ch(enhancedOf(good, d));
    g.idle(10);
    g.header(refPid(0x12), 0x54); // a sync that is not 0x55
    g.response(d, enhancedOf(good, d));
    g.idle(10);
    Result r;
    decodeLin(digital(g.s, kDt), kDt, LinOptions{}, r);
    CHECK_EQ(r.events.size(), 18);
    if (r.events.size() != 18)
        return;
    CHECK_EQ(r.events[2].flags, ParityError);
    CHECK_EQ(r.events[2].value, 0x12);
    CHECK_EQ(r.events[2].aux, bad);
    CHECK(r.textOf(r.events[2]).data.find("(PID " + hex(bad, 8) + ")") != std::string::npos);
    CHECK_EQ(r.events[5].flags, ParityError);
    CHECK_EQ(r.events[8].flags, CheckError);
    CHECK_EQ(r.events[8].check, enhancedOf(good, d) ^ 0x01);
    CHECK_EQ(r.events[8].checkCalc, enhancedOf(good, d));
    CHECK(r.textOf(r.events[8]).data.find("expected " + hex(enhancedOf(good, d), 8)) != std::string::npos);
    CHECK_EQ(r.events[11].flags, 0);
    CHECK_EQ(r.events[14].flags, FramingError);
    CHECK(payloadOf(r, r.events[14]) == d);
    CHECK(r.events[16].kind == lin::Sync);
    CHECK_EQ(r.events[16].flags, FramingError);
    CHECK_EQ(r.events[16].value, 0x54);
    CHECK_EQ(r.events[17].flags, 0); // the rest read at the configured rate
}

TEST(lin_clock_off_nominal_uses_sync)
{
    // Master and slave both 10% off the configured 19200 (an RC-clocked node
    // cluster): read at the configured rate the PID would drift a whole bit
    // by its stop bit; the sync measurement keeps every byte right.
    const std::vector<uint8_t> d = {0x00, 0xFF, 0x81, 0x7E, 0x55, 0xAA, 0x0F, 0xF0};
    const uint8_t pid = refPid(0x2A);
    for (double f : {0.9, 1.1}) {
        LinGen g(19200 * f);
        g.idle(5);
        for (int i = 0; i < 3; ++i)
            g.frame(pid, d, enhancedOf(pid, d));
        Result r;
        decodeLin(digital(g.s, kDt), kDt, LinOptions{}, r);
        CHECK_EQ(r.events.size(), 9);
        for (size_t i = 0; i < r.events.size(); ++i)
            CHECK_EQ(r.events[i].flags, 0);
        if (r.events.size() == 9) {
            CHECK(std::abs(double(r.events[1].aux) - 19200 * f) < 19200 * f * 0.01);
            CHECK_EQ(r.events[2].value, 0x2A);
            CHECK(payloadOf(r, r.events[2]) == d);
        }
        CHECK(r.notes.empty());
    }
    // 20% slow: still read, but the sync gets a Note and the record a note.
    // (Beyond 14% a 0x00 byte, 9 low bits, reaches the 11-bit break threshold
    // at the configured rate: no 0x00 here.)
    const std::vector<uint8_t> d2 = {0x81, 0x7E, 0x33};
    LinGen g(19200 * 0.8);
    g.idle(5);
    g.frame(pid, d2, enhancedOf(pid, d2));
    Result r;
    decodeLin(digital(g.s, kDt), kDt, LinOptions{}, r);
    CHECK_EQ(r.events.size(), 3);
    if (r.events.size() == 3) {
        CHECK_EQ(r.events[1].flags, Note);
        CHECK_EQ(r.events[2].flags, 0);
    }
    CHECK_EQ(r.notes.size(), 1);
}

TEST(lin_no_response_and_known_length)
{
    const uint8_t pid = refPid(0x08);
    const std::vector<uint8_t> d = {0x11, 0x22};
    LinGen g(19200);
    g.idle(5);
    g.header(pid); // no slave answers
    g.idle(60);
    g.frame(pid, d, enhancedOf(pid, d));
    // A known 2-byte ID followed by an extra byte inside the slot.
    g.header(pid);
    g.response(d, enhancedOf(pid, d));
    g.idle(2);
    g.ch(0x99);
    g.idle(10);
    // A response shorter than the known length, then the next break.
    g.header(refPid(0x09));
    g.response({0x01}, 0x02);
    g.idle(20);
    // Header only, then a response that starts after the longest frame slot.
    g.header(refPid(0x0A));
    g.idle(200);
    g.ch(0x42);
    g.idle(20);
    LinOptions o;
    o.dataLength[0x08] = 2;
    o.dataLength[0x09] = 4;
    Result r;
    decodeLin(digital(g.s, kDt), kDt, o, r);
    CHECK_EQ(r.events.size(), 17);
    if (r.events.size() != 17)
        return;
    CHECK(r.events[2].kind == lin::Frame);
    CHECK_EQ(r.events[2].flags, NoResponse);
    CHECK_EQ(r.events[2].count, 0);
    CHECK(r.textOf(r.events[2]).data == "ID 0x08 no response");
    CHECK_EQ(r.events[5].flags, 0);
    CHECK(payloadOf(r, r.events[5]) == d);
    CHECK_EQ(r.events[8].flags, 0);
    CHECK(r.events[9].kind == lin::Byte);
    CHECK_EQ(r.events[9].value, 0x99);
    CHECK_EQ(r.events[9].flags, Note);
    CHECK_EQ(r.events[12].flags, FramingError | Partial | NotChecked);
    CHECK_EQ(r.events[12].count, 2); // both bytes kept; no checksum identified
    CHECK_EQ(r.events[15].flags, NoResponse);
    CHECK(r.events[16].kind == lin::Byte);
    CHECK_EQ(r.events[16].value, 0x42);
}

TEST(lin_frame_timing)
{
    // One data byte: nominal 34 + 20 = 54 bits, at most 75.6. A 40-bit
    // response space makes it about 94: TimingError (unknown length still
    // takes it, inside the 173.6-bit slot of an 8-byte frame).
    const uint8_t pid = refPid(0x15);
    LinGen g(19200);
    g.idle(5);
    g.header(pid);
    g.response({0x33}, enhancedOf(pid, {0x33}), 40.0);
    g.idle(10);
    g.header(pid);
    g.response({0x33}, enhancedOf(pid, {0x33}), 15.0); // 69 bits: fine
    g.idle(10);
    // Break and delimiter limits.
    g.brk(11.6, 1.0); // under 13 bits
    g.ch(0x55);
    g.ch(pid);
    g.response({0x33}, enhancedOf(pid, {0x33}));
    g.idle(10);
    g.brk(13.0, 0.5); // delimiter under a bit
    g.ch(0x55);
    g.ch(pid);
    g.response({0x33}, enhancedOf(pid, {0x33}));
    g.idle(10);
    Result r;
    decodeLin(digital(g.s, kDt), kDt, LinOptions{}, r);
    CHECK_EQ(r.events.size(), 12);
    if (r.events.size() != 12)
        return;
    CHECK_EQ(r.events[2].flags, TimingError);
    CHECK(payloadOf(r, r.events[2]) == std::vector<uint8_t>{0x33});
    CHECK_EQ(r.events[5].flags, 0);
    CHECK_EQ(r.events[6].flags, TimingError);
    CHECK(r.events[6].value >= 114 && r.events[6].value <= 118);
    CHECK_EQ(r.events[8].flags, 0);
    CHECK_EQ(r.events[9].flags, TimingError);
    CHECK(r.events[9].aux >= 3 && r.events[9].aux <= 7);
    CHECK_EQ(r.events[11].flags, 0);
}

TEST(lin_partial_and_mid_frame_record)
{
    const uint8_t pid = refPid(0x31);
    const std::vector<uint8_t> d = {0x0A, 0x0B, 0x0C};
    LinGen g(19200);
    g.idle(5);
    g.frame(pid, d, enhancedOf(pid, d));
    g.frame(pid, d, enhancedOf(pid, d));
    const auto v = g.s.sample(kDt);
    const double spb = 1.0 / (19200 * kDt);
    // Frame 1 starts at 5 bits; it is 13+1+10+10+1+40+10 = 85 bits long.
    auto cut = [&](double fromBits, double toBits) {
        const size_t a = size_t(fromBits * spb), b = size_t(toBits * spb);
        return digitize(v.data() + a, b - a, 1.65f, 0.2f);
    };
    // Starts inside frame 1's response: its bytes are skipped (a note), then
    // frame 2 decodes whole.
    {
        Result r;
        decodeLin(cut(45, g.s.t * 19200), kDt, LinOptions{}, r);
        CHECK_EQ(r.events.size(), 3);
        if (r.events.size() == 3) {
            CHECK(r.events[0].kind == lin::Break);
            CHECK_EQ(r.events[2].flags, 0);
            CHECK(payloadOf(r, r.events[2]) == d);
        }
        CHECK_EQ(r.notes.size(), 1);
    }
    // Starts inside frame 2's break: a partial break, then the frame.
    {
        Result r;
        decodeLin(cut(5 + 85 + 1, g.s.t * 19200), kDt, LinOptions{}, r); // 12 bits of it left
        CHECK_EQ(r.events.size(), 3);
        if (r.events.size() == 3) {
            CHECK_EQ(r.events[0].flags, Partial);
            CHECK_EQ(r.events[0].start, 0);
            CHECK_EQ(r.events[2].flags, 0);
        }
        CHECK(r.notes.empty());
    }
    // Ends inside frame 2's response (after its second data byte).
    {
        Result r;
        decodeLin(cut(0, 5 + 85 + 13 + 1 + 20 + 1 + 25), kDt, LinOptions{}, r);
        CHECK_EQ(r.events.size(), 6);
        if (r.events.size() == 6) {
            CHECK_EQ(r.events[2].flags, 0);
            CHECK_EQ(r.events[5].flags, Partial | NotChecked);
            CHECK_EQ(r.events[5].count, 2);
        }
    }
    // Ends right after a header: Partial, not NoResponse (it may still come).
    {
        Result r;
        decodeLin(cut(0, 5 + 85 + 13 + 1 + 20 + 0.5), kDt, LinOptions{}, r);
        CHECK_EQ(r.events.size(), 6);
        if (r.events.size() == 6)
            CHECK_EQ(r.events[5].flags, Partial | NotChecked);
    }
    // Ends inside the sync byte: Partial only.
    {
        Result r;
        decodeLin(cut(0, 5 + 85 + 13 + 1 + 5), kDt, LinOptions{}, r);
        CHECK_EQ(r.events.size(), 5);
        if (r.events.size() == 5) {
            CHECK(r.events[4].kind == lin::Sync);
            CHECK_EQ(r.events[4].flags, Partial);
        }
    }
    // Ends inside a break.
    {
        Result r;
        decodeLin(cut(0, 5 + 85 + 12), kDt, LinOptions{}, r);
        CHECK_EQ(r.events.size(), 4);
        if (r.events.size() == 4) {
            CHECK(r.events[3].kind == lin::Break);
            CHECK_EQ(r.events[3].flags, Partial);
        }
    }
}

TEST(lin_200_frames)
{
    LinGen g(19200);
    g.idle(5);
    std::vector<std::vector<uint8_t>> sent;
    for (int i = 0; i < 200; ++i) {
        const int id = i % 60;
        std::vector<uint8_t> d;
        for (int k = 0; k < 1 + i % 8; ++k)
            d.push_back(uint8_t(i * 31 + k * 7));
        const uint8_t pid = refPid(id);
        g.frame(pid, d, enhancedOf(pid, d));
        sent.push_back(d);
    }
    Result r;
    decodeLin(digital(g.s, kDt), kDt, LinOptions{}, r);
    CHECK_EQ(r.events.size(), 600);
    int wrong = 0;
    for (size_t i = 0; i + 2 < r.events.size() && i / 3 < sent.size(); i += 3) {
        const Event &e = r.events[i + 2];
        wrong += e.kind != lin::Frame || e.flags || e.value != (i / 3) % 60 || payloadOf(r, e) != sent[i / 3];
    }
    CHECK_EQ(wrong, 0);
}

TEST(lin_sample_rate_notes)
{
    const uint8_t pid = refPid(0x01);
    LinGen g(19200);
    g.idle(5);
    g.frame(pid, {0x01}, enhancedOf(pid, {0x01}));
    Result r3;
    const double dt3 = 1.0 / 67200; // 3.5 samples a bit
    decodeLin(digital(g.s, dt3), dt3, LinOptions{}, r3);
    CHECK(!r3.notes.empty());
    CHECK_EQ(r3.events.size(), 3);
    Result r1;
    const double dt1 = 1.0 / 30000; // 1.6 samples a bit
    decodeLin(digital(g.s, dt1), dt1, LinOptions{}, r1);
    CHECK_EQ(r1.events.size(), 0);
    CHECK_EQ(r1.notes.size(), 1);
    // No break at all: a note.
    LinGen u(19200);
    u.idle(5);
    u.ch(0x41);
    u.idle(5);
    Result r0;
    decodeLin(digital(u.s, kDt), kDt, LinOptions{}, r0);
    CHECK_EQ(r0.events.size(), 0);
    CHECK_EQ(r0.notes.size(), 1);
}

TEST(lin_rate_note_under_8_samples_a_bit)
{
    // Under 8 samples a bit the bytes can read wrong (the edges and the rate
    // measured from the sync are only known to a sample, and the slave's
    // clock may be 1.5 % off the master's): the record gets a note. Here the
    // master is 0.5 % fast and the slave 1.5 % slower than it, at 4 samples a
    // bit: some of the frames do read wrong, and none without the note.
    const std::vector<uint8_t> d = {0xC7, 0x72, 0x7D, 0xCD, 0x8D, 0xAF, 0xA1};
    const uint8_t pid = refPid(0x23);
    auto record = [&](double samplesPerBit, int &wrong, size_t &notes) {
        const double dt = 1.0 / (19200.0 * samplesPerBit);
        wrong = 0;
        notes = 0;
        for (int lead = 0; lead < 40; ++lead) {
            LinGen g(19200 * 1.005);
            g.idle(20 + lead * 0.025); // every phase of the samples against the bits
            g.header(pid);
            g.bit = g.bit * 1.015; // the slave answers on its own clock
            g.response(d, enhancedOf(pid, d));
            g.idle(15);
            Result r;
            decodeLin(digital(g.s, dt), dt, LinOptions{}, r);
            bool ok = false;
            for (const Event &e : r.events)
                if (e.kind == lin::Frame)
                    ok = e.flags == 0 && e.value == 0x23 && payloadOf(r, e) == d;
            wrong += !ok;
            notes += !r.notes.empty();
        }
    };
    int wrong;
    size_t notes;
    record(4.0, wrong, notes);
    CHECK(wrong > 0);
    CHECK_EQ(notes, 40);
    record(6.0, wrong, notes);
    CHECK_EQ(notes, 40);
    record(8.0, wrong, notes); // enough: all read, no note
    CHECK_EQ(wrong, 0);
    CHECK_EQ(notes, 0);
    record(26.04, wrong, notes);
    CHECK_EQ(wrong, 0);
    CHECK_EQ(notes, 0);
}

TEST(lin_break_minimum_and_frame_budget)
{
    const uint8_t pid = refPid(0x15);
    const uint8_t chk = enhancedOf(pid, {0x33});
    // A break must be 13 bits: 12.4 is short (TimingError), 13 is not,
    // wherever the samples fall on the bits (40 phases, at 26 and at 8.6
    // samples a bit). Both are found, as a slave takes 11 bits or more for a
    // break.
    for (double dt : {kDt, 1.0 / (19200 * 8.6)}) {
        for (double bits : {12.4, 13.0}) {
            int flagged = 0, frames = 0;
            for (int lead = 0; lead < 40; ++lead) {
                LinGen g(19200);
                g.idle(5 + lead * 0.025);
                g.brk(bits, 1.0);
                g.ch(0x55);
                g.ch(pid);
                g.response({0x33}, chk);
                g.idle(10);
                Result r;
                decodeLin(digital(g.s, dt), dt, LinOptions{}, r);
                if (r.events.size() == 3) {
                    flagged += r.events[0].flags == TimingError;
                    frames += r.events[2].flags == 0;
                }
            }
            CHECK_EQ(flagged, bits < 13.0 ? 40 : 0);
            CHECK_EQ(frames, 40);
        }
    }
    // The frame may take 1.4 times its nominal time. One data byte: nominal
    // 34 + 20 = 54 bits, so 75.6 at most. With a response space of 20 bits
    // it takes 74 (fine), with 27 it takes 81 = 1.5 times: TimingError.
    for (double space : {20.0, 27.0}) {
        LinGen g(19200);
        g.idle(5);
        g.header(pid);
        g.response({0x33}, chk, space);
        g.idle(10);
        Result r;
        decodeLin(digital(g.s, kDt), kDt, LinOptions{}, r);
        CHECK_EQ(r.events.size(), 3);
        if (r.events.size() == 3)
            CHECK_EQ(r.events[2].flags, space > 21.6 ? TimingError : 0);
    }
}

TEST(lin_cut_frame_payload_stored_once)
{
    // A frame of unknown length that the record cuts: the bytes read are all
    // payload (the last one is not the checksum), and they are in the
    // payload pool once, with nothing else.
    const std::vector<uint8_t> d = {0x11, 0x22, 0x33, 0x44};
    const uint8_t pid = refPid(0x12);
    LinGen g(19200);
    g.idle(5);
    g.header(pid);
    g.response(d, enhancedOf(pid, d));
    g.idle(10);
    // idle 5, header 34, response space 1, two bytes and a half: cut there.
    const double total = (5 + 34 + 1 + 25) / 19200.0;
    Result r;
    decodeLin(digital(g.s, kDt, total), kDt, LinOptions{}, r);
    CHECK_EQ(r.events.size(), 3);
    if (r.events.size() != 3)
        return;
    const Event &e = r.events[2];
    CHECK_EQ(e.flags, Partial | NotChecked);
    CHECK(payloadOf(r, e) == (std::vector<uint8_t>{0x11, 0x22}));
    CHECK_EQ(e.data, 0);
    CHECK_EQ(r.bytes.size(), 2);
}
