// CAN and ISO CAN FD, written from Bosch CAN 2.0 (1991), Bosch CAN FD 1.0
// (2012) and ISO 11898-1:2015.
//
// Frame layout (D = dominant = 0, R = recessive = 1):
//   SOF(D) ID[11] RTR|SRR|RRS IDE ...
//   base:     ... IDE(D) FDF ...
//   extended: ... SRR IDE(R) ID[18] RTR|RRS FDF ...
//   classical: FDF(D) [r0 if extended] DLC[4] data CRC[15]       (dynamic stuffing to the CRC's end)
//   FD:        FDF(R) res(D) BRS ESI DLC[4] data                  (dynamic stuffing to the data's end)
//              then the CRC field with fixed stuff bits: a stuff bit before
//              the stuff count and after every fourth bit of the field
//              (stuff count: dynamic stuff bits mod 8, Gray-coded, plus an
//              even parity bit; CRC-17 up to 16 data bytes, else CRC-21)
//   then CRC delimiter(R) ACK slot(D when acknowledged) ACK delimiter(R) EOF(7 x R).
//
// Bit timing: a receiver hard-synchronises on SOF and resynchronises on
// every recessive-to-dominant edge; the decoder does the same with an
// unlimited jump width (it reads a recorded signal, it does not have to
// tolerate its own oscillator). Each bit is read at its sample point. With
// BRS the data bit rate starts at the BRS bit's sample point and ends at the
// CRC delimiter's sample point.
//
// Where the transmitter switches depends on its own sample points, which the
// options only guess. A dominant ESI bit shows it: the edge that starts ESI
// sets the data bit grid (and the offset found is kept as the first guess for
// the frames after it). A recessive ESI (an error-passive transmitter) leaves
// no edge there, and a grid a quarter of a data bit or more off reads the
// frame as garbage (ESI itself included). So a frame with BRS that does not
// decode clean is decoded again with the switch point moved in steps of a
// quarter of a data bit, over the range that sample points of 50 % to 95 %
// allow, and the first reading that is complete with a good CRC and stuff
// count is taken. A frame the record cuts cannot be checked that way: it is
// read with the last offset found.
//
// Pulses shorter than half the shortest bit (the data bit, whether the bus
// uses it or not) are noise: they are taken out of the line before decoding,
// so a spike neither moves the bit clock nor reads as a bit.
//
// Frame start: a recessive-to-dominant edge after 10 recessive bits or more.
// A frame is followed by 11 (ACK delimiter + EOF + intermission, or an error
// or overload delimiter + intermission), and a node may start in the third
// intermission bit: that makes 10, and inside a frame or its delimiters no
// dominant bit comes after more than 9 (an overload flag in the second
// intermission bit). At the record start the history is unknown: 8 recessive
// bits from the first sample are taken as idle (inside a frame at most 7
// recessive bits follow each other); after fewer, the first frame is kept
// only if it decodes complete with a good CRC.
//
// Errors: a node that detects an error sends its error flag (6 dominant bits)
// from the next bit on; only after a CRC error does the flag wait for the bit
// after the ACK delimiter. So after a missing ACK the transmitter's flag
// starts at the ACK delimiter: that dominant delimiter is the flag, not a
// form error of the frame.
#include "decode_can.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace dec {

int canDataLength(int dlc, bool fd)
{
    static const int fdLength[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64};
    dlc &= 15;
    return fd ? fdLength[dlc] : std::min(dlc, 8);
}

