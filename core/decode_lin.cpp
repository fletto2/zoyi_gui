// LIN, written from the LIN 2.2A specification (ISO 17987 has the same frame).
//
// A frame is a header sent by the master and a response sent by one node:
//   break field  dominant (low) for at least 13 bit times, then the break
//                delimiter, recessive (high) for at least 1 bit. A slave
//                detects a break from 11 bit times on: this decoder does too,
//                so a master a little fast against the configured rate is
//                still found, and a 0x00 byte (9 low bits) never is.
//   sync byte    0x55, as an 8N1 character (start bit, LSB first, one stop
//                bit). Its five falling edges (start bit, data bits 1, 3, 5,
//                7) span exactly 8 bits: the bit time measured from them sets
//                the rate for the rest of the frame. Falling edges only: LIN
//                rises slowly (a pull-up against the bus capacitance) and
//                falls fast (the transceiver's driver), so rising edges are
//                late by a part of a bit that depends on the bus load.
//   protected ID 6-bit ID and two parity bits:
//                P0 (bit 6) = ID0 ^ ID1 ^ ID2 ^ ID4
//                P1 (bit 7) = !(ID1 ^ ID3 ^ ID4 ^ ID5)
//   response     1 to 8 data bytes and a checksum: the 8-bit sum with each
//                carry added back in, inverted. Classic sums the data bytes,
//                enhanced the PID and the data bytes. IDs 60 and 61 (the
//                diagnostic frames) always use classic.
//
// Frame time budget (spec 2.3.2): nominal header 34 bit times, nominal
// response 10 x (N + 1) for N data bytes; the frame may take up to 1.4 times
// the nominal total (inter-byte spaces and the response space share the 40%).
// So nothing of a compliant frame comes later than
//   1.4 x (34 + 10 x (8 + 1)) = 173.6 bit times
// after its break starts. With an unknown data length a byte starting after
// that slot is not part of the frame; a known length allows twice its own
// budget, and a frame over its budget is flagged TimingError.
//
// The decoder works in two passes: find every break first, then decode each
// header and response up to the next break, so a break always ends a frame.
#include "decode_lin.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace dec {

namespace {

// One 8N1 character read at mid-bit points from its start bit's falling edge.
struct Char {
    bool ok = false;      // false: the start bit was gone by its middle (a glitch)
    bool cut = false;     // a sample point fell at or after the limit
    bool stopHigh = true;
    int got = 0;          // data bits read
    uint32_t value = 0;
    int64_t start = 0;
    int64_t end = 0;      // sample after the stop bit (nominal)
    int64_t next = 0;     // search for the next start bit from here
};

Char readChar(const Line &line, int64_t fall, double bit, int64_t limit)
{
    Char c;
    c.start = fall;
    // The transition lies between samples fall-1 and fall: take its middle.
    const double s = double(fall) - 0.5;
    auto point = [&](double b) { return int64_t(std::llround(s + b * bit)); };
    const int64_t startMid = point(0.5);
    if (startMid >= limit) {
        c.ok = true;
        c.cut = true;
        c.end = limit;
        c.next = limit;
        return c;
    }
    if (line.levelAt(startMid)) {
        c.next = fall + 1;
        return c;
    }
    c.ok = true;
    for (int k = 0; k < 8; ++k) {
        const int64_t at = point(1.5 + k);
        if (at >= limit) {
            c.cut = true;
            c.end = limit;
            c.next = limit;
            return c;
        }
        c.value |= uint32_t(line.levelAt(at)) << k;
        ++c.got;
    }
    const int64_t stopAt = point(9.5);
    if (stopAt >= limit) {
        c.cut = true;
        c.end = limit;
        c.next = limit;
        return c;
    }
    c.stopHigh = line.levelAt(stopAt);
    c.end = std::min(limit, point(10.0));
    if (c.stopHigh) {
        c.next = stopAt + 1;
    } else {
        // Wait for the line to go high again before the next start bit.
        const size_t ri = line.edgeAtOrAfter(stopAt + 1);
        c.next = ri < line.edges.size() ? std::min(limit, line.edges[ri].at) : limit;
    }
    return c;
}

// The next valid character whose start bit falls in [from, limit).
bool nextChar(const Line &line, int64_t from, int64_t limit, double bit, Char &c)
{
    size_t i = line.edgeAtOrAfter(from);
    for (; i < line.edges.size() && line.edges[i].at < limit; ++i) {
        if (line.edges[i].high)
            continue;
        c = readChar(line, line.edges[i].at, bit, limit);
        if (c.ok)
            return true;
    }
    return false;
}

uint8_t pidOf(uint8_t id)
{
    auto b = [&](int k) { return (id >> k) & 1; };
    const int p0 = b(0) ^ b(1) ^ b(2) ^ b(4);
    const int p1 = !(b(1) ^ b(3) ^ b(4) ^ b(5));
    return uint8_t((id & 0x3F) | (p0 << 6) | (p1 << 7));
}

// Sum with carry folded back, inverted. pid < 0: classic (data only).
uint8_t checksumOf(int pid, const uint8_t *p, size_t n)
{
    unsigned sum = pid >= 0 ? unsigned(pid) : 0u;
    for (size_t i = 0; i < n; ++i) {
        sum += p[i];
        if (sum > 0xFF)
            sum -= 0xFF;
    }
    return uint8_t(~sum & 0xFF);
}

uint32_t tenths(double samples, double bit) { return uint32_t(std::llround(samples / bit * 10.0)); }

} // namespace

