// IR remote (NEC and RC-5) on an IR receiver module's output: idle high, low
// during a burst of carrier. See decode_ir.h for the formats and the windows.
//
// The line is walked edge by edge. A fall starts a burst: inside a NEC frame
// its distance from the burst before it is the bit that burst began. A rise
// ends a burst: a long one is a NEC leader, else a bit's burst, the tail, the
// repeat frame's burst, the first burst of an RC-5 frame after an idle line,
// or a stray burst. RC-5 frames are read edge by edge in half bits.
#include "decode_ir.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace dec {

namespace {
// Microseconds.
constexpr double LeaderBurstUs = 9000, LeaderBurstMinUs = 6750, DataSpaceUs = 4500, RepeatSpaceUs = 2250,
                 BurstUs = 560, BurstMinUs = 280, BurstMaxUs = 1120, ZeroUs = 1125, OneUs = 2250,
                 Rc5HalfUs = 889;
constexpr int Bits = 32, Rc5Bits = 14;
constexpr double WantedPoints = 5.0, MinimumPoints = 2.0; // samples in a 560 us burst

bool rateOk(double dt, Result &out)
{
    const double points = BurstUs * 1e-6 / dt;
    // A relative margin: 2.0 samples exactly must not read as 1.9999999.
    if (points >= WantedPoints * (1.0 - 1e-9))
        return true;
    const bool usable = points >= MinimumPoints * (1.0 - 1e-9);
    char t[160];
    std::snprintf(t, sizeof t, "%.1f samples in a 560 us burst: use a faster timebase (9 kS/s or more)%s",
                  points, usable ? "" : "; under 2, nothing decoded");
    out.notes.push_back(t);
    return usable;
}

struct IrDecoder {
    enum class State : uint8_t { Hunt, Idle, Space, Bits, Repeat, Rc5 };
    Result &out;
    // Limits in samples, each rounded to the nearest sample.
    int64_t leaderMin, leaderLow, leaderHigh, spaceDecide, dataLow, dataHigh, repeatLow, repeatHigh, burstLow,
        burstHigh, bitDecide, bitLow, bitHigh, half, half1Low, half1High, half2Low, half2High;

    State state = State::Hunt;
    int open = -1; // index in out.events of the frame being read
    uint8_t necBytes[4] = {};
    uint32_t shift = 0;
    int bits = 0;
    uint16_t leaderFlags = 0;
    int64_t burstStart = 0, leaderStart = 0, leaderEnd = 0, lastBurst = 0, lastRise = 0;
    bool burstKnown = false; // false while low since the record began: that burst's start is not known
    bool high = true;        // the line's level after the last edge
    // Stray bursts waiting to become one fragment.
    bool fragmentOpen = false, fragmentCut = false;
    int64_t fragmentFirst = 0, fragmentLast = 0;
    // RC-5 candidate: S1's start, the last edge, the last bit's middle.
    int64_t rc5First = 0, rc5Last = 0, rc5Mid = 0;
    uint16_t rc5Shift = 0;
    int rc5Phase = 0, rc5Count = 0; // half bits since S1's middle; bits read
    bool rc5FromHunt = false, rc5Ended = false; // rc5Ended: the 14th bit's closing rise was seen (a 1)

    IrDecoder(Result &r, double dt) : out(r)
    {
        const auto at = [&](double us) { return int64_t(std::llround(us * 1e-6 / dt)); };
        leaderMin = at(LeaderBurstMinUs);
        leaderLow = at(LeaderBurstUs * 0.75);
        leaderHigh = at(LeaderBurstUs * 1.25);
        spaceDecide = at((DataSpaceUs + RepeatSpaceUs) / 2);
        dataLow = at(DataSpaceUs * 0.75);
        dataHigh = at(DataSpaceUs * 1.25);
        repeatLow = at(RepeatSpaceUs * 0.75);
        repeatHigh = at(RepeatSpaceUs * 1.25);
        burstLow = at(BurstMinUs);
        burstHigh = at(BurstMaxUs);
        bitDecide = at((ZeroUs + OneUs) / 2);
        bitLow = at(ZeroUs * 0.75);
        bitHigh = at(OneUs * 1.25);
        half = at(Rc5HalfUs);
        half1Low = at(Rc5HalfUs * 0.75);
        half1High = at(Rc5HalfUs * 1.25);
        half2Low = at(Rc5HalfUs * 1.5);
        half2High = at(Rc5HalfUs * 2.5);
    }

