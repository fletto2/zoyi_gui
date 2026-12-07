// 1-Wire: every low pulse is a reset, a presence pulse or a slot, told apart
// by its length and by where it falls after the last reset (see the header).
// The line's edges are walked once; a transaction is built until the next
// reset or the record's end closes it.
#include "decode_onewire.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace dec {

namespace onewire {

uint8_t crc8(uint8_t crc, uint8_t byte)
{
    for (unsigned i = 0; i < 8; ++i) {
        const bool mix = (crc ^ byte) & 1u;
        crc >>= 1;
        byte >>= 1;
        if (mix)
            crc ^= 0x8C; // X8 + X5 + X4 + 1, reflected
    }
    return crc;
}

const char *romCommandName(unsigned command)
{
    switch (command) { // the ROM commands of the DS18B20 datasheet
    case ReadRom: return "Read ROM";
    case MatchRom: return "Match ROM";
    case SkipRom: return "Skip ROM";
    case SearchRom: return "Search ROM";
    case AlarmSearch: return "Alarm Search";
    default: return "";
    }
}

} // namespace onewire

namespace {

// One sample of tolerance on every limit: an edge is known to a sample.
// (Not on the 15 us decision: see OneWire::slot.)
// 15 us / dt can land a hair off a whole number of samples: a length that
// close to it is taken as on it.
constexpr double Eps = 1e-6;
bool atLeast(int64_t n, int64_t limit) { return n + 1 >= limit; }
bool atMost(int64_t n, int64_t limit) { return n <= limit + 1; }

struct OneWire {
    Result &out;
    int64_t resetMin = 0, resetHighMin = 0, answer = 0, presenceHighMax = 0, presenceLowMin = 0,
            presenceLowMax = 0, slotMin = 0, slotLowMax = 0;
    double oneMax = 0.0; // 15 us in samples, not rounded: the 1 / 0 decision

    enum class State { Hunt, Presence, Slots } state = State::Hunt;
    bool open = false; // a transaction is being built in `cur`
    Event cur;
    std::vector<uint8_t> bytes;
    int64_t resetEnd = 0, lastSlot = 0, lastEnd = 0;
    unsigned shift = 0, bits = 0, romBytes = 0;
    uint8_t crc = 0;
    bool presence = false, commandSeen = false, romCode = false, slotSeen = false;
    bool fragment = false;
    int64_t fragmentFirst = 0;

    explicit OneWire(Result &r) : out(r) {}

    void pushFragment(int64_t end)
    {
        if (fragment && fragmentFirst < end) {
            Event e;
            e.kind = onewire::Fragment;
            e.start = fragmentFirst;
            e.end = end;
            e.bits = 0;
            e.flags = Partial;
            out.events.push_back(e);
        }
        fragment = false;
    }

    // The open transaction ends at its last slot (never past `limit`).
    // judgePresence: the time an answer may start in is over, so a reset
    // without one is NoResponse.
    void close(int64_t limit, uint16_t flags, bool judgePresence)
    {
        if (!open)
            return;
        open = false;
        if (judgePresence && !presence)
            cur.flags |= NoResponse;
        if (bits)
            cur.aux |= uint32_t(bits) << 2 | uint32_t(shift & 0x7Fu) << 5;
        if (romCode && romBytes < 8)
            cur.flags |= NotChecked;
        cur.flags |= flags;
        cur.end = std::min(lastEnd, limit);
        if (!bytes.empty())
            out.setPayload(cur, bytes.data(), bytes.size());
        out.events.push_back(cur);
    }

    void reset(int64_t first, int64_t end, bool fromStart)
    {
        close(first, 0, true);
        pushFragment(first);
        cur = Event();
        cur.kind = onewire::Transaction;
        cur.start = first;
        cur.bits = 0;
        cur.aux = uint32_t(std::min<int64_t>(end - first, onewire::ResetMask)) << onewire::ResetShift;
        cur.flags = fromStart ? uint16_t(Note) : uint16_t(0);
        bytes.clear();
        open = true;
        state = State::Presence;
        resetEnd = lastEnd = end;
        shift = bits = romBytes = 0;
        crc = 0;
        presence = commandSeen = romCode = slotSeen = false;
    }

    void byte(uint8_t value)
    {
        if (!commandSeen) {
            commandSeen = true;
            cur.value = value;
            cur.bits = 8;
            romCode = value == onewire::ReadRom || value == onewire::MatchRom;
            return;
        }
        bytes.push_back(value);
        if (!romCode || romBytes >= 8)
            return;
        if (++romBytes < 8) {
            crc = onewire::crc8(crc, value);
            return;
        }
        // The eighth byte: the CRC of the seven before it.
        cur.aux |= onewire::RomCheckedBit;
        cur.check = value;
        cur.checkCalc = crc;
        if (value != crc)
            cur.flags |= CheckError;
    }

    void slot(int64_t first, int64_t end)
    {
        const int64_t length = end - first;
        if (!atMost(length, slotLowMax))
            cur.flags |= FramingError; // longer than a 0, shorter than a reset
        if (slotSeen && !atLeast(first - lastSlot, slotMin))
            cur.flags |= TimingError;
        lastSlot = first;
        slotSeen = true;
        // No tolerance on the decision. A low of n samples lasted between
        // n - 1 and n + 1: within a sample of 15 us it may have been either.
        const double low = double(length);
        if (low <= oneMax + Eps)
            shift |= 1u << bits;
        if (low > oneMax - 1.0 + Eps && low < oneMax + 1.0 - Eps)
            cur.flags |= Ambiguous;
        lastEnd = std::max(end, first + slotMin);
        if (++bits < 8)
            return;
        const uint8_t value = uint8_t(shift);
        shift = bits = 0;
        byte(value);
    }

