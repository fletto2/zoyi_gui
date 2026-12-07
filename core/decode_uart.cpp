// UART: an idle-high line; each character is a start bit (low), 5 to 9 data
// bits, an optional parity bit and 1, 1.5 or 2 stop bits (high). The receiver
// starts its bit clock on the start bit's falling edge and reads every bit at
// its middle, so each character resynchronises and only the drift across
// one character matters.
#include "decode_uart.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace dec {

namespace {

struct Ctx {
    const Line &line;
    const UartOptions &o;
    double spb;       // samples per bit
    int n;            // data bits
    int pbits;        // 0 or 1
    double frameBits; // start + data + parity + stop
};

enum class Step { End, Glitch, Cut, Char, Break };

struct Frame {
    Step step = Step::End;
    Event e;
    int64_t next = 0;  // the next start bit begins at or after this sample
    size_t nextEi = 0; // ... and at or after this edge
};

// The first falling edge at or after edge ei and sample from.
size_t nextFall(const Line &line, size_t ei, int64_t from)
{
    const auto &edges = line.edges;
    while (ei < edges.size() && (edges[ei].high || edges[ei].at < from))
        ++ei;
    return ei;
}

// One character whose start bit begins at falling edge ei.
Frame readFrame(const Ctx &c, size_t ei)
{
    const Line &line = c.line;
    const auto &edges = line.edges;
    const int64_t samples = line.samples;
    const double spb = c.spb;
    Frame f;
    const int64_t fall = edges[ei].at;
    // The transition lies between samples fall-1 and fall: take its middle.
    const double s = double(fall) - 0.5;
    auto point = [&](double bit) { return int64_t(std::llround(s + bit * spb)); };
    const int64_t startMid = point(0.5);
    if (startMid >= samples)
        return f; // Step::End
    if (line.levelAt(startMid)) { // gone again by its middle: noise, no character
        f.step = Step::Glitch;
        f.next = fall + 1;
        f.nextEi = ei + 1;
        return f;
    }
    Event &e = f.e;
    e.start = fall;
    e.bits = uint8_t(c.n);
    uint32_t value = 0;
    int ones = 0, got = 0;
    bool cut = false;
    for (int k = 0; k < c.n; ++k) {
        const int64_t at = point(1.5 + k);
        if (at >= samples) {
            cut = true;
            break;
        }
        const bool b = line.levelAt(at);
        ones += b;
        if (c.o.msbFirst)
            value = (value << 1) | uint32_t(b);
        else
            value |= uint32_t(b) << k;
        ++got;
    }
    bool parityBit = false;
    if (!cut && c.pbits) {
        const int64_t at = point(1.5 + c.n);
        if (at >= samples)
            cut = true;
        else
            parityBit = line.levelAt(at);
    }
    const int64_t stopAt = point(1.5 + c.n + c.pbits);
    if (!cut && stopAt >= samples)
        cut = true;
    e.value = value;
    if (cut) { // the record ends inside the character
        e.bits = uint8_t(got);
        e.flags = Partial;
        e.end = samples;
        f.step = Step::Cut;
        return f;
    }
    if (c.pbits) {
        bool ok = true;
        switch (c.o.parity) {
        case Parity::Even: ok = ((ones + parityBit) & 1) == 0; break;
        case Parity::Odd: ok = ((ones + parityBit) & 1) == 1; break;
        case Parity::Mark: ok = parityBit; break;
        case Parity::Space: ok = !parityBit; break;
        case Parity::None: break;
        }
        if (!ok)
            e.flags |= ParityError;
    }
    const bool stopHigh = line.levelAt(stopAt);
    // The first rising edge after the stop bit's middle: where a line held
    // low (a framing error or a break) returns high.
    size_t ri = ei + 1;
    while (ri < edges.size() && (!edges[ri].high || edges[ri].at <= stopAt))
        ++ri;
    const int64_t rise = ri < edges.size() ? edges[ri].at : samples;
    if (!stopHigh && value == 0 && !parityBit && double(rise - fall) >= c.frameBits * spb) {
        // Low for longer than a whole character: a break, not a character.
        e = Event{};
        e.kind = uart::Break;
        e.start = fall;
        e.end = rise;
        e.bits = 0;
        if (rise >= samples)
            e.flags |= Partial;
        f.step = Step::Break;
        f.next = rise;
        f.nextEi = ri;
        return f;
    }
    e.end = std::min<int64_t>(samples, point(c.frameBits));
    f.step = Step::Char;
    f.nextEi = ei + 1;
    if (!stopHigh) {
        e.flags |= FramingError;
        f.next = rise; // wait for the line to go high before the next start bit
    } else {
        f.next = stopAt + 1;
    }
    return f;
}

#ifndef UART_SYNC_MARGIN_START
#define UART_SYNC_MARGIN_START 2
#endif
#ifndef UART_SYNC_MARGIN_AFTER
#define UART_SYNC_MARGIN_AFTER 1
#endif

// The characters read from falling edge ei on (up to `chars`): the edge each
// starts at and whether it reads with an error (framing, parity, or a start
// bit gone by its middle).
struct Chain {
    std::vector<size_t> starts;
    std::vector<uint8_t> err;
};

Chain chainFrom(const Ctx &c, size_t ei, int chars)
{
    Chain ch;
    for (int k = 0; k < chars; ++k) {
        ei = nextFall(c.line, ei, 0);
        if (ei >= c.line.edges.size())
            break;
        const Frame f = readFrame(c, ei);
        if (f.step == Step::End || f.step == Step::Cut)
            break;
        ch.starts.push_back(ei);
        ch.err.push_back(f.step == Step::Glitch || (f.e.flags & (FramingError | ParityError)));
        ei = nextFall(c.line, f.nextEi, f.next);
    }
    return ch;
}

// How many fewer errors `alt` reads than `base` before the two chains meet
// (from the edge where they meet on, both read the same characters). Never
// meeting: over the whole of both.
int gain(const Chain &base, const Chain &alt)
{
    int altErr = 0;
    size_t join = base.starts.size();
    for (size_t k = 0; k < alt.starts.size(); ++k) {
        const auto it = std::lower_bound(base.starts.begin(), base.starts.end(), alt.starts[k]);
        if (it != base.starts.end() && *it == alt.starts[k]) {
            join = size_t(it - base.starts.begin());
            break;
        }
        altErr += alt.err[k];
    }
    int baseErr = 0;
    for (size_t k = 0; k < join; ++k)
        baseErr += base.err[k];
    return baseErr - altErr;
}

} // namespace

