// CAN / CAN FD decoder on synthetic bus signals. The frames are built here
// from the specifications (Bosch CAN 2.0, ISO 11898-1:2015): fields, then
// the CRC (a reference written below, checked against published values),
// then bit stuffing, then bit timing at a non-integer number of samples per
// bit (tests/check.h: Signal, digital()). Recessive = high.
#include "check.h"
#include "core/decode_can.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

using namespace dec;

namespace {

// ---- Reference CRC: a plain shift register, polynomial from its terms ----
uint32_t polyOf(std::initializer_list<int> exponents)
{
    uint32_t p = 0;
    for (int x : exponents)
        p |= 1u << x;
    return p;
}
// CAN 2.0 3.1.1: x15 + x14 + x10 + x8 + x7 + x4 + x3 + 1.
const uint32_t P15 = polyOf({14, 10, 8, 7, 4, 3, 0});
// CAN FD 1.0 3.2.1: x17 + x16 + x14 + x13 + x11 + x6 + x4 + x3 + x1 + 1.
const uint32_t P17 = polyOf({16, 14, 13, 11, 6, 4, 3, 1, 0});
// x21 + x20 + x13 + x11 + x7 + x4 + x3 + 1.
const uint32_t P21 = polyOf({20, 13, 11, 7, 4, 3, 0});

uint32_t refCrc(const std::vector<bool> &bits, int width, uint32_t poly, uint32_t init)
{
    uint32_t reg = init;
    const uint32_t top = 1u << (width - 1), mask = (1u << width) - 1;
    for (bool b : bits) {
        const bool feedback = b != ((reg & top) != 0);
        reg = (reg << 1) & mask;
        if (feedback)
            reg ^= poly;
    }
    return reg;
}

std::vector<bool> bitsOf(const char *s)
{
    std::vector<bool> v;
    for (; *s; ++s)
        for (int i = 7; i >= 0; --i)
            v.push_back((uint8_t(*s) >> i) & 1);
    return v;
}

// ---- Frame builder ----
enum Phase : uint8_t {
    PN,   // nominal bit
    PD,   // data-phase bit
    PBrs, // BRS: nominal up to its sample point, then data phase segment 2
    PDel, // CRC delimiter: data up to its sample point, then nominal
};
struct Bit {
    bool v;
    Phase p;
};

struct Frame {
    uint32_t id = 0;
    bool ext = false, rtr = false, fd = false, brs = false, esi = false;
    int dlc = 0;
    std::vector<uint8_t> data;
    bool ack = true;
    uint32_t crcXor = 0;   // corrupt the CRC as sent
    uint32_t countXor = 0; // FD: corrupt the stuff count field as sent (CRC made over it)
};

struct Built {
    std::vector<Bit> bits; // SOF to the last EOF bit
    uint32_t crc = 0;      // the correct CRC
    int stuffCount = 0;    // dynamic stuff bits
    bool stuffAfterCrc = false; // classical: a stuff bit right after the CRC's last bit
    int runAtDataEnd = 0;  // FD: equal bits in a row at the data field's end
    int firstDataStuff = -1; // index in bits of the first stuff bit inside the data field
    size_t crcFieldStart = 0;
};

Built build(const Frame &f)
{
    Built out;
    std::vector<Bit> u; // unstuffed
    auto put = [&](uint32_t v, int n, Phase p) {
        for (int i = n - 1; i >= 0; --i)
            u.push_back({((v >> i) & 1) != 0, p});
    };
    Phase ph = PN;
    put(0, 1, PN); // SOF
    const bool rtr = f.rtr && !f.fd;
    if (!f.ext) {
        put(f.id, 11, PN);
        put(rtr, 1, PN); // RTR (FD: RRS, dominant)
        put(0, 1, PN);   // IDE
    } else {
        put(f.id >> 18, 11, PN);
        put(1, 1, PN); // SRR
        put(1, 1, PN); // IDE
        put(f.id & 0x3FFFF, 18, PN);
        put(rtr, 1, PN); // RTR / RRS
    }
    if (f.fd) {
        put(1, 1, PN); // FDF
        put(0, 1, PN); // res
        put(f.brs, 1, f.brs ? PBrs : PN);
        ph = f.brs ? PD : PN;
        put(f.esi, 1, ph);
    } else {
        put(0, 1, PN); // FDF (r0 in base, r1 in extended format)
        if (f.ext)
            put(0, 1, PN); // r0
    }
    put(uint32_t(f.dlc), 4, ph);
    const size_t dataStart = u.size();
    for (uint8_t b : f.data)
        put(b, 8, ph);
    const size_t dataEnd = u.size();
    if (!f.fd) {
        std::vector<bool> plain;
        for (const Bit &b : u)
            plain.push_back(b.v);
        out.crc = refCrc(plain, 15, P15, 0);
        put(out.crc ^ f.crcXor, 15, PN);
    }
    // Dynamic stuffing: classical to the CRC's end, FD to the data's end.
    int run = 0;
    bool prev = true;
    for (size_t i = 0; i < u.size(); ++i) {
        out.bits.push_back(u[i]);
        run = (run && u[i].v == prev) ? run + 1 : 1;
        prev = u[i].v;
        const bool last = i + 1 == u.size();
        if (run == 5 && !(f.fd && last)) {
            const Phase sp = (u[i].p == PBrs || u[i].p == PD) ? PD : PN;
            if (i + 1 >= dataStart && i + 1 < dataEnd && out.firstDataStuff < 0)
                out.firstDataStuff = int(out.bits.size());
            out.bits.push_back({!prev, sp});
            ++out.stuffCount;
            prev = !prev;
            run = 1;
            if (last)
                out.stuffAfterCrc = true;
        }
    }
    out.runAtDataEnd = run;
    if (f.fd) {
        // Stuff count: Gray code of (count mod 8), then even parity.
        const uint32_t c = uint32_t(out.stuffCount) % 8;
        const uint32_t gray = c ^ (c >> 1);
        const uint32_t parity = ((gray >> 2) ^ (gray >> 1) ^ gray) & 1;
        const uint32_t field = ((gray << 1) | parity) ^ f.countXor;
        std::vector<bool> cover;
        for (const Bit &b : out.bits)
            cover.push_back(b.v); // SOF to data, dynamic stuff bits included
        for (int i = 3; i >= 0; --i)
            cover.push_back((field >> i) & 1);
        const int width = f.data.size() > 16 ? 21 : 17;
        out.crc = refCrc(cover, width, width == 21 ? P21 : P17, 1u << (width - 1));
        const uint32_t crc = out.crc ^ f.crcXor;
        std::vector<bool> crcField;
        for (int i = 3; i >= 0; --i)
            crcField.push_back((field >> i) & 1);
        for (int i = width - 1; i >= 0; --i)
            crcField.push_back((crc >> i) & 1);
        out.crcFieldStart = out.bits.size();
        const Phase cp = f.brs ? PD : PN;
        for (size_t i = 0; i < crcField.size(); ++i) {
            if (i % 4 == 0) { // fixed stuff bit
                out.bits.push_back({!prev, cp});
                prev = !prev;
            }
            out.bits.push_back({crcField[i], cp});
            prev = crcField[i];
        }
    }
    out.bits.push_back({true, f.brs ? PDel : PN}); // CRC delimiter
    out.bits.push_back({!f.ack, PN});              // ACK slot
    out.bits.push_back({true, PN});                // ACK delimiter
    for (int i = 0; i < 7; ++i)
        out.bits.push_back({true, PN}); // EOF
    return out;
}

// The bus: bits to a Signal with the bit timing of the given rates.
struct Bus {
    Signal s;
    double tn, td, spn, spd;
    Bus(double nominal, double data, double spNominal = 0.875, double spData = 0.75)
        : tn(1.0 / nominal), td(1.0 / data), spn(spNominal), spd(spData)
    {
    }
    double dur(Phase p) const
    {
        switch (p) {
        case PD: return td;
        case PBrs: return spn * tn + (1.0 - spd) * td;
        case PDel: return spd * td + (1.0 - spn) * tn;
        default: return tn;
        }
    }
    void bits(const std::vector<Bit> &b, size_t n = SIZE_MAX)
    {
        for (size_t i = 0; i < b.size() && i < n; ++i)
            s.hold(b[i].v, dur(b[i].p));
    }
    void idle(double n) { s.hold(true, n * tn); }
    void dominant(double n) { s.hold(false, n * tn); }
    void frame(const Frame &f, double ifs = 3.0)
    {
        bits(build(f).bits);
        idle(ifs);
    }
    // An error flag (6 dominant), the error delimiter (8) and intermission (3).
    void errorFrame()
    {
        dominant(6);
        idle(11);
    }
};

// Sample periods: a non-integer number of samples per bit.
const double DtClassic = 1.0 / 4.3e6; // 8.6 samples a bit at 500 kbit/s
const double DtFd = 1.0 / 13.7e6;     // 27.4 a nominal bit, 6.85 a 2 Mbit/s data bit

Result run(const Bus &bus, double dt, double total = -1.0, CanOptions o = CanOptions{})
{
    Result r;
    decodeCan(digital(bus.s, dt, total), dt, o, r);
    return r;
}

void expectFrame(const Result &r, size_t i, const Frame &f, uint16_t flags = 0)
{
    CHECK(i < r.events.size());
    if (i >= r.events.size())
        return;
    const Event &e = r.events[i];
    const Built b = build(f);
    CHECK(e.kind == can::Frame);
    CHECK_EQ(e.value, f.id);
    CHECK_EQ(e.bits, f.ext ? 29 : 11);
    CHECK_EQ(e.flags, flags);
    CHECK_EQ(e.aux & can::AuxDlcMask, f.dlc);
    CHECK_EQ((e.aux & can::AuxIde) != 0, f.ext);
    CHECK_EQ((e.aux & can::AuxFdf) != 0, f.fd);
    CHECK_EQ((e.aux & can::AuxBrs) != 0, f.brs);
    CHECK_EQ((e.aux & can::AuxEsi) != 0, f.esi);
    CHECK_EQ((e.aux & can::AuxRtr) != 0, f.rtr && !f.fd);
    CHECK(e.aux & can::AuxDlcValid);
    CHECK_EQ(e.count, f.data.size());
    if (e.count == f.data.size() && e.count)
        CHECK(std::memcmp(r.payload(e), f.data.data(), e.count) == 0);
    CHECK_EQ(e.check, b.crc ^ f.crcXor);
    CHECK_EQ(e.checkCalc, b.crc);
    if (f.fd) {
        CHECK(e.aux & can::AuxStuffValid);
        CHECK_EQ((e.aux >> can::AuxStuffCalcShift) & 7, b.stuffCount % 8);
        CHECK_EQ((e.aux & can::AuxCrc21) != 0, f.data.size() > 16);
        CHECK_EQ((e.aux & can::AuxCrc17) != 0, f.data.size() <= 16);
    }
}

std::vector<uint8_t> seq(int n, int seed)
{
    std::vector<uint8_t> v;
    for (int i = 0; i < n; ++i)
        v.push_back(uint8_t(seed + i * 37));
    return v;
}

Frame classic(uint32_t id, std::vector<uint8_t> data, bool ext = false)
{
    Frame f;
    f.id = id;
    f.ext = ext;
    f.dlc = int(data.size());
    f.data = std::move(data);
    return f;
}

int fdDlc(size_t n)
{
    static const int len[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64};
    for (int d = 0; d < 16; ++d)
        if (size_t(len[d]) == n)
            return d;
    return -1;
}

Frame fd(uint32_t id, std::vector<uint8_t> data, bool brs, bool ext = false)
{
    Frame f;
    f.id = id;
    f.ext = ext;
    f.fd = true;
    f.brs = brs;
    f.dlc = fdDlc(data.size());
    f.data = std::move(data);
    return f;
}

// The signal from `from` seconds on, shifted to start at 0.
Signal crop(const Signal &s, double from)
{
    Signal c;
    double prevEnd = 0.0;
    for (const auto &seg : s.segs) {
        if (seg.first > from)
            c.hold(seg.second, seg.first - std::max(prevEnd, from));
        prevEnd = seg.first;
    }
    return c;
}

} // namespace