void decodeLin(const Line &line, double dt, const LinOptions &o, Result &out)
{
    out.protocol = "LIN";
    out.dt = dt;
    out.text = linText;
    const double baud = std::clamp(o.baud, 50.0, 1e6);
    if (!(dt > 0.0) || !(o.baud > 0.0) || line.samples <= 0)
        return;
    const double nb = 1.0 / (baud * dt); // samples per nominal bit
    // 8 samples a bit wanted: an edge is known to a sample, so with fewer the
    // start bit's edge, the rate measured from the sync byte and the slave's
    // own clock (1.5 % off the master's is allowed) together can move a
    // byte's last sample points into the next bit.
    if (!checkRate(nb, 8.0, 2.0, out))
        return;
    const auto &edges = line.edges;
    const int64_t samples = line.samples;
    const double breakMin = 11.0 * nb;

    // Pass 1: every low run of 11 bits or more.
    struct Brk {
        int64_t start, end;
        bool cutStart;
    };
    std::vector<Brk> breaks;
    if (!line.initial) {
        const int64_t r = edges.empty() ? samples : edges[0].at;
        if (double(r) >= breakMin)
            breaks.push_back({0, r, true});
    }
    for (size_t i = 0; i < edges.size(); ++i) {
        if (edges[i].high)
            continue;
        const int64_t r = i + 1 < edges.size() ? edges[i + 1].at : samples;
        if (double(r - edges[i].at) >= breakMin)
            breaks.push_back({edges[i].at, r, false});
    }
    {
        // Anything before the first break: byte alignment unknown.
        const int64_t first = breaks.empty() ? samples : breaks[0].start;
        const bool lowFirst = !line.initial && (breaks.empty() || !breaks[0].cutStart);
        if (lowFirst || (!edges.empty() && edges[0].at < first))
            out.notes.push_back(breaks.empty() ? "no break found: nothing decoded (LIN frames start with a break)"
                                               : "data before the first break is not decoded");
    }

    bool rateNoted = false;
    for (size_t k = 0; k < breaks.size(); ++k) {
        const Brk &b = breaks[k];
        const int64_t segEnd = k + 1 < breaks.size() ? breaks[k + 1].start : samples;
        Event brk;
        brk.kind = lin::Break;
        brk.start = b.start;
        brk.end = b.end;
        brk.bits = 0;
        if (b.cutStart)
            brk.flags |= Partial;
        if (b.end >= samples) { // the record ends inside the break
            brk.flags |= Partial;
            brk.value = tenths(double(b.end - b.start), nb);
            out.events.push_back(brk);
            break;
        }

        // Sync: measure the bit time from the five falling edges.
        const size_t si = line.edgeAtOrAfter(b.end + 1); // edges[si-1] is b.end's rise
        if (si >= edges.size() || edges[si].at >= segEnd) {
            // No sync before the record's end or the next break.
            brk.value = tenths(double(b.end - b.start), nb);
            brk.aux = tenths(double(segEnd - b.end), nb);
            if (!b.cutStart && double(b.end - b.start) < 13.0 * nb - 1.0)
                brk.flags |= TimingError;
            out.events.push_back(brk);
            continue;
        }
        const int64_t f0 = edges[si].at;
        double bit = nb;
        bool syncOk = false;
        Char sc;
        if (si + 8 < edges.size() && edges[si + 8].at < segEnd) {
            const double m = double(edges[si + 8].at - f0) / 8.0;
            if (m >= 0.5 * nb && m <= 2.0 * nb) {
                sc = readChar(line, f0, m, segEnd);
                if (sc.ok && !sc.cut && sc.stopHigh && sc.value == 0x55) {
                    bit = m;
                    syncOk = true;
                }
            }
        }
        if (!syncOk && !nextChar(line, f0, segEnd, nb, sc)) {
            // Only glitches before the next break or the record's end.
            brk.value = tenths(double(b.end - b.start), nb);
            brk.aux = tenths(double(f0 - b.end), nb);
            if (!b.cutStart && double(b.end - b.start) < 13.0 * nb - 1.0)
                brk.flags |= TimingError;
            out.events.push_back(brk);
            continue;
        }

        // The break, judged at the measured rate. Allowance: one sample for
        // the break's own two edges and, when the bit time was measured,
        // what the one sample over the sync's 8 bits comes to over 13 (a
        // break of exactly 13 bits must not be flagged for where the
        // samples fell).
        brk.value = tenths(double(b.end - b.start), bit);
        brk.aux = tenths(double(f0 - b.end), bit);
        if (!b.cutStart && double(b.end - b.start) < 13.0 * bit - (syncOk ? 1.0 + 13.0 / 8.0 : 1.0))
            brk.flags |= TimingError;
        if (double(f0 - b.end) < bit - 1.0)
            brk.flags |= TimingError;
        out.events.push_back(brk);

        Event sync;
        sync.kind = lin::Sync;
        sync.start = sc.start;
        sync.end = sc.end;
        sync.value = sc.value;
        sync.aux = uint32_t(std::llround(1.0 / (bit * dt)));
        if (sc.cut) {
            // Cut by the record's end: only Partial; by a break: malformed.
            sync.flags = uint16_t(Partial | (segEnd < samples ? FramingError : 0));
            sync.bits = uint8_t(sc.got);
            out.events.push_back(sync);
            continue;
        }
        const double ratio = nb / bit; // measured rate / configured rate
        if (syncOk && std::fabs(ratio - 1.0) > 0.14) {
            sync.flags |= Note;
            if (!rateNoted) {
                char t[128];
                std::snprintf(t, sizeof t, "sync measured %.0f bit/s, configured %.0f: set the bit rate",
                              1.0 / (bit * dt), baud);
                out.notes.push_back(t);
                rateNoted = true;
            }
        }
        if (!syncOk)
            sync.flags |= FramingError;
        out.events.push_back(sync);

        // Protected ID.
        Char pc;
        if (!nextChar(line, sc.next, segEnd, bit, pc))
            continue; // header ends after the sync (record end or a new break)
        Event fr;
        fr.kind = lin::Frame;
        fr.start = pc.start;
        fr.bits = 6;
        if (pc.cut) {
            fr.value = pc.value & 0x3F;
            fr.aux = pc.value;
            fr.end = pc.end;
            fr.flags = uint16_t(Partial | NotChecked | (segEnd < samples ? FramingError : 0));
            out.events.push_back(fr);
            continue;
        }
        const uint8_t pid = uint8_t(pc.value);
        const uint8_t id = pid & 0x3F;
        fr.value = id;
        fr.aux = pid;
        fr.end = pc.end;
        if (pidOf(id) != pid)
            fr.flags |= ParityError;
        if (!pc.stopHigh)
            fr.flags |= FramingError;

        // Response.
        const int len = std::min<int>(o.dataLength[id], 8);
        const int nMax = len ? len : 8;
        auto budget = [&](int n) { return 1.4 * (34.0 + 10.0 * (n + 1)) * bit; };
        const double frameStart = b.cutStart ? double(f0) - 14.0 * bit : double(b.start);
        const double limit = frameStart + (len ? 2.0 * budget(len) : budget(nMax));
        const int maxBytes = len ? len + 1 : 9;
        uint8_t bytes[9];
        int n = 0;
        bool recordCut = false; // the record ends while the frame may go on
        bool breakCut = false;  // a byte cut by the next break
        int64_t pos = pc.next;
        while (n < maxBytes) {
            Char c;
            if (!nextChar(line, pos, segEnd, bit, c)) {
                if (segEnd >= samples && double(samples) < limit)
                    recordCut = true;
                pos = segEnd;
                break;
            }
            if (double(c.start) + 9.0 * bit > limit) {
                pos = c.start; // outside the frame slot: a stray byte
                break;
            }
            if (c.cut) {
                if (segEnd >= samples)
                    recordCut = true;
                else
                    breakCut = true;
                fr.end = c.end;
                pos = segEnd;
                break;
            }
            if (!c.stopHigh)
                fr.flags |= FramingError;
            bytes[n++] = uint8_t(c.value);
            fr.end = c.end;
            pos = c.next;
        }

        if (breakCut)
            fr.flags |= FramingError | Partial;
        if (n == 0) {
            if (recordCut || breakCut)
                fr.flags |= Partial | NotChecked;
            else
                fr.flags |= NoResponse;
        } else if (len && n < len + 1) { // fewer bytes than the ID's length
            fr.flags |= Partial | NotChecked;
            if (!recordCut)
                fr.flags |= FramingError;
            out.setPayload(fr, bytes, size_t(n));
        } else {
            const size_t nd = size_t(n - 1);
            const uint8_t chk = bytes[n - 1];
            const uint8_t classic = checksumOf(-1, bytes, nd);
            const uint8_t enhanced = checksumOf(pid, bytes, nd);
            uint8_t calc;
            if (id == 60 || id == 61 || o.checksum == LinChecksum::Classic)
                calc = classic;
            else if (o.checksum == LinChecksum::Enhanced)
                calc = enhanced;
            else
                calc = chk == enhanced ? enhanced : chk == classic ? classic : enhanced;
            if (recordCut && chk != calc) {
                // Unknown length cut by the record: the last byte read is
                // probably not the checksum, so all of them are payload.
                fr.flags |= Partial | NotChecked;
                out.setPayload(fr, bytes, size_t(n));
            } else {
                fr.check = chk;
                fr.checkCalc = calc;
                out.setPayload(fr, bytes, nd);
                if (nd == 0)
                    fr.flags |= FramingError | NotChecked; // a checksum and no data
                else if (chk != calc)
                    fr.flags |= CheckError;
            }
            if (!(fr.flags & Partial) && double(fr.end) - frameStart > budget(int(nd)) + 1.0)
                fr.flags |= TimingError;
        }
        out.events.push_back(fr);

        // Bytes after the frame, before the next break.
        Char c;
        while (pos < segEnd && nextChar(line, pos, segEnd, bit, c)) {
            Event by;
            by.kind = lin::Byte;
            by.start = c.start;
            by.end = c.end;
            by.value = c.value;
            by.flags = Note;
            if (c.cut) {
                by.bits = uint8_t(c.got);
                by.flags |= Partial | (segEnd < samples ? FramingError : 0);
            } else if (!c.stopHigh) {
                by.flags |= FramingError;
            }
            out.events.push_back(by);
            pos = c.cut ? segEnd : c.next;
        }
    }
}

