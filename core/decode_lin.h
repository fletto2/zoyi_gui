#pragma once
// LIN (LIN 2.2A / ISO 17987) on one line: the bus, idle high (recessive).
// Read the transceiver's RXD pin, or the bus wire against ground with the
// threshold near half of VBAT.
#include "decode.h"

#include <array>

namespace dec {

enum class LinChecksum : uint8_t {
    Classic,  // sum of the data bytes (LIN 1.x)
    Enhanced, // sum of the protected ID and the data bytes (LIN 2.x)
    Auto,     // whichever matches; the text says which
};

struct LinOptions {
    // Configured bit rate. The spec allows 1000 to 20000 bit/s; 50 to 1000000
    // is accepted. It sets the break detection threshold and the bit time of
    // bytes outside a frame; each frame's own bytes (PID and response) are read
    // at the rate measured from its sync byte.
    double baud = 19200.0;
    LinChecksum checksum = LinChecksum::Auto;
    // Data bytes per frame ID (1 to 8; 0 = unknown). Unknown: the response
    // ends at the next break, after 9 bytes, or at the end of the longest
    // frame slot the spec allows (see decode_lin.cpp); its last byte is the
    // checksum. IDs 60 and 61 (diagnostic frames) are 8 by default.
    std::array<uint8_t, 64> dataLength = linDefaultLengths();
    static std::array<uint8_t, 64> linDefaultLengths()
    {
        std::array<uint8_t, 64> a{};
        a[60] = 8;
        a[61] = 8;
        return a;
    }
};

namespace lin {
enum Kind : uint8_t {
    // Dominant (low) for 11 or more bit times at the configured rate (the
    // spec's slave detection threshold). value = its length and aux = the
    // break delimiter's length, both in tenths of a bit at the frame's
    // measured rate. Flags: TimingError (under 13 bits or a delimiter under
    // 1 bit), Partial (cut by the record's start or end: length not known).
    Break = 0,
    // The sync byte. value = the byte read (0x55), aux = the bit rate measured
    // from its falling edges (bit/s). Flags: FramingError (not 0x55 or stop
    // bit low: the frame is then read at the configured rate; also when cut
    // by a break), Note (measured rate more than 14% from the configured
    // one), Partial (cut by the record's end or a break).
    Sync = 1,
    // One frame: from the PID's start bit to the checksum's stop bit (or the
    // PID's, with no response). value = ID (6 bits), aux = PID as received,
    // payload = data bytes, check = received checksum, checkCalc = computed
    // with the model used (linText recomputes both models from the payload to
    // name it). Flags:
    //   ParityError  PID parity bits P0/P1 wrong
    //   CheckError   checksum mismatch (Auto: neither model matches; checkCalc
    //                is then the enhanced sum, or classic for IDs 60/61)
    //   FramingError a stop bit read low; a response shorter than the ID's
    //                configured length (with Partial); a one-byte response
    //   TimingError  the frame took longer than 1.4 x its nominal time
    //   NoResponse   header only: no byte before the next break / slot end
    //   Partial      the record ends inside the frame (with NotChecked). With
    //                an unknown length and a record that ends before the
    //                frame slot does, the frame counts as complete only when
    //                its last byte checks as the checksum: a last frame with
    //                a bad checksum reads Partial|NotChecked, not CheckError.
    //   NotChecked   the checksum could not be checked
    Frame = 2,
    // A byte between a frame's end and the next break (extra bytes after a
    // known-length response, or after the frame slot). value = the byte.
    // Flags: Note, FramingError (stop bit low), Partial. Bytes before the
    // first break are not decoded (byte alignment unknown): a record note.
    Byte = 3,
};
}

// line: idle high. dt: s per sample.
void decodeLin(const Line &line, double dt, const LinOptions &o, Result &out);
Text linText(const Result &r, const Event &e);

} // namespace dec
