#pragma once
// DMX512 (ANSI E1.11 DMX512-A) on one line: the RS-485 pair as CH1 - CH2
// (Data+ minus Data-), or a receiver's RO pin; idle (mark) high.
#include "decode.h"

namespace dec {

struct DmxOptions {
    double baud = 250000.0;  // fixed by the standard; change only for out-of-spec sources
    bool checkTiming = true; // flag breaks under 88 us and MABs under 8 us or of 1 s or more
};

namespace dmx {
enum Kind : uint8_t {
    // The line low for a whole slot (11 bits) or longer. value = length, us.
    // Flags: TimingError (under 88 us, the receiver minimum), Partial (cut by
    // the record's start or end: no timing check).
    Break = 0,
    // Mark after break: from the break's end to the start code's start bit.
    // value = length, us. Flags: TimingError (under 8 us or 1 s or more),
    // Partial (the record ends before the start code).
    Mab = 1,
    // One packet, from the start code slot to its last slot's end: it spans
    // its Slot events. value = start code (0x00 dimmer data, 0xCC RDM, 0x17
    // text, ...), aux = number of complete data slots (start code not counted),
    // payload = the data slots without the start code (payload[i] = slot
    // i + 1). Flags: FramingError (a slot with a stop bit low, or more than
    // 512 data slots), Ambiguous (from a slot), Partial (the record ends inside it; see
    // decode_dmx.cpp for when a packet at the record's end is complete).
    Packet = 2,
    // One data slot. value = slot value, aux = slot number 1..512 (above 512:
    // FramingError). Flags: FramingError (either stop bit low, or the slot
    // cut by the next break: bits = the data bits read), Partial (cut by the
    // record's end), Ambiguous (read after re-aligning on a framing error:
    // the slot number may be off).
    Slot = 3,
};
}

// Slots before the record's first break are not decoded (their slot numbers
// and even their byte alignment are unknown): a record note says so.
void decodeDmx(const Line &line, double dt, const DmxOptions &o, Result &out);
Text dmxText(const Result &r, const Event &e);

} // namespace dec
