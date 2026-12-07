#pragma once
// MDIO / MDC, the Ethernet PHY management interface (IEEE 802.3 clause 22),
// on two channels: MDC (the clock) and MDIO (the data). As TI's DP83848
// (SNLS266E, 6.4.3) and DP83822 (SNLS505H, 7.4.2) datasheets state it: MDIO
// is latched on MDC's rising edge; a frame is
//   <idle><start 01><op 10 read, 01 write><PHY address, 5 bits>
//   <register address, 5 bits><turnaround: Z0 read, 10 write><16 data bits><idle>,
// every field MSB first (Figure 6-2: PHY address 01100 is 0Ch). MDIO idles
// high through its pullup; 32 ones of preamble may come first, but a PHY may
// allow them to be suppressed, so at least one idle bit (a 1) before the
// start's 0 is all that is required between frames (6.4.3.3).
// A frame whose start bits are 00 is clause 45: its fields are shown by
// position only, with no read or write (direction() is 0) and no turnaround
// check. MDC may stop between frames and inside one: pauses end nothing.
// Each bit is MDIO's level on the sample before MDC's rising edge (the last
// one with MDC low), so an MDIO edge on the rising edge's own sample is read
// as the old level. Any MDIO edge within MdioOptions::window of the rising
// edge (the same sample when 0) flags the bit Ambiguous. A whole MDC half period under 3 samples is counted in a note.
// Bits before the record's first idle bit are one Fragment.
#include "decode.h"

namespace dec {

struct MdioOptions {
    // An MDIO edge within this many samples of an MDC rising edge (either
    // side, both ends counted) makes that bit Ambiguous: their order is not
    // known. 0: only an edge on the same sample. 0 to 1000.
    int window = 0;
};

namespace mdio {
enum Kind : uint8_t {
    // One frame, from its first start bit's rising MDC edge to the sample
    // after its last bit's rising MDC edge.
    //   value  the 16 data bits, bits 16; for a frame the record cuts (Partial),
    //          every bit received, the first start bit highest, bits = how many
    //   aux    the fields of a whole frame, see the accessors below
    // Flags: NoResponse (a clause 22 read whose turnaround's second bit is not
    // the PHY's 0: no PHY answered), FramingError (start 01 with an op code of
    // 00 or 11, a write turnaround other than 10, or no idle bit after the
    // frame before), Note (start 00: clause 45), Ambiguous (a frame found
    // before the record shows 32 ones or a whole frame, so where it starts is
    // not known; or an MDIO edge within the window of a latching edge),
    // Partial (the record ends inside the frame).
    Frame = 0,
    // Bits before the first idle bit of the record (it began inside a frame). Partial.
    Fragment = 1,
};

constexpr unsigned FrameBits = 32, PreambleBits = 32;
constexpr unsigned Read = 2, Write = 1; // clause 22 op codes

// aux of a whole Frame: bits 0-4 the PHY address, 8-12 the register address,
// 16-17 the op code, 18-19 the start bits as received (1 for 01, 0 for 00),
// 20-21 the turnaround as received, 24-31 the ones before the start (the
// preamble, 255 at most).
inline bool whole(const Event &e) { return e.kind == Frame && !(e.flags & Partial); }
inline unsigned phy(const Event &e) { return e.aux & 0x1Fu; }
inline unsigned reg(const Event &e) { return (e.aux >> 8) & 0x1Fu; }
inline unsigned op(const Event &e) { return (e.aux >> 16) & 3u; }
inline unsigned startBits(const Event &e) { return (e.aux >> 18) & 3u; }
inline unsigned turnaround(const Event &e) { return (e.aux >> 20) & 3u; }
inline unsigned preamble(const Event &e) { return (e.aux >> 24) & 0xFFu; }
// 'R' or 'W' for a whole clause 22 read or write (start 01, op code 10 or
// 01), else 0: a clause 45 frame, an op code of 00 or 11, or a cut frame.
inline char direction(const Event &e)
{
    if (!whole(e) || startBits(e) != 1)
        return 0;
    return op(e) == Read ? 'R' : op(e) == Write ? 'W' : 0;
}
} // namespace mdio

void decodeMdio(const Line &mdc, const Line &mdio, double dt, const MdioOptions &o, Result &out);
Text mdioText(const Result &r, const Event &e);

} // namespace dec