TEST(can_reference_crc)
{
    // Check values for "123456789" from the CRC RevEng catalogue
    // (reveng.sourceforge.io/crc-catalogue: CRC-15/CAN, CRC-17/CAN-FD,
    // CRC-21/CAN-FD, all with init 0). They prove the test's reference CRC.
    const auto v = bitsOf("123456789");
    CHECK_EQ(refCrc(v, 15, P15, 0), 0x059E);
    CHECK_EQ(refCrc(v, 17, P17, 0), 0x04F03);
    CHECK_EQ(refCrc(v, 21, P21, 0), 0x0ED841);
    CHECK_EQ(P15, 0x4599);
    CHECK_EQ(P17, 0x1685B);
    CHECK_EQ(P21, 0x102899);
}

TEST(can_published_frame)
{
    // Wikimedia Commons, File:CAN-Bus-frame_in_base_format_without_stuffbits.svg
    // (the CAN bus article's frame figure): ID 0x014, DLC 1, data 0x01. The
    // file's annotation gives its CRC as "111011101010011" = 0x7753 (the
    // bits drawn in the figure itself differ: the annotation corrects them).
    const Frame f = classic(0x014, {0x01});
    CHECK_EQ(build(f).crc, 0x7753);
    Bus bus(500e3, 2e6);
    bus.idle(12);
    bus.frame(f);
    bus.idle(5);
    const Result r = run(bus, DtClassic);
    CHECK_EQ(r.events.size(), 1);
    expectFrame(r, 0, f);
    CHECK(!r.events.empty() && r.events[0].check == 0x7753 && r.events[0].checkCalc == 0x7753);
    CHECK(r.notes.empty());
}

