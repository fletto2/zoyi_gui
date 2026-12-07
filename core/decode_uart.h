#pragma once
// UART (TTL), and RS-232 / RS-485 receiver lines (the panel digitizes those
// with the right threshold, polarity or CH1 - CH2 first).
#include "decode.h"

namespace dec {

enum class Parity : uint8_t { None, Even, Odd, Mark, Space };

struct UartOptions {
    double baud = 115200.0;
    int dataBits = 8;        // 5 to 9
    Parity parity = Parity::None;
    double stopBits = 1.0;   // 1, 1.5 or 2
    bool msbFirst = false;
};

namespace uart {
enum Kind : uint8_t {
    Data = 0,  // one character: value, bits; flags ParityError, FramingError, Partial
    Break = 1, // the line held low longer than a whole character
};
}

// line: idle high (invert idle-low lines when digitizing). dt: s per sample.
void decodeUart(const Line &line, double dt, const UartOptions &o, Result &out);
Text uartText(const Result &r, const Event &e);

} // namespace dec
