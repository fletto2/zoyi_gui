#pragma once
// I2C on two channels: SCL and SDA.
#include "decode.h"

namespace dec {

namespace i2c {
enum Kind : uint8_t {
    Data = 0,    // a data byte; flags Nack, Ambiguous (SDA changed on an SCL rise sample),
                 // FramingError|Partial when cut by START/STOP (bits read so far in value)
    Start = 1,
    Restart = 2, // repeated START
    Stop = 3,
    Address = 4, // value = 7-bit address, aux = 1 for read; flags as Data (cut: the
                 // raw bits read, not yet an address and R/W)
};
}

void decodeI2c(const Line &scl, const Line &sda, double dt, Result &out);
Text i2cText(const Result &r, const Event &e);

} // namespace dec