TEST(can_classic_standard)
{
    const Frame f = classic(0x123, {0x01, 0x02, 0x03});
    Bus bus(500e3, 2e6);
    bus.idle(12);
    bus.frame(f);
    bus.idle(5);
    const Result r = run(bus, DtClassic);
    CHECK_EQ(r.events.size(), 1);
    expectFrame(r, 0, f);
    CHECK(r.notes.empty());
    CHECK(r.protocol == "CAN");
    if (!r.events.empty()) {
        const Text t = r.textOf(r.events[0]);
        CHECK(t.type == "Frame");
        CHECK(t.data == "ID 0x123 [3] 01 02 03");
        CHECK(t.label == "123");
        // SOF begins 12 bits in: 24 us = sample 103.2 -> the first sample after it.
        CHECK_EQ(r.events[0].start, 104);
        // The event ends with EOF: 12 + bits of the frame.
        const double endT = (12 + double(build(f).bits.size())) / 500e3;
        CHECK(std::abs(double(r.events[0].end) * DtClassic - endT) < 1.5 * DtClassic);
    }
}

TEST(can_classic_extended)
{
    const Frame f = classic(0x1ABCDEF0, seq(8, 0x10), true);
    Bus bus(500e3, 2e6);
    bus.idle(12);
    bus.frame(f);
    bus.idle(5);
    const Result r = run(bus, DtClassic);
    CHECK_EQ(r.events.size(), 1);
    expectFrame(r, 0, f);
    if (!r.events.empty()) {
        const Text t = r.textOf(r.events[0]);
        CHECK(t.data == "ID 0x1ABCDEF0 x [8] 10 35 5A 7F A4 C9 EE 13");
        CHECK(t.label == "1ABCDEF0");
    }
}

TEST(can_remote_frames)
{
    Frame a = classic(0x7FF, {});
    a.rtr = true;
    a.dlc = 2; // a remote frame asks for 2 bytes and carries none
    Frame b = classic(0x00012345, {}, true);
    b.rtr = true;
    b.dlc = 8;
    Bus bus(500e3, 2e6);
    bus.idle(12);
    bus.frame(a);
    bus.frame(b);
    bus.idle(5);
    const Result r = run(bus, DtClassic);
    CHECK_EQ(r.events.size(), 2);
    expectFrame(r, 0, a);
    expectFrame(r, 1, b);
    if (r.events.size() == 2) {
        CHECK(r.textOf(r.events[0]).data == "ID 0x7FF RTR [2]");
        CHECK(r.textOf(r.events[1]).data == "ID 0x00012345 x RTR [8]");
    }
}

TEST(can_data_0_and_8_bytes)
{
    const Frame a = classic(0x000, {});
    const Frame b = classic(0x7FF, {0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00});
    Frame c = classic(0x555, {0xAA});
    c.dlc = 15; // classical DLC 9-15 means 8 bytes
    c.data = seq(8, 1);
    Bus bus(500e3, 2e6);
    bus.idle(12);
    bus.frame(a);
    bus.frame(b);
    bus.frame(c);
    bus.idle(5);
    const Result r = run(bus, DtClassic);
    CHECK_EQ(r.events.size(), 3);
    expectFrame(r, 0, a);
    expectFrame(r, 1, b);
    expectFrame(r, 2, c);
    if (r.events.size() == 3) {
        CHECK(r.textOf(r.events[0]).data == "ID 0x000 [0]");
        CHECK(r.textOf(r.events[2]).data == "ID 0x555 [8] 01 26 4B 70 95 BA DF 04");
    }
}

TEST(can_fd_frames)
{
    // Short (12 bytes, CRC-17) and long (64 and 20 bytes, CRC-21), with and
    // without bit rate switch; an extended ID with ESI set.
    std::vector<Frame> frames = {
        fd(0x123, seq(12, 3), false),
        fd(0x123, seq(12, 3), true),
        fd(0x456, seq(64, 9), false),
        fd(0x456, seq(64, 9), true),
        fd(0x0AB, seq(20, 0), true),
        fd(0x1ABCDEF0, seq(12, 0x40), true, true),
        fd(0x001, {}, true),
        fd(0x002, seq(16, 0xF0), true),
    };
    frames[5].esi = true;
    Bus bus(500e3, 2e6);
    bus.idle(12);
    for (const Frame &f : frames)
        bus.frame(f);
    bus.idle(5);
    const Result r = run(bus, DtFd);
    CHECK_EQ(r.events.size(), frames.size());
    for (size_t i = 0; i < frames.size(); ++i)
        expectFrame(r, i, frames[i]);
    CHECK(r.notes.empty());
    if (r.events.size() == frames.size()) {
        CHECK(r.textOf(r.events[5]).data ==
              "ID 0x1ABCDEF0 x FD BRS ESI [12] 40 65 8A AF D4 F9 1E 43 68 8D B2 D7");
        CHECK(r.textOf(r.events[0]).data == "ID 0x123 FD [12] 03 28 4D 72 97 BC E1 06 2B 50 75 9A");
    }
}