    // Within [low, high], one sample of tolerance each side.
    static bool within(int64_t n, int64_t low, int64_t high) { return n + 1 >= low && n <= high + 1; }
    // Half bits in an interval: 1 or 2, 0 for neither.
    int halves(int64_t n) const
    {
        return within(n, half1Low, half1High) ? 1 : within(n, half2Low, half2High) ? 2 : 0;
    }
    Event &openEvent() { return out.events[size_t(open)]; }

    void run(const Line &line)
    {
        high = line.initial;
        burstKnown = high;
        for (const Edge &e : line.edges) {
            high = e.high;
            if (e.high)
                rise(e.at);
            else
                fall(e.at);
        }
        finish(line.samples);
    }

    // A burst starts. In a frame its distance from the burst before it is the
    // bit that burst began.
    void fall(int64_t index)
    {
        burstStart = index;
        burstKnown = true;
        if (state == State::Rc5 && rc5Edge(index, false))
            return;
        if (state == State::Space) { // the leader's space: a data frame or the repeat frame
            const int64_t space = index - leaderEnd;
            Event h;
            h.start = leaderStart;
            h.end = leaderStart;
            h.bits = 0;
            h.flags = leaderFlags;
            if (space >= spaceDecide) {
                if (!within(space, dataLow, dataHigh))
                    h.flags |= TimingError;
                h.kind = ir::NecFrame;
                state = State::Bits;
                bits = 0;
                shift = 0;
                lastBurst = index;
            } else {
                if (!within(space, repeatLow, repeatHigh))
                    h.flags |= TimingError;
                h.kind = ir::NecRepeat;
                state = State::Repeat;
            }
            out.events.push_back(h);
            open = int(out.events.size() - 1);
            leaderFlags = 0;
            return;
        }
        if (state == State::Bits) {
            const int64_t distance = index - lastBurst;
            if (distance > bitHigh + 1) { // no bit: the frame ended at its last burst, short of its 32 bits
                close(lastRise, FramingError);
                state = State::Idle;
                return;
            }
            if (!within(distance, bitLow, bitHigh))
                openEvent().flags |= TimingError;
            if (distance >= bitDecide)
                shift |= 1u << bits;
            ++bits;
            lastBurst = index;
            if (bits % 8 == 0)
                necBytes[bits / 8 - 1] = uint8_t(shift >> (bits - 8));
        }
    }

    // A burst ends: a leader by its length, else a bit's burst, the tail, the
    // repeat's burst, an RC-5 frame's first burst or a stray one.
    void rise(int64_t index)
    {
        const int64_t before = lastRise; // the end of the burst before this one
        lastRise = index;
        if (state == State::Rc5 && rc5Edge(index, true))
            return;
        if (!burstKnown) { // low since the record began
            stray(0, index);
            fragmentCut = true;
            return;
        }
        const int64_t burst = index - burstStart;
        if (burst >= leaderMin) {
            if (open >= 0)
                close(before, FramingError); // a leader inside a frame: it ended short
            fragment(burstStart);
            leaderStart = burstStart;
            leaderEnd = index;
            leaderFlags = within(burst, leaderLow, leaderHigh) ? uint16_t(0) : uint16_t(TimingError);
            state = State::Space;
            return;
        }
        const bool shapely = within(burst, burstLow, burstHigh);
        switch (state) {
        case State::Bits:
            if (!shapely)
                openEvent().flags |= TimingError;
            if (bits == Bits) { // the tail burst
                close(index, 0);
                state = State::Idle;
            }
            return;
        case State::Repeat:
            if (!shapely)
                openEvent().flags |= TimingError;
            close(index, 0);
            state = State::Idle;
            return;
        default: // an RC-5 frame's first burst after an idle line, else a burst outside any frame
            if (burstStart - before > half2High + 1 && halves(burst)) {
                rc5Start(burstStart, index);
                return;
            }
            if (state == State::Hunt)
                fragmentCut = true;
            stray(burstStart, index);
            return;
        }
    }

    // S1's middle is the burst's fall: S1 = 1. Its rise is the first interval.
    void rc5Start(int64_t fallAt, int64_t riseAt)
    {
        rc5FromHunt = state == State::Hunt;
        state = State::Rc5;
        rc5First = std::max<int64_t>(0, fallAt - half);
        rc5Last = rc5Mid = fallAt;
        rc5Shift = 1;
        rc5Count = 1;
        rc5Phase = 0;
        rc5Ended = false;
        rc5Edge(riseAt, true); // one or two half bits: the caller checked halves()
    }

