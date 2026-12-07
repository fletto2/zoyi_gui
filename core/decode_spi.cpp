// SPI on two channels: the clock and one data line (MOSI or MISO); there is
// no channel left for chip select, so a word boundary is a pause in the clock
// longer than SpiOptions::gap. CPOL is the clock's idle level, CPHA picks the
// edge the data is read on: CPHA 0 the first edge of each bit (rising when
// CPOL is 0), CPHA 1 the second. So data is read on the rising edge in modes
// 0 and 3 and on the falling edge in modes 1 and 2.
#include "decode_spi.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace dec {

void decodeSpi(const Line &clk, const Line &data, double dt, const SpiOptions &o, Result &out)
{
    out.protocol = "SPI";
    out.dt = dt;
    out.text = spiText;
    const int64_t samples = std::min(clk.samples, data.samples);
    if (samples <= 0 || !(dt > 0.0))
        return;
    const int mode = o.mode & 3;
    const bool cpol = mode >> 1, cpha = mode & 1;
    const bool readOnRise = cpol == cpha;
    const int bits = std::clamp(o.bits, 4, 32);
    const int64_t gap = std::max<int64_t>(1, int64_t(std::llround(o.gap / dt)));

    if (!clk.edges.empty() && clk.initial != cpol) {
        char t[112];
        std::snprintf(t, sizeof t, "the clock idles %s but mode %d expects %s: check the SPI mode",
                      clk.initial ? "high" : "low", mode, cpol ? "high" : "low");
        out.notes.push_back(t);
    }

    int got = 0;
    uint32_t value = 0;
    int64_t wordStart = -1, lastEdge = -1;
    uint16_t flags = 0;
    int finished = -1; // a complete word whose end is the next clock edge, if close

    auto emit = [&](int64_t end, uint16_t extra) {
        Event e;
        e.kind = spi::Word;
        e.start = wordStart;
        e.end = end;
        e.value = value;
        e.bits = uint8_t(got);
        e.flags = uint16_t(flags | extra);
        out.events.push_back(e);
        got = 0;
        value = 0;
        flags = 0;
        wordStart = -1;
    };

    for (const Edge &c : clk.edges) {
        if (c.at >= samples)
            break;
        if (lastEdge >= 0 && c.at - lastEdge > gap) { // a pause: frame sync
            if (got > 0)
                emit(lastEdge + 1, Partial);
            finished = -1;
        }
        if (finished >= 0) { // the edge right after a word's last read ends it
            out.events[size_t(finished)].end = c.at;
            finished = -1;
        }
        if (wordStart < 0) {
            wordStart = c.at;
            // The record began with the clock already running: this word may
            // have started before sample 0.
            if (lastEdge < 0 && c.at <= gap)
                flags |= Ambiguous;
        }
        lastEdge = c.at;
        if (c.high != readOnRise)
            continue;
        const bool b = data.levelAt(c.at);
        if (std::binary_search(data.edges.begin(), data.edges.end(), Edge{c.at, false},
                               [](const Edge &x, const Edge &y) { return x.at < y.at; }))
            flags |= Ambiguous; // data changed on the very sample it was read
        if (o.msbFirst)
            value = (value << 1) | uint32_t(b);
        else
            value |= uint32_t(b) << got;
        ++got;
        if (got == bits) {
            emit(c.at + 1, 0);
            finished = int(out.events.size() - 1);
        }
    }
    if (got > 0)
        emit(samples, Partial);
}

Text spiText(const Result &, const Event &e)
{
    char label[16];
    std::snprintf(label, sizeof label, "%0*X", (e.bits + 3) / 4, unsigned(e.value));
    return {"Word", hex(e.value, e.bits), label};
}

} // namespace dec