TEST(can_fd_data_ends_in_five_equal_bits)
{
    // The data field ends after five equal bits: only the fixed stuff bit
    // follows (ISO 11898-1:2015), and it is not counted in the stuff count.
    Bus bus(500e3, 2e6);
    bus.idle(12);
    std::vector<Frame> found;
    for (int v = 0; v < 256 && found.size() < 3; ++v) {
        const Frame f = fd(0x321 + uint32_t(found.size()), {0x5A, uint8_t(v)}, (v & 1) != 0);
        if (build(f).runAtDataEnd == 5) {
            found.push_back(f);
            bus.frame(f);
        }
    }
    found.push_back(fd(0x330, {0x00}, false));
    found.push_back(fd(0x331, {0xFF, 0xFF}, true));
    bus.frame(found[found.size() - 2]);
    bus.frame(found.back());
    bus.idle(5);
    CHECK(found.size() >= 3);
    const Result r = run(bus, DtFd);
    CHECK_EQ(r.events.size(), found.size());
    for (size_t i = 0; i < found.size(); ++i)
        expectFrame(r, i, found[i]);
}

TEST(can_classic_stuff_bit_after_crc)
{
    // A CRC that ends in five equal bits is followed by a stuff bit before
    // the CRC delimiter.
    Frame f;
    bool got = false;
    for (int v = 0; v < 65536 && !got; ++v) {
        f = classic(0x2A5, {uint8_t(v), uint8_t(v >> 8)});
        got = build(f).stuffAfterCrc;
    }
    CHECK(got);
    Bus bus(500e3, 2e6);
    bus.idle(12);
    bus.frame(f);
    bus.frame(classic(0x100, {0x42}));
    bus.idle(5);
    const Result r = run(bus, DtClassic);
    CHECK_EQ(r.events.size(), 2);
    expectFrame(r, 0, f);
    expectFrame(r, 1, classic(0x100, {0x42}));
}

TEST(can_crc_error)
{
    Frame bad = classic(0x0F0, {0xDE, 0xAD});
    bad.crcXor = 0x0010;
    Frame fdBad = fd(0x0F1, seq(24, 5), true);
    fdBad.crcXor = 0x1;
    const Frame good = classic(0x0F2, {0xBE, 0xEF});
    Bus bus(500e3, 2e6);
    bus.idle(12);
    // Receivers start their error flag after the ACK delimiter (first EOF bit).
    auto b1 = build(bad).bits;
    bus.bits(b1, b1.size() - 7);
    bus.errorFrame();
    auto b2 = build(fdBad).bits;
    bus.bits(b2, b2.size() - 7);
    bus.errorFrame();
    bus.frame(good);
    bus.idle(5);
    const Result r = run(bus, DtFd);
    CHECK_EQ(r.events.size(), 5);
    expectFrame(r, 0, bad, CheckError);
    CHECK(r.events.size() > 1 && r.events[1].kind == can::ErrorFrame);
    CHECK(r.events.size() > 1 && r.events[1].value == 6);
    expectFrame(r, 2, fdBad, CheckError);
    CHECK(r.events.size() > 3 && r.events[3].kind == can::ErrorFrame);
    expectFrame(r, 4, good);
    if (r.events.size() == 5)
        CHECK(r.textOf(r.events[1]).type == "Error frame");
}

TEST(can_fd_stuff_count_error)
{
    // A wrong stuff count with a CRC made over it: the CRC matches, the count
    // does not (ISO 11898-1:2015 treats it as a CRC error).
    Frame f = fd(0x77, seq(8, 0), true);
    f.countXor = 0xA; // two Gray bits wrong, parity still even
    Frame g = fd(0x78, seq(8, 0), true);
    g.countXor = 0x1; // parity only
    Bus bus(500e3, 2e6);
    bus.idle(12);
    auto b = build(f).bits;
    bus.bits(b, b.size() - 7);
    bus.errorFrame();
    b = build(g).bits;
    bus.bits(b, b.size() - 7);
    bus.errorFrame();
    bus.idle(2);
    const Result r = run(bus, DtFd);
    CHECK_EQ(r.events.size(), 4);
    if (r.events.size() == 4) {
        CHECK_EQ(r.events[0].flags, CheckError);
        CHECK_EQ(r.events[0].check, r.events[0].checkCalc);
        CHECK_EQ(r.events[2].flags, CheckError);
        CHECK(r.events[2].aux & can::AuxStuffParity);
        CHECK(!(r.events[0].aux & can::AuxStuffParity));
    }
}

TEST(can_stuff_error)
{
    // Six equal bits in the data field, an error flag right after them, and
    // the next frame decoded as usual. Classical and FD (in the data phase).
    const Frame f = classic(0x3C3, {0x00, 0x00, 0x11});
    const Frame g = fd(0x3C4, {0xFF, 0xFF, 0x00, 0x00}, true);
    const Frame next = classic(0x3C5, {0x99});
    Bus bus(500e3, 2e6);
    bus.idle(12);
    for (const Frame *x : {&f, &g}) {
        Built b = build(*x);
        CHECK(b.firstDataStuff > 0);
        const size_t j = size_t(b.firstDataStuff);
        b.bits[j].v = !b.bits[j].v; // the stuff bit sent with the wrong level
        bus.bits(b.bits, j + 1);
        bus.errorFrame();
    }
    bus.frame(next);
    bus.idle(5);
    const Result r = run(bus, DtFd);
    CHECK_EQ(r.events.size(), 5);
    if (r.events.size() == 5) {
        CHECK(r.events[0].kind == can::Frame);
        CHECK_EQ(r.events[0].flags, StuffError | NotChecked);
        CHECK_EQ(r.events[0].value, 0x3C3);
        CHECK_EQ(r.events[0].count, 0); // the first data byte was not complete
        CHECK(r.events[1].kind == can::ErrorFrame);
        CHECK_EQ(r.events[2].flags, StuffError | NotChecked);
        CHECK_EQ(r.events[2].value, 0x3C4);
        CHECK(r.events[2].aux & can::AuxBrs);
        CHECK(r.events[3].kind == can::ErrorFrame);
    }
    expectFrame(r, 4, next);
}

