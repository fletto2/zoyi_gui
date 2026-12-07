// DMX512, written from ANSI E1.11 (DMX512-A).
//
// 250 kbit/s (4 us a bit), slots of 11 bits: a start bit, 8 data bits LSB
// first and 2 stop bits. A packet is
//   break             the line low (space) for at least 88 us at a receiver
//                     (a transmitter sends at least 92 us)
//   mark after break  high for at least 8 us at a receiver (a transmitter
//                     sends at least 12 us), under 1 s
//   start code slot   0x00 for dimmer data; others are alternate start codes
//                     (0xCC RDM, 0x17 text, 0xCF system information, ...)
//   data slots        up to 512, numbered from 1
// The limits checked are the receiver ones, so whatever a compliant receiver
// accepts is not flagged. Each limit has one sample of allowance: the edges
// are only known to a sample.
//
// The slots are read by the UART decoder (8N2 at the DMX rate); this file
// groups its characters and breaks into packets.
//
// A packet at the record's end with fewer than 512 slots is complete when
// the line stayed high for longer than the 88 us break minimum after its last
// slot (a transmitter that pauses that long between slots is legal, as
// inter-slot time may reach 1 s, but rare); otherwise it is Partial.
#include "decode_dmx.h"
#include "decode_uart.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace dec {

namespace {
uint32_t micros(int64_t samples, double dt) { return uint32_t(std::llround(double(samples) * dt * 1e6)); }
} // namespace