void decodeUart(const Line &line, double dt, const UartOptions &o, Result &out)
{
    out.protocol = "UART";
    out.dt = dt;
    out.text = uartText;
    if (!(dt > 0.0) || !(o.baud > 0.0) || line.samples <= 0)
        return;
    const double spb = 1.0 / (o.baud * dt); // samples per bit
    if (!checkRate(spb, 4.0, 2.0, out))
        return;
    const int n = std::clamp(o.dataBits, 5, 9);
    const int pbits = o.parity == Parity::None ? 0 : 1;
    const double stops = o.stopBits < 1.0 ? 1.0 : o.stopBits;
    const Ctx c{line, o, spb, n, pbits, 1.0 + n + pbits + stops};
    const auto &edges = line.edges;
    const double frameSamples = c.frameBits * spb;

    // A falling edge is a known start bit when the line was high before it
    // for longer than any run of data and parity bits (n + parity bits, less
    // half a bit for clock error): inside a character the high run before a
    // falling edge starts after the start bit. Otherwise (the record starts
    // inside traffic, or after a framing error) any falling edge within one
    // character could be the start bit. Read the next characters from each:
    // a wrong alignment in back-to-back traffic keeps reading errors, a right
    // one only the line's own. Move off the first edge only when another
    // reads fewer errors before the two meet: 2 fewer at the record start
    // (nothing says the stream is off yet, and a stream may open with real
    // errors), 1 fewer after a framing error. Margins measured on random
    // streams (gaps of 0 to 3 bits, 3% bad characters, a random cut): 97.5%
    // of the characters read, against 92.4% with no search.
    const double knownRun = (n + pbits - 0.5) * spb;
    constexpr int kScoreChars = 16;
    constexpr int kMaxCandidates = 12;
    bool needSync = true, first = true, ambiguous = false;
    size_t ei = 0;
    int64_t from = 0;
    for (;;) {
        ei = nextFall(line, ei, from);
        if (ei >= edges.size())
            break;
        if (needSync) {
            needSync = false;
            const int64_t fall = edges[ei].at;
            const int64_t highSince = ei > 0 ? edges[ei - 1].at : 0;
            if (double(fall - highSince) < knownRun) {
                const Chain base = chainFrom(c, ei, kScoreChars);
                int baseErr = 0;
                for (uint8_t e : base.err)
                    baseErr += e;
                size_t best = ei, cand = ei;
                const int margin = first ? UART_SYNC_MARGIN_START : UART_SYNC_MARGIN_AFTER;
                int bestGain = margin - 1;
                for (int k = 1; baseErr >= margin && k < kMaxCandidates; ++k) {
                    cand = nextFall(line, cand + 1, 0);
                    if (cand >= edges.size() || double(edges[cand].at - fall) >= frameSamples)
                        break;
                    const int g = gain(base, chainFrom(c, cand, kScoreChars));
                    if (g > bestGain) {
                        bestGain = g;
                        best = cand;
                    }
                }
                if (best != ei) {
                    if (first) {
                        char t[160];
                        std::snprintf(t, sizeof t,
                                      "The record starts inside a character stream: the first %.1f us "
                                      "are skipped to find a start bit",
                                      double(edges[best].at) * dt * 1e6);
                        out.notes.push_back(t);
                    }
                    ambiguous = true;
                    ei = best;
                }
            }
            first = false;
        }
        const Frame f = readFrame(c, ei);
        if (f.step == Step::End)
            break;
        if (f.step == Step::Glitch) {
            from = f.next;
            ei = f.nextEi;
            continue;
        }
        Event e = f.e;
        if (ambiguous && f.step == Step::Char) {
            e.flags |= Ambiguous;
            ambiguous = false;
        }
        out.events.push_back(e);
        if (f.step == Step::Cut)
            break;
        if (e.flags & FramingError)
            needSync = true;
        from = f.next;
        ei = f.nextEi;
    }
}

Text uartText(const Result &, const Event &e)
{
    if (e.kind == uart::Break)
        return {"Break", "", "BRK"};
    std::string data = hex(e.value, e.bits);
    const std::string a = e.bits <= 8 ? asciiOf(e.value) : std::string();
    if (!a.empty())
        data += " " + a;
    char label[16];
    std::snprintf(label, sizeof label, "%0*X", (e.bits + 3) / 4, unsigned(e.value));
    return {"Data", data, label};
}

} // namespace dec
