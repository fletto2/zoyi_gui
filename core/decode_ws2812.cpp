// WS2812 / WS2812B: every bit is a high pulse then a low one, 1.25 us in all;
// the high time tells a 0 (0.4 us) from a 1 (0.8 us). A LED takes the first 24
// bits after a reset (50 us of low) and passes the rest on, so the n-th group
// of 24 bits after a reset is LED n. See decode_ws2812.h for the limits.
//
// The whole line is walked edge by edge: a rise ends the bit before it (its
// rise-to-rise time is then known) and begins a new one; a fall ends the high
// time, which gives the bit's value.
#include "decode_ws2812.h"

#include <cmath>
#include <cstdio>

namespace dec {

namespace {
constexpr double T0H = 0.4e-6, T1H = 0.8e-6, HighTolerance = 150e-9, Decide = 0.6e-6, BitTime = 1.25e-6,
                 BitTolerance = 600e-9, Reset = 50e-6;
constexpr int BitsPerLed = 24;
constexpr double WantedPoints = 5.0, MinimumPoints = 2.0; // samples in the nominal T0H

// One part's times, in seconds.
struct Limits {
    double highMin, zeroMax, oneMin, highMax; // high time: a 0 is highMin..zeroMax, a 1 oneMin..highMax
    double decide;                            // a 1 from this high time on
    double bitMin, bitMax;                    // rise to rise
    double reset;
    double zero;                              // the nominal T0H: what the sample rate is judged by
};
constexpr Limits Ws2812b = {T0H - HighTolerance, T0H + HighTolerance, T1H - HighTolerance, T1H + HighTolerance,
                            Decide,              BitTime - BitTolerance, BitTime + BitTolerance, Reset,
                            T0H};
// WS2812B-V5/W: T0H 220..380 ns, T1H 580 ns..1 us, T0L and T1L 580 ns..1 us, RES > 280 us.
constexpr Limits Ws2812bV5 = {220e-9, 380e-9, 580e-9, 1000e-9, 480e-9, 800e-9, 2000e-9, 280e-6, 300e-9};
// A limit computed as seconds / dt can land a hair off a whole number of
// samples; a length that close to a limit is taken as on it.
constexpr double Eps = 1e-6;

bool rateOk(double dt, const Limits &l, Result &out)
{
    const double points = l.zero / dt;
    if (points >= WantedPoints * (1.0 - 1e-9))
        return true;
    const bool usable = points >= MinimumPoints * (1.0 - 1e-9);
    char t[160];
    std::snprintf(t, sizeof t,
                  "%.1f samples in a %.1f us high time: use a faster timebase (%.1f MS/s or more)%s", points,
                  l.zero * 1e6, WantedPoints / l.zero * 1e-6, usable ? "" : "; under 2, nothing decoded");
    out.notes.push_back(t);
    return usable;
}
} // namespace

void decodeWs2812(const Line &line, double dt, Result &out) { decodeWs2812(line, dt, Ws2812Options{}, out); }

void decodeWs2812(const Line &line, double dt, const Ws2812Options &o, Result &out)
{
    out.protocol = "WS2812";
    out.dt = dt;
    out.text = ws2812Text;
    if (!(dt > 0.0) || line.samples <= 0)
        return;
    const Limits &l = o.timing == ws2812::Timing::Ws2812bV5 ? Ws2812bV5 : Ws2812b;
    if (!rateOk(dt, l, out))
        return;
    const int64_t samples = line.samples;

    // Limits in samples. One sample of tolerance on every limit but the 0.6 us
    // decision: an edge is only known to a sample.
    const double resetMin = l.reset / dt - 1.0;
    const double bitShort = l.bitMin / dt - 1.0, bitLong = l.bitMax / dt + 1.0;
    const double highShort = l.highMin / dt - 1.0, highLong = l.highMax / dt + 1.0;
    const double gapLow = l.zeroMax / dt, gapHigh = l.oneMin / dt; // the WS2812B's: 0.55, 0.65 us
    const double one = l.decide / dt;

    bool cycle = false;              // a reset has been seen: LEDs are counted
    bool lowKnown = !line.initial;   // `fall` is where the line went low (or the record began low)
    bool risen = false;              // `rise` is valid
    bool fragment = line.initial;    // high at sample 0: inside a bit already
    int64_t fragmentFirst = 0;
    int64_t rise = 0, fall = 0, first = 0;
    uint32_t shift = 0, led = 0;
    int bits = 0;
    uint16_t flags = 0;

    auto emit = [&](int64_t end, uint16_t extra) {
        Event e;
        e.kind = ws2812::Led;
        e.start = first;
        e.end = end;
        e.bits = uint8_t(bits);
        e.value = shift;
        e.aux = ++led;
        e.flags = uint16_t(flags | extra);
        const uint32_t aligned = shift << (BitsPerLed - bits); // the first bit received in bit 23
        const uint8_t grb[3] = {uint8_t(aligned >> 16), uint8_t(aligned >> 8), uint8_t(aligned)};
        out.setPayload(e, grb, size_t(bits / 8));
        out.events.push_back(e);
        bits = 0;
        flags = 0;
        shift = 0;
    };
    auto flushFragment = [&](int64_t end) {
        if (fragment && fragmentFirst < end) {
            Event e;
            e.kind = ws2812::Fragment;
            e.start = fragmentFirst;
            e.end = end;
            e.bits = 0;
            e.aux = uint32_t(std::lround(l.reset * 1e6));
            e.flags = Partial;
            out.events.push_back(e);
        }
        fragment = false;
    };

    for (const Edge &edge : line.edges) {
        const int64_t at = edge.at;
        if (edge.high) {
            const bool reset = lowKnown && double(at - fall) >= resetMin - Eps;
            if (reset) { // a new refresh cycle: what is left of the one before ends at its last fall
                if (cycle && bits)
                    emit(fall, bits < BitsPerLed ? uint16_t(FramingError) : uint16_t(0));
                flushFragment(fall);
                cycle = true;
                led = 0;
                bits = 0;
                flags = 0;
                shift = 0;
            } else if (!cycle) {
                if (!fragment) {
                    fragment = true;
                    fragmentFirst = at;
                }
            } else if (risen) { // the bit before this one ends here: its whole time is known
                const double bit = double(at - rise);
                if (bit < bitShort - Eps || bit > bitLong + Eps)
                    flags |= TimingError;
                if (bits == BitsPerLed)
                    emit(at, 0);
            }
            rise = at;
            risen = true;
            continue;
        }
        fall = at;
        lowKnown = true;
        if (!cycle || !risen)
            continue;
        const double high = double(at - rise);
        if (high < highShort - Eps || high > highLong + Eps)
            flags |= TimingError;
        if (high > gapLow + Eps && high < gapHigh - Eps)
            flags |= Ambiguous;
        if (!bits)
            first = rise;
        shift = shift << 1 | (high >= one - Eps ? 1u : 0u);
        ++bits;
    }

    const bool endHigh = line.edges.empty() ? line.initial : line.edges.back().high;
    const bool endReset = !endHigh && lowKnown && double(samples - fall) >= resetMin - Eps;
    if (!cycle) {
        flushFragment(samples);
    } else if (endHigh) { // the record ends inside a bit: that bit is not known
        if (bits == BitsPerLed)
            emit(rise, 0);
        if (!bits)
            first = rise;
        emit(samples, Partial);
    } else if (bits) {
        // A whole LED with no reset after it in the record: more may follow
        // (Note). One not whole: a reset cuts it short (FramingError), the
        // record's end leaves it unknown (Partial).
        if (bits == BitsPerLed)
            emit(fall, endReset ? uint16_t(0) : uint16_t(Note));
        else
            emit(endReset ? fall : samples, endReset ? uint16_t(FramingError) : uint16_t(Partial));
    }
}

Text ws2812Text(const Result &r, const Event &e)
{
    char data[96], label[16];
    if (e.kind == ws2812::Fragment) {
        std::snprintf(data, sizeof data, "before the first reset (%u us low)", unsigned(e.aux));
        return {"Fragment", data, ".."};
    }
    std::snprintf(label, sizeof label, "%u", unsigned(e.aux));
    const uint8_t *p = r.payload(e);
    if (e.bits == BitsPerLed && e.count == 3) {
        std::snprintf(data, sizeof data, "LED %u  G %02X R %02X B %02X  RGB #%02X%02X%02X", unsigned(e.aux),
                      unsigned(p[0]), unsigned(p[1]), unsigned(p[2]), unsigned(p[1]), unsigned(p[0]),
                      unsigned(p[2]));
        return {"LED", data, label};
    }
    std::snprintf(data, sizeof data, "LED %u  %u of 24 bits", unsigned(e.aux), unsigned(e.bits));
    std::string d = data;
    if (e.count)
        d += "  " + hexBytes(p, e.count);
    return {"LED", d, label};
}

} // namespace dec