    // An edge of a candidate frame. At an even half bit it is a bit's middle (a
    // fall a 1, a rise a 0); at an odd one a boundary between two equal bits
    // (edges alternate, so its direction is always the right one). False: the
    // candidate is over and the edge is not its.
    bool rc5Edge(int64_t index, bool level)
    {
        const int64_t interval = index - rc5Last;
        const int n = halves(interval);
        if (rc5Count == Rc5Bits) { // whole: it ends at its last bit's end once the line stays idle
            const bool lastOne = rc5Shift & 1u;
            if (lastOne && !rc5Ended && level && n == 1) {
                rc5Ended = true;
                rc5Last = index;
                return true;
            }
            if ((rc5Ended || !lastOne) && interval > half2High + 1) { // no 15th bit
                rc5Emit(lastOne ? rc5Last : rc5Mid + half, 0);
                return false;
            }
            rc5Fail(); // a 15th bit: no RC-5 frame
            return false;
        }
        if (!n) {
            rc5Fail();
            return false;
        }
        rc5Phase += n;
        rc5Last = index;
        if (rc5Phase & 1) // a boundary: the line goes back to where the bit before it began
            return true;
        rc5Shift = uint16_t(rc5Shift << 1 | (level ? 0u : 1u));
        ++rc5Count;
        rc5Mid = index;
        return true;
    }

    void rc5Emit(int64_t last, uint16_t flags)
    {
        fragment(rc5First);
        const unsigned s2 = rc5Shift >> 12 & 1u;
        const uint8_t address = uint8_t(rc5Shift >> 6 & 0x1Fu), command = uint8_t(rc5Shift & 0x3Fu);
        Event e;
        e.kind = ir::Rc5Frame;
        e.start = rc5First;
        e.end = last;
        e.bits = Rc5Bits;
        e.value = rc5Shift;
        e.aux = address;
        e.flags = uint16_t(flags | (s2 ? 0 : Note));
        const uint8_t bytes[2] = {address, command};
        out.setPayload(e, bytes, 2);
        out.events.push_back(e);
        state = State::Idle;
    }

    void rc5Fail() // not an RC-5 frame: its bursts are stray ones
    {
        if (rc5FromHunt)
            fragmentCut = true;
        stray(rc5First + half, rc5Last);
        state = rc5FromHunt ? State::Hunt : State::Idle;
    }

    // The open frame, whole or not.
    void close(int64_t last, uint16_t flags)
    {
        if (open < 0)
            return;
        Event &e = openEvent();
        open = -1;
        if (e.kind == ir::NecFrame) {
            const uint8_t a = uint8_t(shift), na = uint8_t(shift >> 8), c = uint8_t(shift >> 16),
                          nc = uint8_t(shift >> 24);
            e.value = shift;
            e.bits = uint8_t(bits);
            if (bits >= 8)
                e.aux = a;
            if (bits >= 16 && uint8_t(~a) != na)
                flags |= Note; // a 16-bit address
            if (bits == Bits) {
                e.check = nc;
                e.checkCalc = uint8_t(~c);
                if (e.check != e.checkCalc)
                    flags |= CheckError;
            } else {
                flags |= NotChecked;
            }
            out.setPayload(e, necBytes, size_t(bits / 8));
        }
        e.end = last;
        e.flags |= flags;
    }

    // A burst outside any frame.
    void stray(int64_t first, int64_t last)
    {
        if (!fragmentOpen) {
            fragmentOpen = true;
            fragmentFirst = first;
        }
        fragmentLast = last;
    }

    // The stray bursts so far as one fragment, up to `end` at most.
    void fragment(int64_t end)
    {
        if (fragmentOpen) {
            Event e;
            e.kind = ir::Fragment;
            e.start = fragmentFirst;
            e.end = std::min(fragmentLast, end);
            e.bits = 0;
            e.flags = fragmentCut ? uint16_t(Partial) : uint16_t(FramingError);
            out.events.push_back(e);
        }
        fragmentOpen = fragmentCut = false;
    }

    // A unit complete by its last bit may end past the record: hold it to it.
    void clampToRecord(int64_t samples)
    {
        if (!out.events.empty() && out.events.back().end > samples)
            out.events.back().end = samples;
    }

