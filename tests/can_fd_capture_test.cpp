// Real ISO CAN FD frames from a bus, as a check of the decoder that does not
// rest on this project's own reading of ISO 11898-1: the FD CRCs (17 and 21
// bits, their start value, the stuff bits and the stuff count they cover),
// the fixed stuff bits and the bit rate switch.
//
// Source: sigrok-dumps, can/can_fd/arbitrary_traffic/*.sr
// (git://sigrok.org/sigrok-dumps). Licence, from its README: "Unless noted
// otherwise, all dump files are hereby released into the public domain by
// their authors"; that directory's own README notes nothing else.
//
// The capture, from that README: a PEAK PCAN-USB Pro FD (two ports wired
// together, both acknowledging) driven by PCAN-View, on a DSLogic Plus logic
// analyzer at 100 MHz. Nominal 1 Mbit/s with a 75 % sample point, data
// 2 Mbit/s with 80 %, ISO mode on. Every frame has ID 0x42 and data counting
// up from 0x00.
//
// Each array holds the samples from one edge to the next, from the record's
// start on; the line starts recessive (high). The idle line before the frame
// is cut to 2000 samples at most and the one after it to 1000.
#include "check.h"
#include "core/decode_can.h"

#include <cstdint>
#include <cstdio>

using namespace dec;

