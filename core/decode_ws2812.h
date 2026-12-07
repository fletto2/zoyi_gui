#pragma once
// WS2812 / WS2812B ("NeoPixel") LED strip data on one channel: DIN, idle low.
//
// Read from the lengths of the high and low times. The limits are the WS2812B
// datasheet's ("Data transfer time", TH + TL = 1.25 us +-600 ns):
//   0 code  high 0.4 us +-150 ns (T0H);
//   1 code  high 0.8 us +-150 ns (T1H);
//   reset   low for 50 us or more (RES): the next bit is the first of LED 1.
// A bit is a 1 when its high time is 0.6 us or more, the middle of the gap
// between the two codes (0.55..0.65 us); a high time inside that gap is
// Ambiguous. TimingError: a high time under 0.25 us or over 0.95 us, or a bit
// (rise to rise) under 0.65 us or over 1.85 us that no reset ends. The limits
// other than the 0.6 us decision are met within one sample.
// Bits are MSB first, 24 a LED in the order green, red, blue ("Composition of
// 24bit data"). The WS2812's own times (T0H 0.35 us, T1H 0.7 us) fall on the
// same sides of 0.6 us. Four-byte LEDs (RGBW, SK6812 RGBW) are not decoded:
// they read as LEDs of 24 bits, out of step.
//
// The first refresh cycle needs its reset in the record: bits before the first
// 50 us of low are one Fragment (a record starting mid-frame). A record that
// starts low counts that low toward the reset.
//
// Sample rate: 0.4 us should be 5 samples or more (12.5 MS/s); under that a
// note, under 2 samples (5 MS/s) nothing is decoded.
#include "decode.h"

namespace dec {

namespace ws2812 {
enum Kind : uint8_t {
    // One LED, from its first rise to the end of its last bit (the next LED's
    // first rise, or the last bit's fall before a reset or the record's end).
    //   value  the bits as sent, the first one highest: 0xGGRRBB for a whole LED
    //   bits   24, or the bits received of a LED that is not whole
    //   aux    the LED's number in its refresh cycle, from 1
    //   payload green, red, blue (only the whole bytes of a LED that is not whole)
    // Flags: Ambiguous, TimingError, FramingError (a reset before the 24th
    // bit), Partial (the record ends inside the LED), Note (the last LED of the
    // record with no reset after it: more may follow).
    Led = 0,
    // Bits before the record's first reset; flags Partial (the record's start
    // cuts them). value and bits 0.
    Fragment = 1,
};
}

// line: DIN, idle low. dt: s per sample.
void decodeWs2812(const Line &line, double dt, Result &out);
Text ws2812Text(const Result &r, const Event &e);

} // namespace dec