namespace {

// Generator polynomials without their top term: CRC-15 (CAN 2.0),
// CRC-17 and CRC-21 (CAN FD 1.0, ISO 11898-1:2015).
constexpr uint32_t Poly15 = 0x4599, Poly17 = 0x1685B, Poly21 = 0x102899;
// ISO CAN FD starts CRC-17 and CRC-21 from a 1 followed by zeros (the
// original Bosch CAN FD 1.0, "non-ISO", started from zero); CRC-15 from zero.
constexpr uint32_t Init17 = 1u << 16, Init21 = 1u << 20;

uint32_t crcStep(uint32_t crc, bool bit, int width, uint32_t poly)
{
    const bool top = (crc >> (width - 1)) & 1u;
    crc = (crc << 1) & ((1u << width) - 1u);
    return bit != top ? crc ^ poly : crc;
}

struct Timing {
    double lenN = 1.0, spN = 0.875; // nominal bit, samples; sample point fraction
    double lenD = 1.0, spD = 0.75;  // data phase
    bool dataOk = true;             // enough samples per data bit to decode
    bool dataNoted = false;
    // The BRS bit's length as found on the bus less the one the options give,
    // in samples: the last one measured (ESI dominant) or found by search.
    double brsShift = 0.0;
};

// The line without its pulses shorter than minWidth samples (both levels).
// Edges closer than that to each other form one burst (a spike is a burst of
// two, a spike next to a real edge one of three). In a burst the shortest
// pulse goes first, then the next shortest, until none is too short; of
// equal ones the last goes, as bounce follows an edge. What is left is the
// burst's real edge, or nothing.
Line withoutGlitches(const Line &in, double minWidth)
{
    Line out;
    out.initial = in.initial;
    out.samples = in.samples;
    const auto &ed = in.edges;
    out.edges.reserve(ed.size());
    std::vector<Edge> burst;
    for (size_t i = 0; i < ed.size();) {
        size_t j = i + 1;
        while (j < ed.size() && double(ed[j].at - ed[j - 1].at) < minWidth)
            ++j;
        if (j - i == 1) {
            out.edges.push_back(ed[i]);
        } else if (j - i > 16) {
            // Plain noise: only what it changes in the end is kept.
            if ((j - i) % 2 == 1)
                out.edges.push_back(ed[i]);
        } else {
            burst.assign(ed.begin() + long(i), ed.begin() + long(j));
            for (;;) {
                size_t pick = burst.size();
                int64_t width = 0;
                for (size_t k = 0; k + 1 < burst.size(); ++k) {
                    const int64_t w = burst[k + 1].at - burst[k].at;
                    if (double(w) < minWidth && (pick == burst.size() || w <= width)) {
                        pick = k;
                        width = w;
                    }
                }
                if (pick == burst.size())
                    break;
                burst.erase(burst.begin() + long(pick), burst.begin() + long(pick) + 2);
            }
            out.edges.insert(out.edges.end(), burst.begin(), burst.end());
        }
        i = j;
    }
    return out;
}

// The bit clock of one frame, in samples (double: bit times are not whole
// numbers of samples).
struct Clock {
    const Line &line;
    double start;     // start of the next bit
    double len, sp;
    double point = 0; // sample point of the last bit read
    double begin = 0; // start of the last bit read
    int64_t lastIdx;
    bool last = true; // level of the last bit read
    size_t ei;        // first edge after lastIdx
    double tail = -1.0;   // the next bit's length after its sample point, when not (1 - sp) * len
    double readAt = -1.0; // read the next bit no later than this fraction of it
    bool afterSwitch = false; // the bit rate just changed
    bool switchSynced = false; // an edge set the grid of the first bit after the last switch
    double switchJump = 0.0;   // ... and moved its start by this much

