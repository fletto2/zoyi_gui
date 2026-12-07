#pragma once
// 1-Wire at standard speed on one line (DQ, idle high through its pullup),
// read from the lengths of its low pulses. The limits are the DS18B20
// datasheet's (AC Electrical Characteristics, 1-Wire timing):
//   reset     low for at least 480 us (tRSTL);
//   presence  a low pulse that starts within 300 us after the reset's
//             release: the devices' answer. Within its limits it starts at
//             most 60 us after the release (tPDHIGH) and lasts 60..240 us
//             (tPDLOW), so it is over by 300 us; outside them it is a
//             TimingError;
//   slot      any later low pulse: a 1 when the line is back high within
//             15 us (tLOW1, and tRDV for a bit a device sends), else a 0; a
//             low of more than 120 us (tLOW0) that is no reset is a
//             FramingError; a slot begun less than 60 us (tSLOT) after the one
//             before it, or less than 480 us (tRSTH) after the reset's
//             release, is a TimingError.
// Every limit is compared with one sample of tolerance (an edge is known to a
// sample), but for the 15 us that tell a 1 from a 0: that decision is taken
// on the low time as measured, and a low time within a sample of 15 us (it
// may have been either) is Ambiguous. Overdrive speed is not decoded: its
// slots are shorter than a standard one and are flagged TimingError.
// Under 4 samples in 15 us (as decodeUart wants 4 a bit) a note says a 1 and a
// 0 may not be told apart;
// under 2 nothing is decoded. A master's shortest low (tLOW1 allows 1 us) may
// still fall between two samples: the bits after it then shift unseen.
// Bits are LSB first, eight a byte from the first slot after the presence
// window. The first byte is the ROM command; after Read ROM (33h) and Match
// ROM (55h) the next eight bytes are a ROM code whose last byte is the CRC-8
// (X8 + X5 + X4 + 1, Dallas/Maxim) of the seven before it.
#include "decode.h"

namespace dec {

namespace onewire {
enum Kind : uint8_t {
    // One transaction, from a reset's falling edge to the last slot before the
    // next reset (that slot's start and 60 us, or its rising edge when later).
    //   value    the ROM command (the first byte), bits 8; bits 0 when no whole
    //            byte followed the reset
    //   aux      see the accessors below: presence, ROM CRC compared, the slots
    //            after the last whole byte, last in the record, the reset's low time
    //   check    the ROM code's CRC byte as received, checkCalc as computed,
    //            when romChecked()
    //   payload  the bytes after the ROM command
    // Flags: NoResponse (no presence pulse), CheckError (the ROM code's CRC),
    // NotChecked (a ROM code not received whole), TimingError, FramingError,
    // Ambiguous (a slot's low time within a sample of 15 us),
    // Note (the reset began before the record, start 0: its length a lower
    // bound; or no reset follows in the record, last(): nothing but the next
    // reset ends a transaction, so more slots may follow past the record),
    // Partial (the record ends inside a low pulse, or within the 300 us an
    // answer may start in).
    Transaction = 0,
    // Slots before the record's first reset. Partial.
    Fragment = 1,
};

constexpr double ResetLowMin = 480e-6, ResetHighMin = 480e-6, PresenceHighMax = 60e-6,
                 PresenceLowMin = 60e-6, PresenceLowMax = 240e-6, SlotMin = 60e-6, SlotLowMax = 120e-6,
                 OneLowMax = 15e-6; // s
constexpr uint8_t ReadRom = 0x33, MatchRom = 0x55, SkipRom = 0xCC, SearchRom = 0xF0, AlarmSearch = 0xEC;

// aux of a Transaction:
//   bit 0      a presence pulse was seen
//   bit 1      the ROM code's CRC was compared (check, checkCalc)
//   bits 2-4   slots after the last whole byte (0..7)
//   bits 5-11  their bits, the first in bit 5
//   bit 12     no reset follows in the record: its last transaction
//   bits 13-31 the reset's low time in samples (saturates at 0x7FFFF)
constexpr uint32_t PresenceBit = 1u << 0, RomCheckedBit = 1u << 1, LastBit = 1u << 12, ResetMask = 0x7FFFF;
constexpr unsigned ResetShift = 13;
inline bool presence(const Event &e) { return e.aux & PresenceBit; }
inline bool romChecked(const Event &e) { return e.aux & RomCheckedBit; }
inline unsigned spareBits(const Event &e) { return (e.aux >> 2) & 7u; }
inline unsigned spareValue(const Event &e) { return (e.aux >> 5) & 0x7Fu; }
inline bool last(const Event &e) { return e.aux & LastBit; }
inline uint32_t resetSamples(const Event &e) { return (e.aux >> ResetShift) & ResetMask; }
// The reset was low from the record's first sample: it may be longer.
inline bool resetFromStart(const Event &e) { return e.kind == Transaction && e.start == 0; }

// One byte into the CRC-8 register (X8 + X5 + X4 + 1, LSB first, start from 0).
uint8_t crc8(uint8_t crc, uint8_t byte);
// "Read ROM", "Match ROM", "Skip ROM", "Search ROM", "Alarm Search", else "".
const char *romCommandName(unsigned command);
} // namespace onewire

// dq: idle high. dt: s per sample.
void decodeOneWire(const Line &dq, double dt, Result &out);
Text oneWireText(const Result &r, const Event &e);

} // namespace dec
