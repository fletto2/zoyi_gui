// I2C (NXP UM10204): SDA may change only while SCL is low; SDA falling while
// SCL is high is a START (a repeated START inside a transfer), SDA rising while
// SCL is high a STOP. A byte is eight bits read on SCL's rising edges, MSB
// first, then the receiver's acknowledge bit (low = ACK). The first byte after
// a START is the 7-bit address and the R/W bit (1 = read).
//
// Both lines are merged in sample order. When SDA and SCL change on the same
// sample their true order is unknown, and the likely one is taken:
// - SCL falling: SCL first. The transmitter puts its next bit out right
//   after the fall (tHD;DAT may be 0), which at a few samples a bit lands on
//   the same sample; SDA first would read every such bit as a START or STOP.
//   A real START has SCL fall tHD;STA later (0.6 us or more below 1 MHz): on
//   the same sample only when a whole SCL half period is under two samples,
//   which the short-high note reports.
// - SCL rising: SDA first, as data set up late. The bit read is a guess and
//   its byte is flagged Ambiguous.
#include "decode_i2c.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>

namespace dec {

void decodeI2c(const Line &scl, const Line &sda, double dt, Result &out)
{
    out.protocol = "I2C";
    out.dt = dt;
    out.text = i2cText;
    const int64_t samples = std::min(scl.samples, sda.samples);
    if (samples <= 0)
        return;

    bool sclHigh = scl.initial, sdaHigh = sda.initial;
    bool active = false;      // inside a transfer (after START, before STOP)
    bool expectAddress = false;
    bool reading = false;     // the transfer's address had its R/W bit set
    int bit = 0;              // bits of the current byte read so far (0..9)
    uint32_t value = 0;
    int64_t byteStart = 0;
    uint16_t byteFlags = 0;
    int pending = -1;         // event index whose end is the next SCL fall
    bool bitsBeforeStart = false;
    int64_t shortHigh = 0;    // SCL high periods under 2 samples
    int64_t lastSclRise = -1;

    auto cutByte = [&](int64_t at) {
        // START and STOP happen while SCL is high, and the rise of that high
        // period was read as a bit: it was the condition's setup, not data.
        if (bit > 0) {
            --bit;
            value >>= 1;
        }
        if (bit > 0) { // START or STOP inside a byte: what was read so far
            Event e;
            e.kind = expectAddress ? uint8_t(i2c::Address) : uint8_t(i2c::Data);
            e.start = byteStart;
            e.end = at;
            e.bits = uint8_t(bit > 8 ? 8 : bit);
            e.value = value;
            e.flags = uint16_t(byteFlags | FramingError | Partial);
            out.events.push_back(e);
        }
        bit = 0;
        value = 0;
        byteFlags = 0;
    };
    auto closePending = [&](int64_t at) {
        if (pending >= 0) {
            out.events[size_t(pending)].end = at;
            pending = -1;
        }
    };

    size_t ci = 0, di = 0;
    const auto &ce = scl.edges, &de = sda.edges;
    while (ci < ce.size() || di < de.size()) {
        const int64_t ca = ci < ce.size() ? ce[ci].at : INT64_MAX;
        const int64_t da = di < de.size() ? de[di].at : INT64_MAX;
        const bool same = ca == da;
        if (da < ca || (same && ce[ci].high)) { // SDA first; on a tie only before an SCL rise
            const Edge &d = de[di++];
            if (d.at >= samples)
                break;
            sdaHigh = d.high;
            if (sclHigh) {
                if (!d.high) { // START / repeated START
                    closePending(d.at);
                    cutByte(d.at);
                    Event e;
                    e.kind = active ? uint8_t(i2c::Restart) : uint8_t(i2c::Start);
                    e.start = d.at;
                    e.end = d.at + 1;
                    e.bits = 0;
                    out.events.push_back(e);
                    active = true;
                    expectAddress = true;
                } else if (active) { // STOP
                    closePending(d.at);
                    cutByte(d.at);
                    Event e;
                    e.kind = i2c::Stop;
                    e.start = d.at;
                    e.end = d.at + 1;
                    e.bits = 0;
                    out.events.push_back(e);
                    active = false;
                    expectAddress = false;
                }
            }
            continue;
        }
        const Edge &c = ce[ci++];
        if (c.at >= samples)
            break;
        sclHigh = c.high;
        if (!c.high) { // SCL fall: ends the acknowledged byte's last clock
            if (lastSclRise >= 0 && c.at - lastSclRise < 2)
                ++shortHigh;
            closePending(c.at);
            continue;
        }
        lastSclRise = c.at;
        if (!active) {
            bitsBeforeStart = true;
            continue;
        }
        if (bit == 0) {
            byteStart = c.at;
            value = 0;
        }
        if (di > 0 && de[di - 1].at == c.at) // SDA changed on this very sample
            byteFlags |= Ambiguous;
        if (bit < 8) {
            value = (value << 1) | uint32_t(sdaHigh);
            ++bit;
            continue;
        }
        // Ninth clock: the acknowledge bit.
        Event e;
        e.start = byteStart;
        e.end = samples; // until the next SCL fall
        e.flags = byteFlags;
        if (expectAddress) {
            e.kind = i2c::Address;
            e.value = value >> 1;
            e.aux = value & 1;
            e.bits = 7;
            expectAddress = false;
            reading = e.aux;
            if (sdaHigh)
                e.flags |= Nack;
        } else {
            e.kind = i2c::Data;
            e.value = value;
            e.bits = 8;
            // In a read the master acknowledges, and its NACK ends the read: no error.
            if (sdaHigh)
                e.flags |= reading ? EndNack : Nack;
        }
        out.events.push_back(e);
        pending = int(out.events.size() - 1);
        bit = 0;
        value = 0;
        byteFlags = 0;
    }
    if (bit > 0) { // the record ends inside a byte
        Event e;
        e.kind = expectAddress ? uint8_t(i2c::Address) : uint8_t(i2c::Data);
        e.start = byteStart;
        e.end = samples;
        e.bits = uint8_t(bit > 8 ? 8 : bit);
        e.value = value;
        e.flags = uint16_t(byteFlags | Partial);
        out.events.push_back(e);
    }
    if (bitsBeforeStart)
        out.notes.push_back("clocks before the first START are not decoded");
    if (shortHigh > 0) {
        char t[96];
        std::snprintf(t, sizeof t, "SCL high for under 2 samples %lld times: use a faster timebase",
                      (long long)shortHigh);
        out.notes.push_back(t);
    }
}

Text i2cText(const Result &, const Event &e)
{
    char label[16];
    switch (e.kind) {
    case i2c::Start: return {"START", "", "S"};
    case i2c::Restart: return {"Sr", "", "Sr"};
    case i2c::Stop: return {"STOP", "", "P"};
    default: break;
    }
    if (e.flags & Partial) {
        // Cut by a START, a STOP or the record's end: the bits read so far,
        // with no acknowledge bit and, in an address, no R/W bit to name.
        char bits[24];
        std::snprintf(bits, sizeof bits, " (%d bit%s)", int(e.bits), e.bits == 1 ? "" : "s");
        std::snprintf(label, sizeof label, "%0*X", (e.bits + 3) / 4, unsigned(e.value));
        return {e.kind == i2c::Address ? "Address" : "Data", hex(e.value, e.bits) + bits, label};
    }
    switch (e.kind) {
    case i2c::Address:
        std::snprintf(label, sizeof label, "%c %02X", e.aux ? 'R' : 'W', unsigned(e.value));
        return {"Address", std::string(e.aux ? "read " : "write ") + hex(e.value, 7) +
                               (e.flags & Nack ? " NACK" : " ACK"), label};
    default:
        std::snprintf(label, sizeof label, "%02X", unsigned(e.value));
        return {"Data", hex(e.value, e.bits) + (e.flags & (Nack | EndNack) ? " NACK" : " ACK"), label};
    }
}

} // namespace dec
