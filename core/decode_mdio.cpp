// MDIO: walk MDC's edges in sample order; on each rising edge latch MDIO's
// level on the sample before it (the last one with MDC low). Outside a frame
// a 1 is an idle bit and a 0 after at least one idle bit starts a frame of
// 32 bits: the start's two bits, the op code, the PHY and register
// addresses, the turnaround and 16 data bits.
#include "decode_mdio.h"

#include <algorithm>
#include <cstdio>
#include <string>

namespace dec {

void decodeMdio(const Line &mdc, const Line &mdioLine, double dt, const MdioOptions &o, Result &out)
{
    out.protocol = "MDIO";
    out.dt = dt;
    out.text = mdioText;
    const int64_t samples = std::min(mdc.samples, mdioLine.samples);
    if (samples <= 0)
        return;
    const int64_t window = std::clamp(o.window, 0, 1000);

    enum class State { Hunt, Idle, Frame } state = State::Hunt;
    unsigned ones = 0;      // idle bits since the last frame or 0 (255 at most)
    unsigned run = 0;       // ones in a row up to now, in a frame or not (255 at most)
    bool aligned = false;   // 32 ones in a row seen: where a frame starts is known
    bool idleAfter = true;  // an idle bit since the last frame
    bool fragment = false;
    int64_t fragmentFirst = 0, fragmentLast = 0;
    Event cur;
    uint32_t shift = 0;     // the frame's bits after its first start bit
    unsigned bits = 0;      // the frame's bits received
    uint16_t frameFlags = 0;
    int64_t frameLast = 0;  // the frame's last latching edge
    int64_t shortHalf = 0, lastEdge = -1;

    auto stray = [&](int64_t at) {
        if (!fragment) {
            fragment = true;
            fragmentFirst = at;
        }
        fragmentLast = at;
    };
    auto pushFragment = [&]() {
        if (fragment && fragmentFirst < fragmentLast) {
            Event e;
            e.kind = mdio::Fragment;
            e.start = fragmentFirst;
            e.end = fragmentLast;
            e.bits = 0;
            e.flags = Partial;
            out.events.push_back(e);
        }
        fragment = false;
    };
    // shift holds the bits after the first start bit: the start's second bit,
    // op 2, PHY 5, register 5, TA 2, data 16.
    auto close = [&](int64_t last, uint16_t flags) {
        cur.flags |= frameFlags | flags;
        cur.end = last + 1;
        if (bits == mdio::FrameBits) {
            const uint32_t s = shift; // 31 bits: the start's second bit at bit 30
            const unsigned start = (s >> 30) & 1u, opcode = (s >> 28) & 3u, phy = (s >> 23) & 0x1Fu,
                           reg = (s >> 18) & 0x1Fu, ta = (s >> 16) & 3u;
            cur.aux |= phy | reg << 8 | opcode << 16 | start << 18 | ta << 20;
            cur.value = s & 0xFFFFu;
            cur.bits = 16;
            bool known = true, read = false;
            if (!start) { // ST 00: clause 45, every op code is one
                cur.flags |= Note;
                read = opcode == mdio::C45Read || opcode == mdio::C45ReadIncrement;
            } else if (opcode == mdio::Read || opcode == mdio::Write) {
                read = opcode == mdio::Read;
            } else {
                known = false;
                cur.flags |= FramingError;
            }
            if (known && read && (ta & 1u))
                cur.flags |= NoResponse; // the device drives the second turnaround bit to 0
            else if (known && !read && ta != 2u)
                cur.flags |= FramingError;
        } else {
            cur.value = shift; // the first start bit, a 0, is the highest of `bits`
            cur.bits = uint8_t(bits);
        }
        out.events.push_back(cur);
    };
    // One bit latched at `at`.
    auto bit = [&](bool value, int64_t at, bool ambiguous) {
        run = value ? std::min(run + 1, 255u) : 0;
        if (state != State::Frame) {
            // 32 ones in a row: no frame holds that many (28 at most: an
            // unanswered read of register 1Fh of PHY 1Fh), so the line is
            // idle, also when the first of them were read as the end of a
            // frame that began on the wrong bit.
            if (run >= mdio::PreambleBits)
                aligned = true;
            if (value) {
                idleAfter = true;
                if (ones < 255)
                    ++ones;
                if (state == State::Hunt) { // the first idle bit
                    stray(at);
                    pushFragment();
                    state = State::Idle;
                }
                return;
            }
            if (state == State::Hunt) { // no idle bit seen yet: inside something
                stray(at);
                return;
            }
            cur = Event();
            cur.kind = mdio::Frame;
            cur.start = at;
            cur.aux = uint32_t(ones) << 24;
            cur.flags = uint16_t((aligned ? 0 : Ambiguous) | (idleAfter ? 0 : FramingError) |
                                 (ambiguous ? Ambiguous : 0));
            state = State::Frame;
            shift = 0;
            bits = 1;
            ones = 0;
            frameFlags = 0;
            frameLast = at;
            return;
        }
        if (ambiguous)
            frameFlags |= Ambiguous;
        shift = shift << 1 | uint32_t(value);
        ++bits;
        frameLast = at;
        if (bits == mdio::FrameBits) {
            close(at, 0);
            state = State::Idle; // (a whole frame says nothing of where the next one starts)
            idleAfter = false;
        }
    };

    const auto &de = mdioLine.edges;
    for (const Edge &c : mdc.edges) {
        if (c.at >= samples)
            break;
        if (lastEdge >= 0 && c.at - lastEdge < 3)
            ++shortHalf; // a whole half period under 3 samples
        lastEdge = c.at;
        if (!c.high)
            continue; // MDIO is latched on the rising edge
        const int64_t t = c.at;
        const bool value = mdioLine.levelAt(t - 1);
        const size_t k = mdioLine.edgeAtOrAfter(t - window);
        const bool ambiguous = k < de.size() && de[k].at <= t + window;
        bit(value, t, ambiguous);
    }
    if (state == State::Frame)
        close(frameLast, Partial);
    else if (state == State::Hunt)
        pushFragment();
    if (shortHalf > 0) {
        char t[112];
        std::snprintf(t, sizeof t, "MDC half period under 3 samples %lld times: use a faster timebase",
                      (long long)shortHalf);
        out.notes.push_back(t);
    }
}

Text mdioText(const Result &, const Event &e)
{
    if (e.kind == mdio::Fragment)
        return {"Fragment", "before the first idle bit", ".."};
    char data[96], label[16];
    if (!mdio::whole(e)) {
        std::snprintf(data, sizeof data, "%u of 32 bits", unsigned(e.bits));
        std::snprintf(label, sizeof label, "%u/32", unsigned(e.bits));
        return {"Frame", data, label};
    }
    const char d = mdio::direction(e);
    const unsigned st = mdio::startBits(e), op = mdio::op(e), ta = mdio::turnaround(e);
    if (mdio::clause45(e)) { // the port and device addresses, then what the 16 bits are
        const char *what = d == 'A' ? "address" : d == 'W' ? "write" : d == 'R' ? "read" : "read+inc";
        std::snprintf(data, sizeof data, "PRT %02X DEV %02X %s %s  ST 00 OP %u%u TA %u%u pre %u", mdio::phy(e),
                      mdio::reg(e), what, hex(e.value, 16).c_str(), op >> 1, op & 1u, ta >> 1, ta & 1u,
                      mdio::preamble(e));
        std::snprintf(label, sizeof label, "%02X.%02X %c", mdio::phy(e), mdio::reg(e), d);
        const char *type = d == 'A' ? "C45 address" : d == 'W' ? "C45 write" : d == 'R' ? "C45 read" : "C45 read+inc";
        return {type, data, label};
    }
    std::snprintf(data, sizeof data, "PHY %02X reg %02X %s %s  ST 0%u OP %u%u TA %u%u pre %u", mdio::phy(e),
                  mdio::reg(e), d == 'R' ? "read" : d == 'W' ? "write" : "op?", hex(e.value, 16).c_str(), st,
                  op >> 1, op & 1u, ta >> 1, ta & 1u, mdio::preamble(e));
    std::snprintf(label, sizeof label, "%02X:%c%02X", mdio::phy(e), d ? d : '?', mdio::reg(e));
    const char *type = d == 'R' ? "Read" : d == 'W' ? "Write" : "Frame";
    return {type, data, label};
}

} // namespace dec
