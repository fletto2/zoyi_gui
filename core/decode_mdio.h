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
// A frame whose start bits are 00 is clause 45 (IEEE 802.3 clause 45): the same 32
// bits, the op code 00 address, 01 write, 11 read, 10 read then increment
// the address; the two 5-bit fields are the port address and the device
// address, the 16 bits an address or data. Its turnaround is checked as
// clause 22's: 10 when the station drives the 16 bits (address, write), the
// device's 0 in its second bit when the device does (read, read-increment).
// MDC may stop between frames and inside one: pauses end nothing.
//
// Where a frame starts is known only after 32 ones in a row (no frame holds
// more than 28), whether they were read as idle bits or as the end of a frame
// that began on the wrong bit: a frame before them in the record is
// Ambiguous, and so is every frame after it until 32 ones come. A whole frame
// proves nothing: read from the wrong bit, a stream with its preambles
// suppressed gives 32-bit frames just the same.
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
    // Flags: NoResponse (a read, or a clause 45 read-increment, whose
    // turnaround's second bit is not the device's 0: none answered),
    // FramingError (start 01 with an op code of 00 or 11, a write or clause 45
    // address turnaround other than 10, or no idle bit after the frame
    // before), Note (start 00: clause 45), Ambiguous (a frame found before the
    // record shows 32 ones, so where it starts is not known; or an MDIO edge
    // within the window of a latching edge), Partial (the record ends inside
    // the frame).
    // preamble() counts the idle bits since the frame before: fewer than the
    // ones in a row when that frame was read from the wrong bit.
    Frame = 0,
    // Bits before the first idle bit of the record (it began inside a frame). Partial.
    Fragment = 1,
};

constexpr unsigned FrameBits = 32, PreambleBits = 32;
constexpr unsigned Read = 2, Write = 1; // clause 22 op codes
constexpr unsigned C45Address = 0, C45Write = 1, C45ReadIncrement = 2, C45Read = 3; // clause 45 op codes

// aux of a whole Frame: bits 0-4 the PHY address (clause 45: the port
// address), 8-12 the register address (clause 45: the device address),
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
inline bool clause45(const Event &e) { return whole(e) && startBits(e) == 0; }
// What a whole frame does. Clause 22 (start 01): 'R' or 'W' for op code 10 or
// 01, else 0. Clause 45 (start 00): 'A' address, 'W' write, 'R' read, 'I'
// read then increment the address. 0 for a cut frame too.
inline char direction(const Event &e)
{
    if (!whole(e))
        return 0;
    if (startBits(e) == 1)
        return op(e) == Read ? 'R' : op(e) == Write ? 'W' : 0;
    return op(e) == C45Address ? 'A' : op(e) == C45Write ? 'W' : op(e) == C45Read ? 'R' : 'I';
}
// The device drives the 16 bits (and the turnaround's second bit).
inline bool deviceDrives(const Event &e) { return direction(e) == 'R' || direction(e) == 'I'; }
} // namespace mdio

void decodeMdio(const Line &mdc, const Line &mdio, double dt, const MdioOptions &o, Result &out);
Text mdioText(const Result &r, const Event &e);

} // namespace dec