TEST(can_nack)
{
    // No node acknowledges: ACK slot recessive, then the transmitter's error
    // flag. An error flag starts at the bit after the one the error was
    // detected in (only a CRC error's flag waits for the bit after the ACK
    // delimiter: can_crc_error), so here it takes the ACK delimiter's place:
    // 6 dominant bits from there, all of them the flag's, and no form error
    // on the frame. Then the frame again, acknowledged.
    Frame f = classic(0x055, {0x01});
    f.ack = false;
    Frame g = fd(0x056, seq(12, 7), true);
    g.ack = false;
    Bus bus(500e3, 2e6);
    bus.idle(12);
    auto b = build(f).bits;
    bus.bits(b, b.size() - 8); // up to the ACK slot
    bus.errorFrame();
    f.ack = true;
    bus.frame(f);
    b = build(g).bits;
    bus.bits(b, b.size() - 8);
    bus.errorFrame();
    bus.idle(2);
    const Result r = run(bus, DtFd);
    CHECK_EQ(r.events.size(), 5);
    f.ack = false;
    expectFrame(r, 0, f, Nack);
    CHECK(r.events.size() > 1 && r.events[1].kind == can::ErrorFrame);
    CHECK(r.events.size() > 1 && r.events[1].value == 6);
    CHECK(r.events.size() > 1 && r.events[1].start == r.events[0].end);
    f.ack = true;
    expectFrame(r, 2, f);
    expectFrame(r, 3, g, Nack);
    CHECK(r.events.size() > 4 && r.events[4].kind == can::ErrorFrame && r.events[4].value == 6);
    {
        // A dominant ACK delimiter that is not a flag (one bit, after a
        // recessive ACK slot) is a form error of the frame.
        Frame x = classic(0x058, {0x03});
        x.ack = false;
        Bus one(500e3, 2e6);
        one.idle(12);
        auto xb = build(x).bits;
        xb[xb.size() - 8].v = false; // the ACK delimiter
        one.bits(xb);
        one.idle(14);
        const Result r1 = run(one, DtClassic);
        CHECK_EQ(r1.events.size(), 1);
        if (r1.events.size() == 1)
            CHECK_EQ(r1.events[0].flags, Nack | FramingError);
    }
    // No error flag at all after a missing ACK (a lone node on a bench).
    Frame h = classic(0x057, {0x02});
    h.ack = false;
    Bus lone(500e3, 2e6);
    lone.idle(12);
    lone.frame(h);
    lone.idle(5);
    const Result r2 = run(lone, DtClassic);
    CHECK_EQ(r2.events.size(), 1);
    expectFrame(r2, 0, h, Nack);
}

TEST(can_partial)
{
    // The record ends inside the data field of the second frame.
    const Frame a = classic(0x101, {0x11});
    const Frame b = classic(0x102, {0x21, 0x22, 0x23, 0x24});
    Bus bus(500e3, 2e6);
    bus.idle(12);
    bus.frame(a);
    const double bStart = bus.s.t;
    bus.frame(b);
    // SOF + 11 ID + RTR IDE r0 + DLC 4 = 19 bits, then 2.5 bytes: cut after
    // 19 + 20 bits plus the stuff bits in front of them (none in 0x21 0x22).
    const double total = bStart + (19 + 20 + 0.3) / 500e3;
    const Result r = run(bus, DtClassic, total);
    CHECK_EQ(r.events.size(), 2);
    expectFrame(r, 0, a);
    if (r.events.size() == 2) {
        const Event &e = r.events[1];
        CHECK_EQ(e.flags, Partial | NotChecked);
        CHECK_EQ(e.value, 0x102);
        CHECK_EQ(e.bits, 11);
        CHECK(e.aux & can::AuxDlcValid);
        CHECK_EQ(e.count, 2);
        CHECK_EQ(e.end, int64_t(total / DtClassic));
        CHECK(r.textOf(e).data == "ID 0x102 [4] 21 22");
    }
    // Cut inside the ID: no ID.
    const Result r2 = run(bus, DtClassic, bStart + 6.5 / 500e3);
    CHECK_EQ(r2.events.size(), 2);
    if (r2.events.size() == 2) {
        CHECK_EQ(r2.events[1].bits, 0);
        CHECK_EQ(r2.events[1].flags, Partial | NotChecked);
        CHECK(r2.textOf(r2.events[1]).label == "?");
    }
}

TEST(can_record_starts_mid_frame)
{
    // Cropped at every point of frame A (an FD frame then a classical one),
    // the decoder never reports a piece of A: only B (and C) come out.
    const Frame a = fd(0x2AA, seq(16, 0x31), true);
    const Frame b = classic(0x155, {0x00, 0x0F, 0xF0});
    const Frame c = classic(0x156, {0x01});
    Bus bus(500e3, 2e6);
    bus.idle(12);
    bus.frame(a);
    const double bAt = bus.s.t;
    bus.frame(b);
    bus.frame(c);
    bus.idle(5);
    int bad = 0, steps = 0;
    for (double from = 12.2 / 500e3; from < bAt; from += 0.23 / 500e3, ++steps) {
        Result r;
        decodeCan(digital(crop(bus.s, from), DtFd), DtFd, CanOptions{}, r);
        const bool ok = r.events.size() == 2 && r.events[0].value == 0x155 && r.events[0].flags == 0 &&
                        r.events[1].value == 0x156 && r.events[1].flags == 0;
        if (!ok) {
            ++bad;
            if (bad < 4)
                std::printf("  crop at %.2f bits: %zu events\n", from * 500e3, r.events.size());
        }
    }
    CHECK(steps > 300);
    CHECK_EQ(bad, 0);
    // Cropped inside the data phase: a note says so.
    Result r;
    decodeCan(digital(crop(bus.s, 12.2 / 500e3 + 30.0 / 500e3), DtFd), DtFd, CanOptions{}, r);
    CHECK_EQ(r.notes.size(), 1);
}