    Clock(const Line &l, int64_t fall, double bitLen, double samplePoint)
        : line(l), start(double(fall) - 0.5), len(bitLen), sp(samplePoint), lastIdx(fall - 1),
          ei(l.edgeAtOrAfter(fall))
    {
    }
    // Reads the next bit; false when the record ends first.
    bool sample(bool &b)
    {
        const auto &ed = line.edges;
        // Where the level is read: the sample point, but at least a sample
        // before the bit's end. An edge is known to a sample, so with few
        // samples a bit (or the short rest of a BRS bit) a late sample point
        // would read the next bit.
        const double rest = tail >= 0.0 ? tail : (1.0 - sp) * len;
        tail = -1.0;
        double at = std::max(0.5, sp * len - std::max(0.0, 1.0 - rest));
        if (readAt >= 0.0)
            at = std::min(at, std::max(0.5, readAt * len));
        readAt = -1.0;
        // After a recessive bit, a recessive-to-dominant edge before this
        // bit's sample point starts this bit, or the next one when it is
        // nearer to that one's expected start (the clock ran late). Right
        // after a rate switch the edge starts this bit: the transmitter's
        // switch point (its sample point) may differ from ours.
        if (last && ei < ed.size() && !ed[ei].high && ed[ei].at <= std::llround(start + at)) {
            const double edge = double(ed[ei].at) - 0.5;
            if (afterSwitch) {
                switchSynced = true;
                switchJump = edge - start;
            }
            start = (afterSwitch || edge < start + 0.5 * len) ? edge : edge - len;
        }
        afterSwitch = false;
        point = start + sp * len;
        const int64_t idx = std::max<int64_t>(std::llround(start + at), lastIdx + 1);
        if (idx >= line.samples)
            return false;
        while (ei < ed.size() && ed[ei].at <= idx)
            ++ei;
        b = ei ? ed[ei - 1].high : line.initial;
        lastIdx = idx;
        last = b;
        begin = start;
        start += len;
        return true;
    }
    // A new bit rate from the last sample point on: the rest of that bit is
    // the new rate's phase after its sample point. shift: what to add to that
    // (the transmitter's sample points are not known).
    void switchRate(double bitLen, double samplePoint, double shift = 0.0)
    {
        start = point + (1.0 - samplePoint) * bitLen + shift;
        len = bitLen;
        sp = samplePoint;
        afterSwitch = true;
        switchSynced = false;
    }
    // The dominant run the last bit was read in: its first sample and the
    // sample after its last one (the record's end if it goes on).
    void dominantRun(int64_t &from, int64_t &to) const
    {
        from = ei ? line.edges[ei - 1].at : 0;
        to = ei < line.edges.size() ? line.edges[ei].at : line.samples;
    }
};

// Reads bits through the dynamic destuffer and runs the CRCs.
struct Reader {
    Clock clk;
    int run = 0;        // equal bits in a row, stuff bits included
    bool prev = true;
    bool dynamic = true; // dynamic stuffing in force
    int stuffCount = 0; // dynamic stuff bits seen
    uint32_t c15 = 0, c17 = Init17, c21 = Init21;
    bool cut = false, stuffError = false;