namespace {

// can_fd_std_without_brs_8.sr: 60 edges; idle before the frame 4007 samples (kept: 2000), after it 3481.
const uint16_t kStdNoBrs8[] = {
    2000, 500, 200, 400, 100, 300, 100, 300, 100, 500, 101, 499, 101, 499, 101, 299, 101, 499, 101,
    99, 101, 499, 101, 200, 200, 500, 200, 500, 100, 200, 100, 100, 100, 500, 300, 500, 100, 100,
    300, 200, 200, 100, 100, 100, 100, 100, 100, 100, 101, 99, 101, 99, 301, 200, 300, 100, 100,
    200, 110, 100,
};

// can_fd_std_brs_8.sr: 60 edges; idle before the frame 1014 samples (kept: 1014), after it 1768.
const uint16_t kStdBrs8[] = {
    1014, 500, 200, 400, 100, 300, 100, 101, 84, 51, 49, 251, 49, 250, 50, 251, 49, 151, 49, 251,
    49, 51, 49, 251, 49, 101, 99, 251, 99, 251, 49, 101, 49, 51, 49, 251, 150, 250, 50, 50, 150,
    100, 100, 50, 150, 50, 50, 50, 50, 50, 100, 50, 50, 50, 100, 50, 200, 50, 131, 101,
};

// can_fd_ext_without_brs_8.sr: 66 edges; idle before the frame 2040 samples (kept: 2000), after it 3251.
const uint16_t kExtNoBrs8[] = {
    2000, 500, 100, 500, 100, 200, 200, 500, 100, 500, 100, 101, 99, 401, 99, 201, 99, 301, 99, 501,
    100, 500, 100, 500, 100, 300, 100, 500, 100, 100, 100, 500, 100, 200, 200, 500, 200, 500, 100,
    200, 100, 101, 99, 501, 299, 501, 99, 101, 299, 101, 399, 401, 100, 200, 200, 100, 300, 200,
    100, 100, 100, 100, 100, 100, 206, 101,
};

// can_fd_ext_brs_8.sr: 68 edges; idle before the frame 2047 samples (kept: 2000), after it 8535.
const uint16_t kExtBrs8[] = {
    2000, 501, 99, 501, 100, 200, 200, 500, 100, 500, 100, 100, 100, 400, 100, 200, 100, 100, 85,
    50, 50, 250, 50, 250, 50, 250, 50, 150, 50, 250, 50, 50, 50, 250, 50, 100, 100, 250, 100, 251,
    49, 101, 49, 51, 49, 251, 149, 251, 49, 51, 149, 51, 199, 51, 49, 101, 49, 101, 149, 51, 49, 51,
    99, 101, 149, 101, 81, 100,
};

// can_fd_std_without_brs_64.sr: 280 edges; idle before the frame 19983 samples (kept: 2000), after it 20598.
const uint16_t kStdNoBrs64[] = {
    2000, 500, 200, 400, 100, 300, 100, 300, 400, 500, 100, 500, 100, 500, 201, 499, 101, 99, 101,
    499, 101, 199, 201, 500, 200, 500, 100, 200, 100, 100, 100, 500, 300, 500, 100, 100, 300, 400,
    100, 500, 100, 200, 100, 200, 100, 400, 101, 99, 101, 499, 201, 99, 201, 399, 201, 500, 100,
    100, 200, 100, 100, 400, 300, 500, 500, 400, 100, 500, 100, 200, 100, 300, 100, 300, 100, 200,
    100, 400, 101, 199, 201, 299, 101, 99, 101, 499, 201, 100, 100, 100, 100, 300, 100, 100, 200,
    400, 100, 100, 300, 300, 200, 500, 100, 100, 200, 200, 100, 300, 200, 100, 100, 400, 200, 100,
    200, 300, 300, 500, 401, 100, 100, 299, 401, 400, 500, 300, 100, 500, 100, 200, 100, 400, 100,
    200, 100, 300, 100, 300, 100, 300, 200, 200, 100, 200, 100, 400, 101, 199, 101, 99, 101, 199,
    101, 199, 201, 299, 101, 199, 301, 200, 100, 100, 100, 500, 200, 100, 100, 200, 100, 200, 100,
    100, 100, 100, 100, 300, 100, 100, 100, 100, 200, 200, 100, 100, 200, 400, 100, 100, 200, 100,
    100, 200, 100, 100, 300, 300, 100, 100, 401, 199, 201, 499, 101, 100, 200, 300, 100, 200, 200,
    200, 100, 300, 200, 200, 200, 200, 200, 100, 100, 400, 200, 100, 100, 100, 100, 200, 200, 100,
    200, 300, 200, 100, 300, 200, 300, 500, 401, 200, 100, 200, 300, 100, 100, 300, 300, 100, 200,
    200, 400, 400, 400, 100, 100, 200, 500, 400, 500, 100, 100, 200, 200, 100, 300, 100, 100, 100,
    200, 100, 100, 200, 201, 99, 201, 299, 201, 200, 100, 100, 211, 100,
};

// can_fd_std_brs_64.sr: 284 edges; idle before the frame 5014 samples (kept: 2000), after it 14315.
const uint16_t kStdBrs64[] = {
    2000, 501, 199, 401, 99, 301, 99, 101, 85, 50, 199, 251, 50, 250, 50, 250, 100, 250, 50, 50, 50,
    250, 50, 100, 100, 250, 100, 250, 50, 100, 50, 50, 50, 250, 150, 250, 50, 50, 150, 200, 50, 250,
    50, 100, 50, 100, 50, 200, 50, 51, 49, 251, 99, 51, 99, 201, 99, 251, 49, 51, 99, 51, 49, 201,
    149, 251, 249, 201, 49, 251, 50, 100, 50, 150, 50, 150, 50, 100, 50, 200, 50, 100, 100, 150, 50,
    50, 50, 250, 100, 50, 50, 50, 50, 150, 50, 50, 100, 200, 50, 50, 150, 150, 100, 250, 50, 50,
    100, 100, 50, 150, 100, 50, 50, 200, 100, 51, 99, 151, 149, 251, 199, 51, 49, 151, 199, 201,
    249, 151, 49, 251, 49, 101, 49, 201, 49, 101, 49, 151, 49, 151, 50, 150, 100, 100, 50, 100, 50,
    200, 50, 100, 50, 50, 50, 100, 50, 100, 100, 150, 50, 100, 150, 100, 50, 50, 50, 250, 100, 50,
    50, 100, 50, 100, 50, 50, 50, 50, 50, 150, 50, 50, 50, 50, 100, 100, 50, 50, 100, 200, 50, 50,
    100, 51, 49, 101, 49, 51, 149, 151, 49, 51, 199, 101, 99, 251, 49, 51, 99, 151, 49, 101, 99,
    101, 49, 151, 99, 101, 99, 101, 99, 51, 49, 201, 99, 51, 49, 51, 49, 101, 100, 50, 100, 150,
    100, 50, 150, 100, 150, 250, 200, 100, 50, 100, 150, 50, 50, 150, 150, 50, 100, 100, 200, 200,
    200, 50, 50, 100, 250, 201, 249, 51, 49, 101, 99, 51, 99, 51, 49, 51, 99, 51, 49, 51, 199, 51,
    99, 101, 49, 51, 99, 51, 49, 51, 131, 100,
};

// can_fd_ext_without_brs_64.sr: 290 edges; idle before the frame 9992 samples (kept: 2000), after it 28393.
const uint16_t kExtNoBrs64[] = {
    2000, 500, 100, 500, 100, 200, 200, 500, 100, 500, 100, 101, 99, 401, 99, 201, 99, 301, 399,
    501, 99, 501, 100, 500, 200, 500, 100, 100, 100, 500, 100, 200, 200, 500, 200, 500, 100, 200,
    100, 100, 100, 500, 300, 501, 99, 101, 299, 401, 99, 501, 100, 200, 100, 200, 100, 400, 100,
    100, 100, 500, 200, 100, 200, 400, 200, 500, 100, 100, 200, 100, 100, 400, 300, 501, 499, 401,
    99, 501, 99, 201, 99, 301, 100, 300, 100, 200, 100, 400, 100, 200, 200, 300, 100, 100, 100, 500,
    200, 100, 100, 100, 100, 300, 100, 100, 200, 400, 100, 101, 299, 301, 199, 501, 99, 101, 199,
    201, 99, 301, 199, 101, 99, 401, 200, 100, 200, 300, 300, 500, 400, 100, 100, 300, 400, 400,
    500, 301, 99, 500, 100, 201, 99, 401, 99, 201, 99, 301, 99, 301, 99, 301, 200, 200, 100, 200,
    100, 400, 100, 200, 100, 100, 100, 200, 100, 200, 200, 300, 100, 200, 300, 200, 100, 100, 100,
    500, 200, 101, 99, 201, 99, 201, 99, 101, 99, 101, 99, 301, 99, 101, 99, 101, 199, 201, 99, 101,
    199, 401, 100, 100, 200, 100, 100, 200, 100, 100, 300, 300, 100, 100, 400, 200, 200, 500, 100,
    100, 200, 300, 100, 200, 200, 201, 99, 301, 199, 201, 199, 201, 199, 101, 99, 401, 199, 101, 99,
    101, 99, 201, 199, 101, 200, 300, 200, 100, 300, 200, 300, 500, 400, 200, 100, 200, 300, 100,
    100, 300, 300, 101, 199, 201, 399, 401, 399, 101, 99, 201, 499, 401, 499, 101, 99, 101, 400,
    100, 200, 100, 100, 100, 300, 100, 100, 200, 200, 100, 100, 100, 200, 200, 300, 100, 206, 101,
};

// can_fd_ext_brs_64.sr: 296 edges; idle before the frame 4998 samples (kept: 2000), after it 12131.
const uint16_t kExtBrs64[] = {
    2000, 501, 99, 501, 99, 201, 199, 501, 99, 501, 99, 101, 99, 401, 100, 200, 100, 100, 85, 50,
    200, 250, 50, 250, 50, 250, 100, 250, 50, 50, 50, 250, 50, 100, 100, 250, 100, 250, 50, 100, 50,
    50, 50, 250, 150, 250, 50, 50, 150, 201, 49, 251, 49, 101, 49, 101, 49, 201, 49, 51, 49, 251,
    99, 51, 99, 201, 99, 251, 49, 51, 99, 51, 49, 201, 150, 250, 250, 200, 50, 250, 50, 100, 50,
    150, 50, 150, 50, 100, 50, 200, 50, 100, 100, 150, 50, 50, 50, 250, 100, 50, 50, 50, 50, 150,
    50, 50, 100, 200, 50, 50, 150, 150, 100, 250, 50, 51, 99, 101, 49, 151, 99, 51, 49, 201, 99, 51,
    99, 151, 149, 251, 199, 51, 49, 151, 199, 201, 249, 151, 49, 251, 50, 100, 50, 200, 50, 100, 50,
    150, 50, 150, 50, 150, 100, 100, 50, 100, 50, 200, 50, 100, 50, 50, 50, 100, 50, 100, 100, 150,
    50, 100, 150, 100, 50, 50, 50, 250, 100, 50, 50, 100, 50, 100, 50, 50, 50, 50, 50, 150, 50, 50,
    50, 50, 100, 101, 49, 51, 99, 201, 49, 51, 99, 51, 49, 101, 49, 51, 149, 151, 49, 51, 199, 101,
    99, 251, 49, 51, 99, 151, 49, 101, 99, 101, 49, 151, 100, 100, 100, 100, 100, 50, 50, 200, 100,
    50, 50, 50, 50, 100, 100, 50, 100, 150, 100, 50, 150, 100, 150, 250, 200, 100, 50, 100, 150, 50,
    50, 150, 150, 50, 100, 100, 200, 201, 199, 51, 49, 101, 249, 201, 249, 51, 49, 51, 199, 51, 49,
    51, 49, 51, 99, 101, 49, 51, 49, 51, 99, 51, 49, 51, 49, 51, 49, 101, 99, 51, 131, 100,
};

struct Capture {
    const char *name;
    const uint16_t *runs;
    size_t count;
    bool ext, brs;
    int bytes;
    // The CRC field and the stuff count as sent on the bus (read off the
    // capture; the decoder must compute the same from the frame's bits).
    uint32_t crc;
    uint32_t stuffCount;
};

#define CAPTURE(a, ext, brs, bytes, crc, stuff) {#a, a, sizeof a / sizeof a[0], ext, brs, bytes, crc, stuff}
const Capture kCaptures[] = {
    CAPTURE(kStdNoBrs8, false, false, 8, 0x0B59A, 2),    CAPTURE(kStdBrs8, false, true, 8, 0x1B77F, 2),
    CAPTURE(kExtNoBrs8, true, false, 8, 0x02D8B, 5),     CAPTURE(kExtBrs8, true, true, 8, 0x12F6E, 5),
    CAPTURE(kStdNoBrs64, false, false, 64, 0x1BAD13, 2), CAPTURE(kStdBrs64, false, true, 64, 0x155D3B, 2),
    CAPTURE(kExtNoBrs64, true, false, 64, 0x1BC76F, 5),  CAPTURE(kExtBrs64, true, true, 64, 0x153747, 5),
};

Line lineOf(const Capture &c)
{
    Line line;
    line.initial = true;
    int64_t at = 0;
    bool level = true;
    for (size_t i = 0; i < c.count; ++i) {
        at += c.runs[i];
        level = !level;
        line.edges.push_back({at, level});
    }
    line.samples = at + 1000;
    return line;
}

} // namespace