TEST(can_beyond_512_frames)
{
    // 600 frames back to back (3 bits of intermission), mixed formats, the
    // transmitter's clock 0.4 % slow: resynchronisation keeps the long ones.
    Bus bus(500e3 / 1.004, 2e6 / 1.004);
    std::vector<Frame> frames;
    for (int i = 0; i < 600; ++i) {
        const int kind = i % 4;
        Frame f;
        if (kind == 0)
            f = classic(uint32_t(i * 13) & 0x7FF, seq(i % 9, i));
        else if (kind == 1)
            f = classic(uint32_t(i * 7919) & 0x1FFFFFFF, seq(8, i * 3), true);
        else if (kind == 2)
            f = fd(uint32_t(i) & 0x7FF, seq(64, i), true);
        else
            f = fd(uint32_t(i * 31) & 0x1FFFFFFF, seq(i % 2 ? 12 : 20, i), i % 3 != 0, true);
        frames.push_back(f);
    }
    bus.idle(12);
    for (const Frame &f : frames)
        bus.frame(f);
    bus.idle(5);
    const Result r = run(bus, DtFd);
    CHECK_EQ(r.events.size(), 600);
    int wrong = 0;
    for (size_t i = 0; i < r.events.size() && i < frames.size(); ++i) {
        const Event &e = r.events[i];
        const Frame &f = frames[i];
        wrong += e.value != f.id || e.flags != 0 || e.count != f.data.size() ||
                 (e.count && std::memcmp(r.payload(e), f.data.data(), e.count) != 0);
    }
    CHECK_EQ(wrong, 0);
    CHECK(r.notes.empty());
}

TEST(can_overload_frame)
{
    const Frame a = classic(0x010, {0x01});
    const Frame b = classic(0x011, {0x02});
    Bus bus(500e3, 2e6);
    bus.idle(12);
    bus.bits(build(a).bits);
    bus.idle(1);     // first intermission bit
    bus.dominant(6); // an overload flag in the second
    bus.idle(8 + 3); // overload delimiter, intermission
    bus.frame(b);
    bus.idle(5);
    const Result r = run(bus, DtClassic);
    CHECK_EQ(r.events.size(), 3);
    expectFrame(r, 0, a);
    CHECK(r.events.size() > 1 && r.events[1].kind == can::Overload);
    expectFrame(r, 2, b);
    if (r.events.size() == 3)
        CHECK(r.textOf(r.events[1]).label == "OVL");
}

TEST(can_sample_rate)
{
    const Frame f = classic(0x123, {0x01, 0x02});
    Bus bus(500e3, 2e6);
    bus.idle(12);
    bus.frame(f);
    bus.idle(5);
    // 3 samples a bit: a note, nothing decoded.
    const Result r1 = run(bus, 1.0 / 1.5e6);
    CHECK_EQ(r1.events.size(), 0);
    CHECK_EQ(r1.notes.size(), 1);
    // 5.3 samples a bit: a note, still decoded.
    const Result r2 = run(bus, 1.0 / 2.65e6);
    CHECK_EQ(r2.notes.size(), 1);
    CHECK_EQ(r2.events.size(), 1);
    expectFrame(r2, 0, f);
    // A classical bus sampled too slowly for a 2 Mbit/s data phase but well
    // for 500 kbit/s: no FD note.
    const Result r3 = run(bus, 1.0 / 5e6);
    CHECK(r3.notes.empty());
    // FD data phase at 4.3 samples a bit: a note, decoded; at 2.15: a note
    // and the frame stops at BRS, not checked.
    const Frame g = fd(0x124, seq(12, 1), true);
    Bus fdBus(500e3, 2e6);
    fdBus.idle(12);
    fdBus.frame(g);
    fdBus.frame(f);
    fdBus.idle(5);
    const Result r4 = run(fdBus, 1.0 / 8.6e6);
    CHECK_EQ(r4.notes.size(), 1);
    CHECK_EQ(r4.events.size(), 2);
    expectFrame(r4, 0, g);
    expectFrame(r4, 1, f);
    const Result r5 = run(fdBus, 1.0 / 4.3e6);
    CHECK_EQ(r5.notes.size(), 1);
    CHECK_EQ(r5.events.size(), 2);
    if (r5.events.size() == 2) {
        CHECK_EQ(r5.events[0].flags, NotChecked);
        CHECK_EQ(r5.events[0].value, 0x124);
        CHECK(!(r5.events[0].aux & can::AuxDlcValid));
    }
    expectFrame(r5, 1, f);
}

TEST(can_options_rates)
{
    // 125 kbit/s at sample point 75 %, FD data 5 Mbit/s at 80 %.
    CanOptions o;
    o.bitrate = 125e3;
    o.samplePoint = 750;
    o.dataBitrate = 5e6;
    o.dataSamplePoint = 800;
    Bus bus(125e3, 5e6, 0.75, 0.8);
    const Frame a = fd(0x5A5, seq(48, 2), true);
    const Frame b = classic(0x1FFFFFFF, seq(5, 200), true);
    bus.idle(12);
    bus.frame(a);
    bus.frame(b);
    bus.idle(5);
    const double dt = 1.0 / 31.3e6; // 250 a nominal bit, 6.26 a data bit
    Result r;
    decodeCan(digital(bus.s, dt), dt, o, r);
    CHECK_EQ(r.events.size(), 2);
    expectFrame(r, 0, a);
    expectFrame(r, 1, b);
    CHECK(r.notes.empty());
}

