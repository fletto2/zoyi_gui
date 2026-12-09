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
// Breaks are found first, from the line itself: every low run of a slot (11
// bits) or longer, whatever the slots around it read as. The slots between
// one break and the next are then read by the UART decoder (8N2 at the DMX
// rate), which is given that stretch alone, after an idle lead-in: a break
// says where the first start bit is. (A slot reader that also had to find the
// breaks lost one whenever it read a character across a break's start, as it
// does when the record starts inside the last slots before a break.)
//
// The UART decoder reads the first stop bit only. The second one is read here:
// a slot whose second stop bit is low is a framing error. That low still
// counts as the next slot's start bit (as in a receiver's UART), so the slot
// after it may read wrong too.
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
    const auto &edges = line.edges;

    if (!checkRate(bit, 4.0, 2.0, out))
        return;

    // Pass 1: every low run of a whole slot or longer is a break.
    struct Brk {
        int64_t start, end;
        bool cutStart; // the record starts inside it
    };
    std::vector<Brk> breaks;
    const double slotLen = 11.0 * bit;
    if (!line.initial) {
        const int64_t r = edges.empty() ? samples : edges[0].at;
        if (double(r) >= slotLen)
            breaks.push_back({0, r, true});
    }
    for (size_t i = 0; i < edges.size(); ++i) {
        if (edges[i].high)
            continue;
        const int64_t r = i + 1 < edges.size() ? edges[i + 1].at : samples;
        if (double(r - edges[i].at) >= slotLen)
            breaks.push_back({edges[i].at, r, false});
    }
    if (breaks.empty()) {
        if (!edges.empty())
            out.notes.push_back("no break found: nothing decoded (DMX packets start with a break)");
        return;
    }
    {
        // Slots before the first break: a start bit (a falling edge) before
        // it, or a record that starts low inside a slot.
        const size_t firstFall = edges.empty() || !edges[0].high ? 0 : 1;
        const bool fallBefore = firstFall < edges.size() && edges[firstFall].at < breaks[0].start;
        if (fallBefore || (!line.initial && !breaks[0].cutStart))
            out.notes.push_back("slots before the first break are not decoded (slot numbers unknown)");
    }

    UartOptions u;
    u.baud = o.baud;
    u.dataBits = 8;
    u.stopBits = 2.0;
    // The idle line the slot reader sees before each stretch: longer than a
    // slot, so the first falling edge after a break is a start bit to it.
    const int64_t lead = int64_t(std::ceil(slotLen + bit)) + 1;
    const double breakMin = 88e-6 / dt - 1.0;
    const double mabMin = 8e-6 / dt - 1.0;
    const double mabMax = 1.0 / dt;
    std::vector<uint8_t> data;

    // Pass 2: each break, its mark and the slots up to the next break.
    for (size_t k = 0; k < breaks.size(); ++k) {
        const Brk &b = breaks[k];
        const int64_t segEnd = k + 1 < breaks.size() ? breaks[k + 1].start : samples;
        const bool byBreak = segEnd < samples; // the next break ends this packet
        Event brk;
        brk.kind = dmx::Break;
        brk.start = b.start;
        brk.end = b.end;
        brk.bits = 0;
        if (b.cutStart || b.end >= samples)
            brk.flags = Partial;
        brk.value = micros(b.end - b.start, dt);
        if (o.checkTiming && !(brk.flags & Partial) && double(b.end - b.start) < breakMin)
            brk.flags |= TimingError;
        out.events.push_back(brk);
        if (b.end >= samples)
            break; // the record ends inside the break

        // The stretch [b.end, segEnd) as a line of its own, after the lead-in.
        Line seg;
        seg.initial = true;
        seg.samples = lead + (segEnd - b.end);
        for (size_t i = line.edgeAtOrAfter(b.end + 1); i < edges.size() && edges[i].at < segEnd; ++i)
            seg.edges.push_back({edges[i].at - b.end + lead, edges[i].high});
        Result ur;
        decodeUart(seg, dt, u, ur);
        // ur.notes are not carried over: the rate note is made above.

        Event m;
        m.kind = dmx::Mab;
        m.start = b.end;
        m.bits = 0;
        if (ur.events.empty()) {
            // No start code: the next break follows the mark, or the record
            // ends in the mark after break.
            m.end = segEnd;
            if (!byBreak)
                m.flags = Partial;
            m.value = micros(m.end - m.start, dt);
            out.events.push_back(m);
            continue;
        }

        size_t packet = 0; // index of this packet's event
        uint32_t slot = 0;
        data.clear();
        for (size_t j = 0; j < ur.events.size(); ++j) {
            const Event &c = ur.events[j];
            Event s;
            s.start = std::clamp<int64_t>(c.start - lead + b.end, b.end, segEnd);
            s.end = std::clamp<int64_t>(c.end - lead + b.end, s.start, segEnd);
            s.bits = c.bits;
            s.value = c.value;
            // Ambiguous: the slot reader re-aligned on this character after a
            // framing error, so the slot numbers from here may be off.
            s.flags = c.flags & (FramingError | Partial | Ambiguous);
            const bool complete = c.kind != uart::Break && !(c.flags & Partial);
            if (c.kind == uart::Break) {
                // Low for a slot as the slot reader counts it, yet not a
                // break as counted above (the two differ by a sample).
                s.bits = 8;
                s.value = 0;
                s.flags = FramingError;
            } else if (!complete && byBreak) {
                // Cut by the next break, not by the record: a malformed slot.
                s.flags = uint16_t((s.flags & ~Partial) | FramingError);
            } else if (complete) {
                // The second stop bit, at its middle.
                const int64_t at = int64_t(std::llround(double(s.start) - 0.5 + 10.5 * bit));
                if (at < segEnd && !line.levelAt(at))
                    s.flags |= FramingError;
            }
            if (j == 0) {
                m.end = s.start;
                m.value = micros(m.end - m.start, dt);
                const double len = double(m.end - m.start);
                if (o.checkTiming && (len < mabMin || len >= mabMax))
                    m.flags |= TimingError;
                out.events.push_back(m);
                s.kind = dmx::Packet;
                s.flags &= uint16_t(~Ambiguous);
                packet = out.events.size();
                out.events.push_back(s);
                continue;
            }
            ++slot;
            s.kind = dmx::Slot;
            s.aux = slot;
            if (slot > 512)
                s.flags |= FramingError;
            out.events.push_back(s);
            Event &p = out.events[packet];
            p.end = s.end;
            p.flags |= s.flags;
            if (complete)
                data.push_back(uint8_t(s.value));
        }
        Event &p = out.events[packet];
        p.aux = uint32_t(data.size()); // complete slots only, as in the payload
        if (!byBreak && slot < 512 && !(p.flags & Partial) && double(samples - p.end) <= 88e-6 / dt)
            p.flags |= Partial;
        out.setPayload(p, data.data(), data.size());
    }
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