TEST(can_fd_real_frames)
{
    const double dt = 1.0 / 100e6;
    // The bus's own sample points, the decoder's defaults (87.5 % / 75 %:
    // not the bus's), and two more wrong guesses: the frames read the same.
    const int points[][2] = {{750, 800}, {875, 750}, {700, 700}, {900, 600}};
    for (const Capture &c : kCaptures) {
        for (const auto &p : points) {
            CanOptions o;
            o.bitrate = 1e6;
            o.dataBitrate = 2e6;
            o.samplePoint = p[0];
            o.dataSamplePoint = p[1];
            Result r;
            decodeCan(lineOf(c), dt, o, r);
            const bool one = r.events.size() == 1 && r.events[0].kind == can::Frame;
            CHECK(one);
            if (!one) {
                std::printf("  %s at %d/%d: %zu events\n", c.name, p[0], p[1], r.events.size());
                continue;
            }
            const Event &e = r.events[0];
            CHECK_EQ(e.flags, 0);
            CHECK_EQ(e.value, 0x42);
            CHECK_EQ(e.bits, c.ext ? 29 : 11);
            CHECK(e.aux & can::AuxFdf);
            CHECK_EQ((e.aux & can::AuxIde) != 0, c.ext);
            CHECK_EQ((e.aux & can::AuxBrs) != 0, c.brs);
            CHECK(!(e.aux & (can::AuxEsi | can::AuxRtr)));
            CHECK_EQ(canDataLength(int(e.aux & can::AuxDlcMask), true), c.bytes);
            CHECK_EQ(e.count, c.bytes);
            int wrong = 0;
            for (uint32_t i = 0; i < e.count; ++i)
                wrong += r.payload(e)[i] != i;
            CHECK_EQ(wrong, 0);
            CHECK_EQ((e.aux & can::AuxCrc21) != 0, c.bytes > 16);
            CHECK_EQ((e.aux & can::AuxCrc17) != 0, c.bytes <= 16);
            CHECK_EQ(e.check, c.crc);
            CHECK_EQ(e.checkCalc, c.crc);
            CHECK(e.aux & can::AuxStuffValid);
            CHECK(!(e.aux & can::AuxStuffParity));
            CHECK_EQ((e.aux >> can::AuxStuffShift) & 7, c.stuffCount);
            CHECK_EQ((e.aux >> can::AuxStuffCalcShift) & 7, c.stuffCount);
            CHECK(r.notes.empty());
        }
    }
}