TEST(can_fd_sample_point_mismatch)
{
    // The bus uses 80 % / 70 % sample points, the decoder its defaults
    // (87.5 % / 75 %): BRS is read at its middle, and after each rate switch
    // the first edge sets the data bit grid. ESI both ways (ESI recessive
    // leaves no edge right after BRS).
    Bus bus(500e3, 2e6, 0.80, 0.70);
    std::vector<Frame> frames;
    for (int i = 0; i < 8; ++i) {
        Frame f = fd(0x300 + uint32_t(i), seq(i % 2 ? 12 : 64, i), true, i % 3 == 0);
        f.esi = i & 2;
        frames.push_back(f);
    }
    bus.idle(12);
    for (const Frame &f : frames)
        bus.frame(f);
    bus.idle(5);
    const Result r = run(bus, DtFd);
    CHECK_EQ(r.events.size(), frames.size());
    for (size_t i = 0; i < frames.size(); ++i)
        expectFrame(r, i, frames[i]);
}

TEST(can_fd_fixed_stuff_bit_error)
{
    // A fixed stuff bit in the CRC field equal to the bit before it: a form
    // error (Bosch, "CAN FD error detection", iCC 2015).
    const Frame f = fd(0x0C0, seq(8, 3), true);
    Built b = build(f);
    const size_t j = b.crcFieldStart + 5; // the fixed stuff bit after the stuff count
    b.bits[j].v = !b.bits[j].v;
    Bus bus(500e3, 2e6);
    bus.idle(12);
    bus.bits(b.bits, j + 1);
    bus.errorFrame();
    bus.frame(classic(0x0C1, {0x01}));
    bus.idle(2);
    const Result r = run(bus, DtFd);
    CHECK_EQ(r.events.size(), 3);
    if (r.events.size() == 3) {
        CHECK_EQ(r.events[0].flags, FramingError | NotChecked);
        CHECK_EQ(r.events[0].count, 8);
        CHECK(r.events[1].kind == can::ErrorFrame);
    }
    expectFrame(r, 2, classic(0x0C1, {0x01}));
}

TEST(can_short_lead_in)
{
    // Only 3 recessive bits before the first frame: kept, as its CRC checks
    // (also when not acknowledged).
    Frame a = classic(0x061, {0x10, 0x20});
    a.ack = false;
    const Frame b = fd(0x062, seq(12, 4), true);
    Bus bus(500e3, 2e6);
    bus.idle(3);
    bus.frame(a, 11);
    bus.idle(3);
    bus.frame(b);
    bus.idle(2);
    const Result r = run(bus, DtFd);
    CHECK_EQ(r.events.size(), 2);
    expectFrame(r, 0, a, Nack);
    expectFrame(r, 1, b);
    CHECK(r.notes.empty());
    Bus bus2(500e3, 2e6);
    bus2.idle(2);
    bus2.frame(b);
    const Result r2 = run(bus2, DtFd);
    CHECK_EQ(r2.events.size(), 1);
    expectFrame(r2, 0, b);
}

TEST(can_reference_matches_real_frames)
{
    // The CRC fields and stuff counts of real ISO CAN FD frames, read off a
    // bus (tests/can_fd_capture_test.cpp: ID 0x42, data 00 01 02 ...). The
    // frame builder above must make the same: this ties its FD rules (the
    // CRCs' start value, what they cover, the stuff count) to a real
    // controller and not only to this project's reading of the standard.
    struct Real {
        bool ext, brs;
        int bytes;
        uint32_t crc;
        int stuffCount;
    };
    const Real real[] = {
        {false, false, 8, 0x0B59A, 2},    {false, true, 8, 0x1B77F, 2},    {true, false, 8, 0x02D8B, 5},
        {true, true, 8, 0x12F6E, 5},      {false, false, 64, 0x1BAD13, 2}, {false, true, 64, 0x155D3B, 2},
        {true, false, 64, 0x1BC76F, 5},   {true, true, 64, 0x153747, 5},
    };
    for (const Real &x : real) {
        std::vector<uint8_t> d;
        for (int i = 0; i < x.bytes; ++i)
            d.push_back(uint8_t(i));
        const Built b = build(fd(0x42, d, x.brs, x.ext));
        CHECK_EQ(b.crc, x.crc);
        CHECK_EQ(b.stuffCount % 8, x.stuffCount);
    }
}

TEST(can_fd_switch_point_unknown_esi_recessive)
{
    // The transmitter's sample points differ from the options (the decoder's
    // defaults are 87.5 % / 75 %) and ESI is recessive, so no edge shows
    // where the bit rate switched: the decoder has to find the switch point
    // from the frame itself. Every frame here has ESI recessive (nothing to
    // learn from another frame), at 2 and 5 Mbit/s, CRC-17 and CRC-21.
    struct Case {
        double data, spn, spd;
    };
    const Case cases[] = {{2e6, 0.75, 0.80}, {2e6, 0.75, 0.60}, {2e6, 0.80, 0.60}, {5e6, 0.75, 0.80},
                          {5e6, 0.80, 0.70}, {5e6, 0.70, 0.75}, {2e6, 0.90, 0.60}};
    for (const Case &c : cases) {
        for (double lead : {12.0, 12.3, 12.7}) {
            Bus bus(500e3, c.data, c.spn, c.spd);
            std::vector<Frame> frames;
            for (int i = 0; i < 6; ++i) {
                Frame f = fd(0x470 + uint32_t(i), seq(i % 2 ? 3 : 20, 0xEF + i * 29), true, i == 4);
                f.esi = true;
                frames.push_back(f);
            }
            bus.idle(lead);
            for (const Frame &f : frames)
                bus.frame(f);
            bus.idle(5);
            CanOptions o;
            o.dataBitrate = c.data;
            const double dt = 1.0 / (c.data * 6.85);
            const Result r = run(bus, dt, -1.0, o);
            CHECK_EQ(r.events.size(), frames.size());
            if (r.events.size() != frames.size())
                std::printf("  data %.0f M, bus sample points %.2f/%.2f, lead %.1f\n", c.data / 1e6, c.spn, c.spd,
                            lead);
            for (size_t i = 0; i < frames.size(); ++i)
                expectFrame(r, i, frames[i]);
        }
    }
    // The frame named in the review: 500k/2M, 75 % / 60 %, ID 0x476, EF BD E6.
    Frame f = fd(0x476, {0xEF, 0xBD, 0xE6}, true);
    f.esi = true;
    Bus bus(500e3, 2e6, 0.75, 0.60);
    bus.idle(12);
    bus.frame(f);
    bus.idle(6);
    const Result r = run(bus, 1.0 / (500e3 * 20.0));
    CHECK_EQ(r.events.size(), 1);
    expectFrame(r, 0, f);
}

