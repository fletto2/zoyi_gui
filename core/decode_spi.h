#pragma once
// SPI on two channels: the clock and one data line (MOSI or MISO).
#include "decode.h"

namespace dec {

struct SpiOptions {
    int mode = 0;            // CPOL = mode >> 1, CPHA = mode & 1
    int bits = 8;            // 4 to 32
    bool msbFirst = true;
    double gap = 0.0;        // s of clock idle that ends a word in progress (frame sync);
                             // 0 = auto: 1.5 periods of the clock in the record
};

namespace spi {
enum Kind : uint8_t {
    Word = 0, // value, bits; flags Partial (fewer clocks than a word), Ambiguous
};
}

void decodeSpi(const Line &clk, const Line &data, double dt, const SpiOptions &o, Result &out);
Text spiText(const Result &r, const Event &e);

} // namespace dec