    // A low pulse from `fall` to `rise`. fromStart: low since the record began.
    void pulse(int64_t fall, int64_t rise, bool fromStart)
    {
        if (atLeast(rise - fall, resetMin)) {
            reset(fall, rise, fromStart);
            return;
        }
        if (state == State::Hunt) {
            if (fromStart && !fragment) {
                fragment = true;
                fragmentFirst = 0;
            }
            return;
        }
        if (state == State::Presence) {
            const int64_t after = fall - resetEnd;
            if (atMost(after, answer)) { // the devices' answer
                const int64_t length = rise - fall;
                // A second pulse in the window is late by this rule too: in-limit answers always overlap.
                if (!atMost(after, presenceHighMax) || !atLeast(length, presenceLowMin) ||
                    !atMost(length, presenceLowMax))
                    cur.flags |= TimingError;
                presence = true;
                cur.aux |= onewire::PresenceBit;
                lastEnd = rise;
                return;
            }
            if (!presence)
                cur.flags |= NoResponse;
            if (!atLeast(after, resetHighMin))
                cur.flags |= TimingError; // a slot before tRSTH is over
            state = State::Slots;
        }
        slot(fall, rise);
    }
};

} // namespace

void decodeOneWire(const Line &dq, double dt, Result &out)
{
    out.protocol = "1-Wire";
    out.dt = dt;
    out.text = oneWireText;
    const int64_t samples = dq.samples;
    if (!(dt > 0.0) || samples <= 0)
        return;
    const double one = onewire::OneLowMax / dt; // samples in 15 us
    if (one < 4.0) { // as decodeUart wants 4 samples a bit
        char t[128];
        std::snprintf(t, sizeof t,
                      "%.1f samples in 15 us: a 1 and a 0 may not be told apart (4 or more needed)", one);
        out.notes.push_back(t);
    }
    if (one < 2.0)
        return;
    OneWire w(out);
    auto n = [&](double seconds) { return int64_t(std::llround(seconds / dt)); };
    w.oneMax = one;
    w.resetMin = n(onewire::ResetLowMin);
    w.resetHighMin = n(onewire::ResetHighMin);
    w.answer = n(onewire::PresenceHighMax + onewire::PresenceLowMax); // an in-limit answer is over by then
    w.presenceHighMax = n(onewire::PresenceHighMax);
    w.presenceLowMin = n(onewire::PresenceLowMin);
    w.presenceLowMax = n(onewire::PresenceLowMax);
    w.slotMin = n(onewire::SlotMin);
    w.slotLowMax = n(onewire::SlotLowMax);

    bool lowFromStart = !dq.initial; // its length is then a lower bound
    bool low = !dq.initial;
    int64_t fall = 0;
    for (const Edge &e : dq.edges) {
        if (e.at >= samples)
            break;
        low = !e.high;
        if (!e.high) {
            fall = e.at;
            if (w.state == OneWire::State::Hunt && !w.fragment) {
                w.fragment = true;
                w.fragmentFirst = fall;
            }
            continue;
        }
        const bool fromStart = lowFromStart;
        lowFromStart = false;
        w.pulse(fall, e.at, fromStart);
    }

    if (low) {
        const int64_t first = lowFromStart ? 0 : fall;
        if (atLeast(samples - first, w.resetMin)) { // a reset goes on at the record's end
            w.reset(first, samples, lowFromStart);
            w.close(samples, Partial, false);
        } else if (w.open) { // inside a presence pulse or a slot
            w.lastEnd = samples;
            w.close(samples, Partial, false);
        } else {
            if (!w.fragment) {
                w.fragment = true;
                w.fragmentFirst = first;
            }
            w.pushFragment(samples);
        }
    } else if (w.open) {
        const bool waiting = w.state == OneWire::State::Presence && !w.presence && samples - w.resetEnd < w.answer;
        if (waiting) { // the answer may be past the record
            w.lastEnd = samples;
            w.close(samples, Partial, false);
        } else { // no reset follows: more slots may come past the record
            w.cur.aux |= onewire::LastBit;
            w.close(samples, Note, w.state == OneWire::State::Presence);
        }
    }
    w.pushFragment(samples);
}

Text oneWireText(const Result &r, const Event &e)
{
    if (e.kind == onewire::Fragment)
        return {"Fragment", "before the first reset", ".."};
    char buf[64];
    std::string data;
    char label[16] = "RST";
    if (e.bits) {
        std::snprintf(buf, sizeof buf, "ROM %02X", unsigned(e.value));
        data = buf;
        const char *name = onewire::romCommandName(e.value);
        if (*name)
            data += std::string(" ") + name;
        std::snprintf(label, sizeof label, "%02X", unsigned(e.value));
    } else {
        data = "no ROM command";
    }
    if (e.count)
        data += "  " + hexBytes(r.payload(e), e.count);
    std::snprintf(buf, sizeof buf, "  reset %s%.0fus pres %s", onewire::resetFromStart(e) ? ">=" : "",
                  double(onewire::resetSamples(e)) * r.dt * 1e6, onewire::presence(e) ? "yes" : "no");
    data += buf;
    if (onewire::romChecked(e)) {
        std::snprintf(buf, sizeof buf, " CRC %02X %s", unsigned(e.checkCalc), (e.flags & CheckError) ? "bad" : "ok");
        data += buf;
    }
    if (onewire::spareBits(e)) {
        std::snprintf(buf, sizeof buf, " +%ub %02X", onewire::spareBits(e), onewire::spareValue(e));
        data += buf;
    }
    return {"Transaction", data, label};
}

} // namespace dec