TEST(can_sof_after_error_delimiter)
{
    // A frame may start in the third intermission bit, so 10 recessive bits
    // after an error flag (8 of the delimiter, 2 of intermission) are enough
    // before its SOF. An overload flag in the second intermission bit comes
    // after 9: that one is a flag, not a frame.
    const Frame f = classic(0x3C3, {0x00, 0x00, 0x11});
    const Frame next = classic(0x3C5, {0x99});
    Built b = build(f);
    CHECK(b.firstDataStuff > 0);
    const size_t j = size_t(b.firstDataStuff);
    b.bits[j].v = !b.bits[j].v; // a stuff error, then the error flag
    {
        Bus bus(500e3, 2e6);
        bus.idle(12);
        bus.bits(b.bits, j + 1);
        bus.dominant(6);
        bus.idle(10);
        bus.frame(next);
        bus.idle(5);
        const Result r = run(bus, DtClassic);
        CHECK_EQ(r.events.size(), 3);
        if (r.events.size() == 3) {
            CHECK_EQ(r.events[0].flags, StuffError | NotChecked);
            CHECK(r.events[1].kind == can::ErrorFrame);
        }
        expectFrame(r, 2, next);
    }
    {
        Bus bus(500e3, 2e6);
        bus.idle(12);
        bus.bits(b.bits, j + 1);
        bus.dominant(6);
        bus.idle(9);
        bus.dominant(6); // an overload flag from the second intermission bit
        bus.idle(11);
        bus.frame(next);
        bus.idle(5);
        const Result r = run(bus, DtClassic);
        CHECK_EQ(r.events.size(), 4);
        if (r.events.size() == 4) {
            CHECK_EQ(r.events[0].flags, StuffError | NotChecked);
            CHECK(r.events[1].kind == can::ErrorFrame);
            CHECK(r.events[2].kind == can::ErrorFrame);
            CHECK_EQ(r.events[2].value, 6);
        }
        expectFrame(r, 3, next);
    }
}

TEST(can_fd_ack_two_bits)
{
    // ISO 11898-1: in an FD frame the receivers' ACKs may not line up, so a
    // dominant ACK two bits long is valid. In a classical frame the second
    // dominant bit is the ACK delimiter: a form error.
    const Frame next = classic(0x124, {0x01});
    for (bool isFd : {true, false}) {
        const Frame f = isFd ? fd(0x321, seq(8, 3), true) : classic(0x321, seq(8, 3));
        Bus bus(500e3, 2e6);
        bus.idle(12);
        const auto b = build(f).bits;
        bus.bits(b, b.size() - 8); // up to the ACK slot (dominant)
        bus.dominant(1);           // its second bit
        bus.idle(1 + 7 + 3);
        bus.frame(next);
        bus.idle(5);
        const Result r = run(bus, DtFd);
        CHECK_EQ(r.events.size(), 2);
        expectFrame(r, 0, f, isFd ? 0 : FramingError);
        expectFrame(r, 1, next);
    }
}

TEST(can_last_eof_bit_dominant)
{
    // A dominant last EOF bit does not spoil the frame for a receiver: the
    // frame stands and an overload flag follows from that bit on.
    const Frame f = classic(0x123, {0xAA, 0x55});
    const Frame next = classic(0x124, {0x01});
    Bus bus(500e3, 2e6);
    bus.idle(12);
    const auto b = build(f).bits;
    bus.bits(b, b.size() - 1);
    bus.dominant(6);
    bus.idle(8 + 3);
    bus.frame(next);
    bus.idle(5);
    const Result r = run(bus, DtClassic);
    CHECK_EQ(r.events.size(), 3);
    expectFrame(r, 0, f);
    if (r.events.size() == 3) {
        CHECK(r.events[1].kind == can::Overload);
        CHECK_EQ(r.events[1].value, 6);
        CHECK_EQ(r.events[1].start, r.events[0].end);
    }
    expectFrame(r, 2, next);
}

TEST(can_spike_of_one_sample)
{
    // A spike of one sample (noise, ringing after an edge) at any place in a
    // frame, of either level, neither moves the bit clock nor reads as a
    // bit: a real bit is never that short. Classical at 8.6 samples a bit,
    // FD with BRS at 6.85 samples a data bit.
    for (bool isFd : {false, true}) {
        const Frame f = isFd ? fd(0x2AB, {0xF0, 0x0F, 0xFF, 0x12, 0x00, 0x81}, true)
                             : classic(0x2AB, {0xF0, 0x0F, 0xFF, 0x12});
        const double dt = isFd ? DtFd : DtClassic;
        Bus bus(500e3, 2e6);
        bus.idle(12);
        bus.frame(f);
        bus.idle(5);
        const std::vector<float> v = bus.s.sample(dt);
        const size_t from = size_t(11.0 / 500e3 / dt), to = v.size() - size_t(6.0 / 500e3 / dt);
        int tried[2] = {0, 0}, bad[2] = {0, 0};
        for (size_t i = from; i < to; ++i) {
            const bool level = v[i] > 1.65f;
            bool alone = true; // two samples of its own level on each side
            for (size_t k = i - 2; k <= i + 2; ++k)
                alone = alone && (v[k] > 1.65f) == level;
            if (!alone)
                continue; // at an edge it would move the edge: no spike
            std::vector<float> w = v;
            w[i] = level ? 0.0f : 3.3f;
            Result r;
            decodeCan(digitize(w.data(), w.size(), 1.65f, 0.2f), dt, CanOptions{}, r);
            ++tried[level];
            const bool ok = r.events.size() == 1 && r.events[0].flags == 0 && r.events[0].value == f.id &&
                            r.events[0].count == f.data.size() &&
                            std::memcmp(r.payload(r.events[0]), f.data.data(), f.data.size()) == 0;
            bad[level] += !ok;
        }
        CHECK(tried[0] > 100 && tried[1] > 100);
        CHECK_EQ(bad[1], 0); // a dominant spike in a recessive stretch
        CHECK_EQ(bad[0], 0); // a recessive spike in a dominant stretch
    }
}
