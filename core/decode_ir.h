#pragma once
// Infrared remote codes on one channel: the output of an IR receiver module
// (its OUT pin: idle high, low while a burst of carrier is received). The
// carrier itself is not decoded: a raw 38 kHz line (a transmitter's LED drive)
// never makes a leader and stays one fragment. Formats: NEC (pulse distance)
// and RC-5 (Manchester), told apart by their first burst: a 9 ms leader, or a
// half bit of 889 us or two after an idle line.
//
// NEC, as Vishay "Data Formats for IR Remote Control" (document 80071) and TI
// SLAA644B (5.1) state it:
//   leader  a 9 ms burst, then 4.5 ms of space before a data frame (Vishay,
//           TI) or 2.25 ms before the repeat frame's 560 us burst (TI, Fig. 14);
//   bit     a 560 us burst (TI); its value by the distance from its burst to
//           the next one: 1.125 ms a 0, 2.25 ms a 1 (Vishay); 32 bits, each
//           byte LSB first (TI, Figure 13): address, address inverted, command,
//           command inverted; a 560 us tail burst ends the last bit (TI).
// Neither document gives tolerances: every window below is this decoder's own
// choice. A burst of 6.75 ms or more is a leader (TimingError outside 9 ms
// +-25 %). The leader's space is decided at 3.375 ms, between its two values,
// and is TimingError outside +-25 % of the one chosen. A bit is a 1 from a
// distance of 1.6875 ms, between its two values; TimingError outside 0.84 ms
// (1.125 ms - 25 %) to 2.8125 ms (2.25 ms + 25 %). A bit's burst is TimingError
// outside 280..1120 us (half to twice 560 us: receiver modules stretch and
// shorten bursts). A distance over 2.8125 ms is no bit: it ends the frame. The
// frame periods (108 and 110 ms) are not checked.
//
// RC-5, as TI SLAA644B (5.2) states it: 14 bits of 1.778 ms, each two halves of
// 889 us; a 1 is space then burst, a 0 burst then space (Figure 19): S1 and S2
// (1), the toggle bit, 5 address bits and 6 command bits, MSB first (Figure
// 20). S2 = 0 is the extended format (RC-5X), noted. The first edge seen is
// S1's middle (its first half is idle, after at least 2.5 half bits of idle).
// An interval between edges is one half bit within +-25 % of 889 us or two
// within +-25 % of 1.778 ms. A frame is reported only when every interval is in
// those windows, all 14 bits are read and then the line stays idle for more
// than 2.5 half bits; anything else is a fragment, never a frame with an
// error: NEC bits (560 us bursts) whose leader is not in the record would
// otherwise read as RC-5 frames now and then.
//
// Every window is met within one sample (an edge is known to a sample).
// Sample rate: a 560 us burst should be 5 samples or more (about 9 kS/s);
// under that a note, under 2 samples nothing is decoded.
#include "decode.h"

namespace dec {

namespace ir {
enum Kind : uint8_t {
    // A NEC data frame, from its leader's first sample to the end of its last
    // burst (the tail burst of a whole frame).
    //   value  the bits received, the first in bit 0: a whole frame is
    //          address | ~address << 8 | command << 16 | ~command << 24
    //   bits   how many (32 for a whole frame, 0 for a leader the record cuts)
    //   aux    the address: the first byte. When the second byte is not the
    //          first inverted (Note), the address is 16 bits: value & 0xFFFF
    //   check  the 4th byte, checkCalc the 3rd inverted (whole frames only)
    //   payload the whole bytes received, as sent
    // Flags: CheckError (the 4th byte is not the 3rd inverted), Note (a 16-bit
    // address, not an error), TimingError, FramingError (the frame ended before
    // its 32nd bit), Partial (the record ends inside it), NotChecked (fewer
    // than 32 bits).
    NecFrame = 0,
    // The NEC repeat frame (leader, 2.25 ms, a burst). bits 0, no payload.
    // Flags TimingError, Partial.
    NecRepeat = 1,
    // An RC-5 frame, from S1's start (its idle first half) to the end of its
    // last bit.
    //   value  the 14 bits as sent, S1 in bit 13: S2 bit 12, toggle bit 11,
    //          address bits 10-6, command bits 5-0
    //   bits   14
    //   aux    the address (5 bits)
    //   payload the address and the command
    // Flags: Note (S2 = 0, the extended format), Partial (the record ends less
    // than 2.5 half bits after it: a 15th bit may still come).
    Rc5Frame = 2,
    // Bursts that make no frame: cut by the record's start or end (Partial),
    // or between frames (FramingError). A burst the record's end cuts is a
    // fragment of its own, Partial, after any stray bursts before it.
    Fragment = 3,
};
}

// line: the receiver's output, idle high (invert an idle-low line when
// digitizing). dt: s per sample.
void decodeIr(const Line &line, double dt, Result &out);
Text irText(const Result &r, const Event &e);

} // namespace dec