void decodeDmx(const Line &line, double dt, const DmxOptions &o, Result &out)
{
    out.protocol = "DMX512";
    out.dt = dt;
    out.text = dmxText;
    if (!(dt > 0.0) || !(o.baud > 0.0) || line.samples <= 0)
        return;
    const double bit = 1.0 / (o.baud * dt); // samples per bit
    const int64_t samples = line.samples;

    if (!checkRate(bit, 4.0, 2.0, out))
        return;

    UartOptions u;
    u.baud = o.baud;
    u.dataBits = 8;
    u.stopBits = 2.0;
    Result ur;
    decodeUart(line, dt, u, ur);
    // ur.notes are not carried over: the rate note is made above, and its
    // notes about where it found the first start bit concern data before the
    // first break, which is not decoded here (see the note at the end).

    // A record that starts inside a break: the UART decoder only looks for
    // falling edges, so the initial low run is checked here.
    std::vector<Event> in;
    in.reserve(ur.events.size() + 1);
    if (!line.initial) {
        const int64_t r = line.edges.empty() ? samples : line.edges[0].at;
        if (double(r) >= 11.0 * bit) {
            Event b;
            b.kind = uart::Break;
            b.start = 0;
            b.end = r;
            b.bits = 0;
            b.flags = Partial;
            in.push_back(b);
        }
    }
    in.insert(in.end(), ur.events.begin(), ur.events.end());

    const double breakMin = 88e-6 / dt - 1.0;
    const double mabMin = 8e-6 / dt - 1.0;
    const double mabMax = 1.0 / dt;
    bool haveBreak = false;
    bool afterBreak = false; // the next character is the start code
    int64_t breakEnd = 0;
    long packet = -1;        // index of the open Packet event
    uint32_t slot = 0;
    std::vector<uint8_t> data;
    bool skipped = false;

    auto closePacket = [&](bool byBreak) {
        if (packet < 0)
            return;
        Event &p = out.events[size_t(packet)];
        p.aux = uint32_t(data.size()); // complete slots only, as in the payload
        if (!byBreak && slot < 512 && !(p.flags & Partial) && double(samples - p.end) <= 88e-6 / dt)
            p.flags |= Partial;
        out.setPayload(p, data.data(), data.size());
        packet = -1;
        data.clear();
        slot = 0;
    };

    for (const Event &c : in) {
        if (c.kind == uart::Break) {
            closePacket(true);
            if (afterBreak) {
                // A break straight after a break's mark: an empty MAB/packet.
                Event m;
                m.kind = dmx::Mab;
                m.start = breakEnd;
                m.end = c.start;
                m.bits = 0;
                m.value = micros(m.end - m.start, dt);
                out.events.push_back(m);
            }
            Event b;
            b.kind = dmx::Break;
            b.start = c.start;
            b.end = c.end;
            b.bits = 0;
            b.flags = c.flags & Partial;
            b.value = micros(c.end - c.start, dt);
            if (o.checkTiming && !(b.flags & Partial) && double(c.end - c.start) < breakMin)
                b.flags |= TimingError;
            out.events.push_back(b);
            haveBreak = true;
            afterBreak = c.end < samples;
            breakEnd = c.end;
            continue;
        }
        if (!haveBreak) {
            skipped = true;
            continue;
        }
        if (afterBreak) {
            afterBreak = false;
            Event m;
            m.kind = dmx::Mab;
            m.start = breakEnd;
            m.end = c.start;
            m.bits = 0;
            m.value = micros(m.end - m.start, dt);
            const double len = double(m.end - m.start);
            if (o.checkTiming && (len < mabMin || len >= mabMax))
                m.flags |= TimingError;
            out.events.push_back(m);
            Event p;
            p.kind = dmx::Packet;
            p.start = c.start;
            p.end = c.end;
            p.bits = c.bits;
            p.value = c.value;
            p.flags = c.flags & (FramingError | Partial);
            out.events.push_back(p);
            packet = long(out.events.size() - 1);
            continue;
        }
        if (packet < 0)
            continue;
        ++slot;
        Event s;
        s.kind = dmx::Slot;
        s.start = c.start;
        s.end = c.end;
        s.bits = c.bits;
        s.value = c.value;
        s.aux = slot;
        // Ambiguous: the UART decoder re-aligned on this character after a
        // framing error, so the slot numbers from here may be off.
        s.flags = c.flags & (FramingError | Partial | Ambiguous);
        if (slot > 512)
            s.flags |= FramingError;
        out.events.push_back(s);
        Event &p = out.events[size_t(packet)];
        p.end = c.end;
        p.flags |= s.flags;
        if (!(c.flags & Partial))
            data.push_back(uint8_t(c.value));
    }
    closePacket(false);
    if (afterBreak) { // the record ends in the mark after break
        Event m;
        m.kind = dmx::Mab;
        m.start = breakEnd;
        m.end = samples;
        m.bits = 0;
        m.flags = Partial;
        m.value = micros(m.end - m.start, dt);
        out.events.push_back(m);
    }
    if (skipped || (!haveBreak && !line.edges.empty()))
        out.notes.push_back(haveBreak ? "slots before the first break are not decoded (slot numbers unknown)"
                                      : "no break found: nothing decoded (DMX packets start with a break)");
}

Text dmxText(const Result &r, const Event &e)
{
    char buf[64];
    switch (e.kind) {
    case dmx::Break:
    case dmx::Mab:
        std::snprintf(buf, sizeof buf, "%.1f us", double(e.end - e.start) * r.dt * 1e6);
        return e.kind == dmx::Break ? Text{"Break", buf, "BRK"} : Text{"MAB", buf, "MAB"};
    case dmx::Packet: {
        std::snprintf(buf, sizeof buf, "SC %s %u slots", hex(e.value, 8).c_str(), unsigned(e.aux));
        std::string d = buf;
        if (e.value == 0xCC) // alternate start codes get their name
            d += " (RDM)";
        else if (e.value == 0x17)
            d += " (text)";
        else if (e.value == 0xCF)
            d += " (system info)";
        std::snprintf(buf, sizeof buf, "SC %02X", unsigned(e.value));
        return {"Packet", d, buf};
    }
    default: {
        std::snprintf(buf, sizeof buf, "Slot %u = %s (%u)", unsigned(e.aux), hex(e.value, 8).c_str(),
                      unsigned(e.value));
        const std::string d = buf;
        std::snprintf(buf, sizeof buf, "%u:%02X", unsigned(e.aux), unsigned(e.value));
        return {"Slot", d, buf};
    }
    }
}

} // namespace dec
