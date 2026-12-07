#include "decode.h"

#include <algorithm>
#include <cstdio>

namespace dec {

bool Line::levelAt(int64_t i) const
{
    // The last edge at or before i decides; none means the initial level.
    auto it = std::upper_bound(edges.begin(), edges.end(), i,
                               [](int64_t v, const Edge &e) { return v < e.at; });
    return it == edges.begin() ? initial : std::prev(it)->high;
}

size_t Line::edgeAtOrAfter(int64_t i) const
{
    auto it = std::lower_bound(edges.begin(), edges.end(), i,
                               [](const Edge &e, int64_t v) { return e.at < v; });
    return size_t(it - edges.begin());
}

Line digitize(const float *volts, size_t count, float threshold, float hysteresis, bool invert)
{
    Line line;
    line.samples = int64_t(count);
    if (count == 0)
        return line;
    const float half = hysteresis > 0.0f ? hysteresis * 0.5f : 0.0f;
    const float hi = threshold + half, lo = threshold - half;
    bool level = volts[0] >= threshold;
    line.initial = level != invert;
    for (size_t i = 1; i < count; ++i) {
        const float v = volts[i];
        bool next = level;
        if (half > 0.0f) {
            if (v >= hi)
                next = true;
            else if (v <= lo)
                next = false;
        } else {
            next = v >= threshold;
        }
        if (next != level) {
            level = next;
            line.edges.push_back({int64_t(i), level != invert});
        }
    }
    return line;
}

std::vector<float> difference(const float *a, const float *b, size_t count)
{
    std::vector<float> d(count);
    for (size_t i = 0; i < count; ++i)
        d[i] = a[i] - b[i];
    return d;
}

void Result::setPayload(Event &e, const uint8_t *p, size_t n)
{
    e.data = uint32_t(bytes.size());
    e.count = uint32_t(n);
    bytes.insert(bytes.end(), p, p + n);
}

Text Result::textOf(const Event &e) const
{
    if (text)
        return text(*this, e);
    return {"Event", hex(e.value, e.bits), hex(e.value, e.bits)};
}

std::string flagText(uint16_t flags)
{
    std::string s;
    auto add = [&](uint16_t f, const char *t) {
        if (flags & f) {
            if (!s.empty())
                s += ' ';
            s += t;
        }
    };
    add(ParityError, "parity");
    add(FramingError, "framing");
    add(Nack, "NACK");
    add(Partial, "partial");
    add(Ambiguous, "ambiguous");
    add(Glitch, "glitch");
    add(CheckError, "check"); // a CRC, a checksum or an inverse byte (NEC)
    add(StuffError, "stuff");
    add(TimingError, "timing");
    add(NoResponse, "no-response");
    add(Note, "note");
    add(NotChecked, "not-checked");
    return s;
}

std::string hex(uint32_t value, int bits)
{
    char buf[16];
    const int digits = std::max(1, (bits + 3) / 4);
    std::snprintf(buf, sizeof buf, "0x%0*X", digits, unsigned(value));
    return buf;
}

std::string hexBytes(const uint8_t *p, size_t n, size_t max)
{
    std::string s;
    char buf[4];
    for (size_t i = 0; i < n && i < max; ++i) {
        std::snprintf(buf, sizeof buf, i ? " %02X" : "%02X", unsigned(p[i]));
        s += buf;
    }
    if (n > max)
        s += " ...";
    return s;
}

std::string asciiOf(uint32_t value)
{
    if (value >= 0x20 && value < 0x7F)
        return std::string("'") + char(value) + "'";
    return std::string();
}

bool checkRate(double samplesPerBit, double wanted, double minimum, Result &out)
{
    if (samplesPerBit >= wanted)
        return true;
    char t[128];
    std::snprintf(t, sizeof t, "%.1f samples per bit: use a faster timebase (%.0f or more needed)",
                  samplesPerBit, wanted);
    out.notes.push_back(t);
    return samplesPerBit >= minimum;
}

} // namespace dec