    explicit Reader(Clock c) : clk(c) {}
    bool raw(bool &b)
    {
        if (!clk.sample(b)) {
            cut = true;
            return false;
        }
        return true;
    }
    void feedFd(bool b)
    {
        c17 = crcStep(c17, b, 17, Poly17);
        c21 = crcStep(c21, b, 21, Poly21);
    }
    // After five equal bits the next one is a stuff bit of the other level.
    bool unstuff()
    {
        if (!dynamic || run < 5)
            return true;
        bool s;
        if (!raw(s))
            return false;
        if (s == prev) { // six equal bits
            stuffError = true;
            return false;
        }
        ++stuffCount;
        feedFd(s); // FD CRCs cover the dynamic stuff bits
        prev = s;
        run = 1;
        return true;
    }
    bool bit(bool &b)
    {
        if (!unstuff() || !raw(b))
            return false;
        run = (run > 0 && b == prev) ? run + 1 : 1;
        prev = b;
        c15 = crcStep(c15, b, 15, Poly15);
        feedFd(b);
        return true;
    }
    bool bits(int n, uint32_t &v)
    {
        v = 0;
        for (int i = 0; i < n; ++i) {
            bool b;
            if (!bit(b))
                return false;
            v = (v << 1) | uint32_t(b);
        }
        return true;
    }
};

enum class Outcome { Complete, Error, Cut, NotFrame };

int64_t toSample(double x, int64_t lo, int64_t hi)
{
    return std::clamp<int64_t>(std::llround(x), lo, hi);
}

// Decodes the frame whose SOF falls at sample `fall` and appends its event.
// endPos: where the frame ended (the end of EOF when Complete).
// shift: the BRS bit's length less the one the options give (Timing::brsShift
// or a candidate of the search in decodeBest).
Outcome decodeFrame(const Line &line, int64_t fall, Timing &t, Result &out, double &endPos, double shift)
{
    const int64_t samples = line.samples;
    Reader r(Clock(line, fall, t.lenN, t.spN));
    Event e;
    e.kind = can::Frame;
    e.start = fall;
    e.bits = 0;
    std::vector<uint8_t> data;
    bool checked = false;
    double measured = shift; // the BRS bit's offset as this frame shows it

    auto emit = [&](Outcome o) {
        if (o == Outcome::Complete && !(e.flags & ~Nack))
            t.brsShift = measured; // a clean frame: its offset is the next frame's first guess
        if (o == Outcome::Cut) {
            e.flags |= Partial;
            e.end = samples;
        } else {
            e.end = toSample(endPos, e.start + 1, samples);
        }
        if (!checked)
            e.flags |= NotChecked;
        if (!data.empty())
            out.setPayload(e, data.data(), data.size());
        out.events.push_back(e);
        return o;
    };
    // An error in the bit just read: the frame ends with that bit.
    auto error = [&](uint16_t flag) {
        e.flags |= flag;
        endPos = r.clk.start;
        return emit(Outcome::Error);
    };
    // A read failed: the record ended, or six equal bits.
    auto fail = [&]() {
        if (r.cut)
            return emit(Outcome::Cut);
        return error(StuffError);
    };

    bool b;
    if (!r.bit(b))
        return r.cut ? Outcome::Cut : Outcome::NotFrame;
    if (b) // recessive again by the sample point: a glitch, not SOF
        return Outcome::NotFrame;

    uint32_t base, ext;
    bool rtr, ide, fdf;
    if (!r.bits(11, base) || !r.bit(rtr) || !r.bit(ide))
        return fail();
    if (!ide) {
        e.value = base;
        e.bits = 11;
    } else {
        e.aux |= can::AuxIde;
        if (!r.bits(18, ext))
            return fail();
        e.value = (base << 18) | ext;
        e.bits = 29;
        if (!r.bit(rtr)) // the bit before it was SRR
            return fail();
    }
    if (!r.bit(fdf))
        return fail();
    bool brs = false;
    if (fdf) {
        e.aux |= can::AuxFdf;
        bool res, esi;
        if (!r.bit(res))
            return fail();
        if (res) // reserved bit recessive: a later protocol, not FD as known
            return error(FramingError);
        // BRS ends at the data rate, after the transmitter's sample point,
        // which may be earlier than ours: read it at the bit's middle.
        r.clk.tail = (1.0 - t.spD) * t.lenD;
        r.clk.readAt = 0.5;
        if (!r.bit(brs))
            return fail();
        if (brs) {
            e.aux |= can::AuxBrs;
            if (!t.dataNoted && t.lenD < 5.0) {
                t.dataNoted = true;
                char note[160];
                std::snprintf(note, sizeof note,
                              "FD data phase: %.1f samples per bit: use a faster timebase (5 or more "
                              "needed)%s",
                              t.lenD, t.dataOk ? "" : "; data fields after BRS not decoded");
                out.notes.push_back(note);
            }
            if (!t.dataOk) { // too few samples to read the data phase
                endPos = r.clk.start;
                return emit(Outcome::Error);
            }
            r.clk.switchRate(t.lenD, t.spD, shift);
        }
        if (!r.bit(esi))
            return fail();
        if (esi)
            e.aux |= can::AuxEsi;
        else if (brs && r.clk.switchSynced)
            measured = shift + r.clk.switchJump; // ESI's edge shows where the switch was
        rtr = false; // FD has no remote frames: that bit was RRS
    } else {
        bool r0;
        if (ide && !r.bit(r0))
            return fail();
        if (rtr)
            e.aux |= can::AuxRtr;
    }
    uint32_t dlc;
    if (!r.bits(4, dlc))
        return fail();
    e.aux |= dlc | can::AuxDlcValid;
    const int n = rtr ? 0 : canDataLength(int(dlc), fdf);
    for (int i = 0; i < n; ++i) {
        uint32_t v;
        if (!r.bits(8, v))
            return fail();
        data.push_back(uint8_t(v));
    }

    if (fdf) {
        // CRC field: stuff count (4) and CRC (17 or 21), a fixed stuff bit
        // (the inverse of the bit before it) ahead of every fourth bit. Only
        // the fixed one stands before the stuff count, even after five equal bits.
        r.dynamic = false;
        const int width = n > 16 ? 21 : 17;
        e.aux |= width == 21 ? can::AuxCrc21 : can::AuxCrc17;
        uint32_t count = 0, crc = 0, calc = 0;
        bool prev = r.prev;
        for (int i = 0; i < 4 + width; ++i) {
            if (i % 4 == 0) {
                bool s;
                if (!r.raw(s))
                    return fail();
                if (s == prev) // a fixed stuff bit of the wrong level: a form error
                    return error(FramingError);
                prev = s;
            }
            if (i == 4)
                calc = width == 21 ? r.c21 : r.c17;
            if (!r.raw(b))
                return fail();
            prev = b;
            if (i < 4) {
                count = (count << 1) | uint32_t(b);
                r.feedFd(b); // the CRC covers the stuff count
            } else {
                crc = (crc << 1) | uint32_t(b);
            }
        }
        const uint32_t g = count >> 1; // Gray code
        const uint32_t g2 = (g >> 2) & 1, g1 = (g >> 1) & 1, g0 = g & 1;
        const uint32_t got = (g2 << 2) | ((g2 ^ g1) << 1) | (g2 ^ g1 ^ g0);
        const bool parityOk = (count & 1) == (g2 ^ g1 ^ g0);
        const uint32_t mine = uint32_t(r.stuffCount) & 7;
        e.aux |= (got << can::AuxStuffShift) | (mine << can::AuxStuffCalcShift) | can::AuxStuffValid;
        if (!parityOk)
            e.aux |= can::AuxStuffParity;
        e.check = crc;
        e.checkCalc = calc;
        checked = true;
        if (crc != calc || got != mine || !parityOk)
            e.flags |= CheckError;
    } else {
        const uint32_t calc = r.c15;
        uint32_t crc;
        if (!r.bits(15, crc) || !r.unstuff()) // a stuff bit may follow the CRC's last bit
            return fail();
        r.dynamic = false;
        e.check = crc;
        e.checkCalc = calc;
        checked = true;
        if (crc != calc)
            e.flags |= CheckError;
    }

    bool delim;
    if (brs)
        r.clk.tail = (1.0 - t.spN) * t.lenN; // the CRC delimiter ends at the nominal rate
    if (!r.raw(delim))
        return fail();
    if (brs)
        r.clk.switchRate(t.lenN, t.spN, -measured); // BRS and this bit together are one bit of each rate
    if (!delim)
        return error(FramingError); // CRC delimiter
    bool ack;
    if (!r.raw(ack))
        return fail();
    if (ack)
        e.flags |= Nack;
    if (!r.raw(delim))
        return fail();
    if (!ack && fdf && !delim && !r.raw(delim)) // FD: an ACK two bits long is valid
        return fail();
    if (!delim) {
        // ACK delimiter dominant. After a missing ACK that is the
        // transmitter's error flag, which starts right after the ACK slot:
        // the frame ends there and the flag is an event of its own. A
        // dominant run too short for a flag is a form error.
        int64_t from, to;
        r.clk.dominantRun(from, to);
        if (ack && (to >= samples || double(to - from) >= 5.5 * t.lenN)) {
            endPos = double(from);
            return emit(Outcome::Error);
        }
        return error(FramingError);
    }
    for (int k = 0; k < 7; ++k) {
        if (!r.raw(b))
            return fail();
        if (b)
            continue;
        endPos = r.clk.begin; // the dominant bit belongs to the flag that follows
        if (k == 6) // last EOF bit dominant: the frame stands, an overload flag follows
            return emit(Outcome::Complete);
        // After a CRC error (which no receiver that saw it acknowledges) the
        // receivers' error flag starts here: expected, not a form error of
        // its own.
        if (!(e.flags & (CheckError | Nack)))
            e.flags |= FramingError;
        return emit(Outcome::Error);
    }
    endPos = r.clk.start;
    return emit(Outcome::Complete);
}

bool cleanFrame(Outcome oc, const Result &r)
{
    return oc == Outcome::Complete && r.events.size() == 1 && !(r.events[0].flags & ~Nack);
}

// decodeFrame with the search for the bit rate switch (see the top of this
// file): an FD frame with BRS that does not decode clean is read again with
// the switch point moved, and the first clean reading is taken; with none,
// the first reading stands.
Outcome decodeBest(const Line &line, int64_t fall, Timing &t, Result &out, double &endPos)
{
    const double start = endPos;
    Result got;
    Outcome oc = decodeFrame(line, fall, t, got, endPos, t.brsShift);
    if (!cleanFrame(oc, got) && oc != Outcome::Cut && got.events.size() == 1 && t.dataOk &&
        (got.events[0].aux & can::AuxBrs)) {
        // The nominal sample point from 50 % to 95 %, and half a data bit
        // more each way for the data one, in quarters of a data bit.
        const double step = 0.25 * t.lenD;
        const int lo = int(std::floor((0.50 - t.spN) * t.lenN / step)) - 2;
        const int hi = int(std::ceil((0.95 - t.spN) * t.lenN / step)) + 2;
        std::vector<double> shifts;
        for (int n = std::max(lo, -400); n <= std::min(hi, 400); ++n)
            if (std::fabs(n * step - t.brsShift) > 0.1 * step)
                shifts.push_back(n * step);
        const double tried = t.brsShift;
        std::sort(shifts.begin(), shifts.end(),
                  [&](double a, double b) { return std::fabs(a - tried) < std::fabs(b - tried); });
        for (double s : shifts) {
            Result alt;
            double end = start;
            const Outcome oa = decodeFrame(line, fall, t, alt, end, s);
            if (cleanFrame(oa, alt)) {
                alt.notes = std::move(got.notes);
                got = std::move(alt);
                oc = oa;
                endPos = end;
                break;
            }
        }
    }
    out.notes.insert(out.notes.end(), got.notes.begin(), got.notes.end());
    for (Event e : got.events) {
        if (e.count)
            out.setPayload(e, got.payload(e), e.count);
        out.events.push_back(e);
    }
    return oc;
}

} // namespace

