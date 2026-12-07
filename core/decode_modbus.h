#pragma once
// Modbus RTU on one logic line, MARK = 1: an RS-485 pair (CH1 - CH2), a
// receiver's RO pin or a UART line. The panel digitizes it idle-high (invert
// an idle-low line), as for UART.
//
// By "MODBUS over Serial Line Specification and Implementation Guide V1.02"
// (2.5.1):
//   character  8 data bits, LSB first, with the configured parity and stop
//              bits (read by decodeUart);
//   frame      characters with no more than 1.5 character times between them
//              (t1.5), ended by a silent interval of at least 3.5 character
//              times (t3.5); above 19200 Bd the fixed 750 us and 1.750 ms.
//              A gap between t1.5 and t3.5 keeps the frame and is a
//              TimingError;
//   layout     address, function code, 0..252 data bytes, CRC low byte, CRC
//              high byte: at most 256 bytes;
//   CRC        over every byte before it, from FFFFh, polynomial A001h
//              (2.5.1.2, appendix B).
// Gaps are measured from a character's nominal end (its start and a whole
// character time) to the next START, with one sample of tolerance. The
// nominal end is the configured baud rate's: a sender whose clock is fast
// replies sooner than t3.5 on that scale (3.2 lets a transmitter be 1 % off
// and wants a receiver to accept 2 %). ModbusOptions::clockTolerance allows
// for it.
//
// The first frame needs 3.5 character times of idle before it, counted from
// the end of the character before it when there is one, else from the line's
// last rise or the record's start: activity before that is one Fragment
// event (Partial). A break (the line low for longer than a character) inside
// a frame is a FramingError of that frame; a break between frames opens
// nothing.
#include "decode.h"
#include "decode_uart.h"

namespace dec {

struct ModbusOptions {
    double baud = 19200.0;
    Parity parity = Parity::Even; // the specification's default; with None it asks for two stop bits
    double stopBits = 1.0;        // 1, 1.5 or 2
    // The sender's clock error allowed for, as a fraction (0.02 is 2 %), 0 to
    // ClockToleranceMax: a frame ends at a gap of t3.5 on a clock this much
    // fast, and a gap is a TimingError only past t1.5 on a clock this much
    // slow. 0: the configured baud rate's own times.
    double clockTolerance = 0.0;
};

namespace modbus {
enum Kind : uint8_t {
    // One frame, from its first START to the end of its last stop bit.
    //   value     the address (0 broadcast), bits 8; bits 0 (and aux 0) when the record
    //             ends inside the frame's first character: no address
    //   aux       characters received (the address and the CRC included; not capped)
    //   check     the CRC as received (low byte first on the line), checkCalc as computed,
    //             both only when the CRC was compared (flag NotChecked clear)
    //   payload   the PDU: the function code, then the data (at most 253 bytes)
    // Flags: CheckError (the CRC), ParityError, FramingError (a stop bit at space, a
    // break, a frame of fewer than four bytes, more than 256 bytes), TimingError (a gap
    // over t1.5 and under t3.5), Note (an exception response: the function code with its
    // top bit set), NotChecked (no CRC known: a short frame, or one the record cuts),
    // Partial (the record ends inside the frame or less than t3.5 after it: every byte
    // after the address is then data). A line that falls again at the record's very
    // end (a START too short to read) ends the silence where it falls.
    Frame = 0,
    // Activity before the first t3.5 of idle (the record began inside a frame). Partial.
    Fragment = 1,
};

constexpr double FixedTimingAbove = 19200.0;          // Bd: above it t1.5 and t3.5 are fixed
constexpr double InterCharacter = 750e-6, InterFrame = 1750e-6; // s, above 19200 Bd
constexpr unsigned MaximumFrame = 256;                // bytes, address and CRC included
constexpr double ClockToleranceMax = 0.05;            // ModbusOptions::clockTolerance at most

// One byte into the CRC-16/MODBUS register (start from 0xFFFF).
uint16_t crc16(uint16_t crc, uint8_t byte);
// The public function code names of the MODBUS Application Protocol Specification
// (section 6), "" for others.
const char *functionName(unsigned code);
} // namespace modbus

// line: idle high. dt: s per sample.
void decodeModbus(const Line &line, double dt, const ModbusOptions &o, Result &out);
Text modbusText(const Result &r, const Event &e);

} // namespace dec