    void finish(int64_t samples)
    {
        if (state == State::Rc5) { // whole and idle after it: complete; else the record cuts it
            const bool lastOne = rc5Shift & 1u, ended = rc5Ended || !lastOne;
            const int64_t end = lastOne ? rc5Last : rc5Mid + half;
            // Idle long enough after the 14th bit: whole. Else a 15th bit may still come.
            if (rc5Count == Rc5Bits && ended && high && samples - rc5Last > half2High + 1)
                rc5Emit(end, 0);
            else if (rc5Count == Rc5Bits)
                rc5Emit(ended && high ? end : samples, Partial);
            else {
                fragmentCut = true;
                stray(rc5First + half, samples);
                state = State::Idle;
            }
            fragment(samples);
            clampToRecord(samples);
            return;
        }
        const bool inBurst = !high;
        const auto leaderOnly = [&](int64_t first, uint16_t flags) { // a leader whose frame is past the record
            fragment(first);
            Event e;
            e.kind = ir::NecFrame;
            e.start = first;
            e.end = samples;
            e.bits = 0;
            e.flags = uint16_t(flags | Partial | NotChecked);
            out.events.push_back(e);
        };
        if (open >= 0) { // idle since a burst that is no bit: the frame ended there, short; else the record cuts it
            const bool ended = state == State::Bits && !inBurst && samples - lastBurst > bitHigh + 1;
            close(ended ? lastRise : samples, ended ? uint16_t(FramingError) : uint16_t(Partial));
        } else if (state == State::Space) {
            leaderOnly(leaderStart, leaderFlags);
        } else if (inBurst && burstKnown && samples - burstStart >= leaderMin) {
            leaderOnly(burstStart, 0);
        } else if (inBurst) { // a burst the record cuts, outside any frame: Partial
            if (burstKnown && state != State::Hunt)
                fragment(burstStart); // the stray bursts between frames before it keep their own flag
            fragmentCut = true;
            stray(burstKnown ? burstStart : 0, samples);
        }
        fragment(samples);
        clampToRecord(samples);
    }
};
} // namespace

void decodeIr(const Line &line, double dt, Result &out)
{
    out.protocol = "IR";
    out.dt = dt;
    out.text = irText;
    if (!(dt > 0.0) || line.samples <= 0)
        return;
    if (!rateOk(dt, out))
        return;
    IrDecoder d(out, dt);
    d.run(line);
}

Text irText(const Result &r, const Event &e)
{
    char data[128], label[24];
    switch (e.kind) {
    case ir::NecRepeat:
        return {"NEC repeat", "repeat", "RPT"};
    case ir::Fragment:
        return {"Fragment", e.flags & Partial ? "bursts cut by the record" : "bursts between frames", ".."};
    case ir::Rc5Frame: {
        const unsigned command = e.value & 0x3Fu, toggle = e.value >> 11 & 1u, s2 = e.value >> 12 & 1u;
        std::snprintf(data, sizeof data, "RC-5 addr %02X cmd %02X  toggle %u  S2 %u%s", unsigned(e.aux), command,
                      toggle, s2, s2 ? "" : " (extended)");
        std::snprintf(label, sizeof label, "%02X:%02X", unsigned(e.aux), command);
        return {"RC-5 frame", data, label};
    }
    default:
        break;
    }
    // NEC frame.
    const std::string bytes = hexBytes(r.payload(e), e.count);
    if (e.bits < 24) {
        std::snprintf(data, sizeof data, "NEC %u of 32 bits", unsigned(e.bits));
        std::string d = data;
        if (e.count)
            d += "  " + bytes;
        if (e.bits >= 8)
            std::snprintf(label, sizeof label, "%02X", unsigned(e.aux));
        else
            std::snprintf(label, sizeof label, "..");
        return {"NEC frame", d, label};
    }
    const unsigned command = e.value >> 16 & 0xFFu;
    std::snprintf(data, sizeof data, "NEC addr %02X cmd %02X  %s  addr %s", unsigned(e.aux), command, bytes.c_str(),
                  e.flags & Note ? "16 bit" : "8 bit + inverse");
    std::string d = data;
    if (e.bits == Bits)
        d += e.flags & CheckError ? "  cmd inverse BAD" : "  cmd + inverse ok";
    std::snprintf(label, sizeof label, "%02X:%02X", unsigned(e.aux), command);
    return {"NEC frame", d, label};
}

} // namespace dec