void decodeCan(const Line &raw, double dt, const CanOptions &o, Result &out)
{
    out.protocol = "CAN";
    out.dt = dt;
    out.text = canText;
    if (!(dt > 0.0) || !(o.bitrate > 0.0) || raw.samples <= 0)
        return;
    Timing t;
    t.lenN = 1.0 / (o.bitrate * dt);
    t.spN = std::clamp(o.samplePoint, 500, 950) / 1000.0;
    t.lenD = o.dataBitrate > 0.0 ? 1.0 / (o.dataBitrate * dt) : t.lenN;
    t.spD = std::clamp(o.dataSamplePoint, 500, 950) / 1000.0;
    t.dataOk = t.lenD >= 3.0;
    if (!checkRate(t.lenN, 8.0, 4.0, out))
        return;
    const double L = t.lenN;
    // Noise out first: no real bit is shorter than half the shortest bit.
    const Line line = withoutGlitches(raw, 0.5 * std::min(t.lenN, t.lenD));
    const auto &ed = line.edges;
    const int64_t samples = line.samples;

    // A dominant run [from, to) of 6 bits or more: an error or overload flag.
    auto flag = [&](int64_t from, int64_t to, uint8_t kind) {
        if (double(to - from) < 5.5 * L)
            return;
        Event e;
        e.kind = kind;
        e.start = from;
        e.end = to;
        e.bits = 8;
        e.value = uint32_t(std::lround(double(to - from) / L));
        if (to >= samples)
            e.flags |= Partial;
        out.events.push_back(e);
    };

    enum class Mode { RecordStart, AfterFrame, NeedIdle };
    Mode mode = line.initial ? Mode::RecordStart : Mode::NeedIdle;
    bool startInside = !line.initial && !ed.empty();
    double eofEnd = 0.0;
    size_t k = 0;
    for (;;) {
        while (k < ed.size() && ed[k].high)
            ++k;
        if (k >= ed.size())
            break;
        const int64_t f = ed[k].at;
        const double fall = double(f) - 0.5;
        // The recessive run before it starts at the previous (rising) edge.
        const double rise = k ? double(ed[k - 1].at) - 0.5 : 0.0;
        bool sof;
        switch (mode) {
        case Mode::AfterFrame: sof = fall >= eofEnd + 1.5 * L; break;
        case Mode::RecordStart: sof = k == 0 ? fall >= 8.0 * L : fall - rise >= 9.5 * L; break;
        default: sof = fall - rise >= 9.5 * L; break;
        }
        const bool trial = !sof && mode == Mode::RecordStart && k == 0;
        if (!sof && !trial) {
            if (mode == Mode::RecordStart)
                startInside = true;
            const uint8_t kind = mode == Mode::AfterFrame ? uint8_t(can::Overload) : uint8_t(can::ErrorFrame);
            mode = Mode::NeedIdle;
            flag(f, k + 1 < ed.size() ? ed[k + 1].at : samples, kind);
            ++k;
            continue;
        }
        double endPos = fall;
        Outcome oc;
        if (trial) {
            // At the record start, fewer than 8 recessive bits: the record may
            // start inside a frame's last bits or inside a frame. Take the
            // frame only if it decodes complete with a good CRC.
            Result scratch;
            oc = decodeBest(line, f, t, scratch, endPos);
            out.notes.insert(out.notes.end(), scratch.notes.begin(), scratch.notes.end());
            if (cleanFrame(oc, scratch)) {
                Event e = scratch.events[0];
                if (e.count)
                    out.setPayload(e, scratch.payload(e), e.count);
                out.events.push_back(e);
            } else {
                startInside = true;
                mode = Mode::NeedIdle;
                ++k;
                continue;
            }
        } else {
            oc = decodeBest(line, f, t, out, endPos);
        }
        if (oc == Outcome::Cut)
            break;
        if (oc == Outcome::NotFrame) {
            ++k;
            continue;
        }
        const int64_t resume = std::clamp<int64_t>(int64_t(std::ceil(endPos)), f + 1, samples);
        k = line.edgeAtOrAfter(resume);
        if (oc == Outcome::Complete) {
            mode = Mode::AfterFrame;
            eofEnd = endPos;
            continue;
        }
        mode = Mode::NeedIdle;
        if (resume < samples && !line.levelAt(resume)) {
            // Still dominant where the frame broke off: an error flag under way.
            flag(resume, k < ed.size() ? ed[k].at : samples, can::ErrorFrame);
        }
    }
    if (startInside)
        out.notes.push_back("the record starts inside a frame or too close to one: decoding starts at the first idle bus");
}