Text linText(const Result &r, const Event &e)
{
    char buf[96];
    switch (e.kind) {
    case lin::Break:
        std::snprintf(buf, sizeof buf, "%.1f bits, delimiter %.1f bits", e.value / 10.0, e.aux / 10.0);
        return {"Break", buf, "BRK"};
    case lin::Sync:
        std::snprintf(buf, sizeof buf, "%s, %u bit/s", hex(e.value, 8).c_str(), unsigned(e.aux));
        return {"Sync", buf, "SYNC"};
    case lin::Byte: {
        std::string d = hex(e.value, 8);
        const std::string a = asciiOf(e.value);
        if (!a.empty())
            d += " " + a;
        std::snprintf(buf, sizeof buf, "%02X", unsigned(e.value));
        return {"Byte", d, buf};
    }
    default: break;
    }
    // Frame
    std::string d = "ID " + hex(e.value, 6);
    if (e.flags & ParityError)
        d += " (PID " + hex(e.aux, 8) + ")";
    std::snprintf(buf, sizeof buf, "ID %02X", unsigned(e.value));
    const std::string label = buf;
    if (e.flags & NoResponse)
        return {"Frame", d + " no response", label};
    const uint8_t *p = r.payload(e);
    std::snprintf(buf, sizeof buf, " [%u]", unsigned(e.count));
    d += buf;
    if (e.count)
        d += " " + hexBytes(p, e.count);
    if (!(e.flags & NotChecked)) {
        d += " chk " + hex(e.check, 8);
        if (e.flags & CheckError)
            d += " expected " + hex(e.checkCalc, 8);
        // Name the model from the sum that checkCalc holds.
        const bool enhanced = checksumOf(int(e.aux & 0xFF), p, e.count) == e.checkCalc;
        d += enhanced ? " enhanced" : " classic";
    }
    return {"Frame", d, label};
}

} // namespace dec
