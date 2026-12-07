#pragma once
// CAN (Classical CAN 2.0A/B) and ISO CAN FD (ISO 11898-1:2015) on one line:
// the logical bus level, recessive = high (a transceiver's RXD, or
// CANH - CANL digitized with invert = true). Classical and FD frames are told
// apart by the FDF bit, so one decoder reads both on the same bus.
#include "decode.h"

namespace dec {

// The sample points need not be the bus's own: the bit clock follows the
// edges, and where an FD frame switches its bit rate is found from the frame
// (decode_can.cpp). Spikes shorter than half a data bit are ignored.
struct CanOptions {
    double bitrate = 500000.0;      // nominal (arbitration) bit/s
    int samplePoint = 875;          // nominal sample point, per mille of the bit (500 to 950)
    double dataBitrate = 2000000.0; // FD data phase bit/s (used after BRS)
    int dataSamplePoint = 750;      // data sample point, per mille (500 to 950)
};

namespace can {
enum Kind : uint8_t {
    // A data or remote frame, from SOF to the end of EOF (or to where it was
    // cut). value = ID (bits = 11 base, 29 extended = base << 18 | extension;
    // bits = 0 when the record or an error cut the ID). aux: see below.
    // Payload = the data bytes received in full (Result::payload).
    // check = CRC received, checkCalc = CRC computed (15, 17 or 21 bits; FD
    // CRCs cover the dynamic stuff bits and the stuff count, ISO 11898-1).
    // flags: CheckError (CRC or FD stuff count mismatch), StuffError (six
    // equal bits where dynamic stuffing applies), FramingError (a form error:
    // the CRC or ACK delimiter or an EOF bit read dominant, an FD fixed stuff
    // bit equal to the bit before it, the FD reserved bit after FDF read
    // recessive), Nack (ACK slot recessive: no node acknowledged; when the
    // transmitter's error flag follows from the ACK delimiter on, the frame
    // ends at the ACK slot and the flag is an ErrorFrame event, with no form
    // error on the frame),
    // Partial (cut by the record end), NotChecked (the CRC was not received
    // in full, or the FD data phase is under-sampled).
    Frame = 0,
    // An error flag: 6 or more dominant bits outside a frame (several nodes'
    // flags overlap, so up to 12). value = its length in nominal bits; end =
    // where the bus goes recessive again. flags Partial if cut.
    ErrorFrame = 1,
    // An overload flag: 6 or more dominant bits starting in the first two
    // bits of intermission (or the last EOF bit) after a frame. value as above.
    Overload = 2,
};

// Frame aux bitfield.
enum Aux : uint32_t {
    AuxDlcMask = 0x0F,     // bits 0-3: DLC as sent (FD 9-15 = 12,16,20,24,32,48,64 bytes)
    AuxRtr = 1u << 4,      // classical remote frame (RTR recessive)
    AuxIde = 1u << 5,      // extended (29-bit) ID
    AuxFdf = 1u << 6,      // FD frame
    AuxBrs = 1u << 7,      // FD: bit rate switched for the data phase
    AuxEsi = 1u << 8,      // FD: transmitter is error passive
    AuxDlcValid = 1u << 9, // the control field (DLC) was received in full
    AuxCrc17 = 1u << 10,   // FD CRC is 17 bits (else 21; classical: 15, neither bit)
    AuxCrc21 = 1u << 11,
    AuxStuffShift = 12,    // bits 12-14: FD stuff count received (Gray decoded)
    AuxStuffParity = 1u << 15, // FD: the stuff count parity bit is wrong
    AuxStuffCalcShift = 16,    // bits 16-18: dynamic stuff bits counted, mod 8
    AuxStuffValid = 1u << 19,  // bits 12-18 hold a received stuff count
};
} // namespace can

// Bytes in the data field for a DLC (classical: 0-8, 9-15 = 8).
int canDataLength(int dlc, bool fd);

// dt: s per sample.
void decodeCan(const Line &line, double dt, const CanOptions &o, Result &out);
Text canText(const Result &r, const Event &e);

} // namespace dec