Text canText(const Result &r, const Event &e)
{
    char buf[48];
    if (e.kind == can::ErrorFrame || e.kind == can::Overload) {
        std::snprintf(buf, sizeof buf, "%u dominant bits", unsigned(e.value));
        return e.kind == can::ErrorFrame ? Text{"Error frame", buf, "ERR"} : Text{"Overload", buf, "OVL"};
    }
    const uint32_t a = e.aux;
    std::string data = "ID ";
    std::string label;
    if (e.bits == 11 || e.bits == 29) {
        data += hex(e.value, e.bits);
        std::snprintf(buf, sizeof buf, e.bits == 11 ? "%03X" : "%08X", unsigned(e.value));
        label = buf;
    } else {
        data += "?";
        label = "?";
    }
    if (a & can::AuxIde)
        data += " x";
    if (a & can::AuxFdf)
        data += " FD";
    if (a & can::AuxBrs)
        data += " BRS";
    if (a & can::AuxEsi)
        data += " ESI";
    if (a & can::AuxRtr)
        data += " RTR";
    if (a & can::AuxDlcValid) {
        std::snprintf(buf, sizeof buf, " [%d]",
                      canDataLength(int(a & can::AuxDlcMask), (a & can::AuxFdf) != 0));
        data += buf;
    }
    if (e.count)
        data += " " + hexBytes(r.payload(e), e.count);
    return {"Frame", data, label};
}

} // namespace dec
