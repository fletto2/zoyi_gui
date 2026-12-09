#pragma once

// Protocol decoding on the PC, from the meter's raw record (WAV:DATA? with
// WAV:POIN 0: one point per sample). Plain C++17, no Qt: the decoders are
// unit-tested on their own (make -f Makefile.linux test).
//
// Pipeline: volts -> digitize() -> Line (a level and its edges, in sample
// indices) -> a protocol decoder -> Result (any number of events).
// Times are sample indices so a decoder never rounds a time twice; the UI
// turns them into seconds with Result::timeOf().
//
// This header is protocol-neutral. Each protocol has its own pair,
// core/decode_<protocol>.h/.cpp: its options, its event kinds (Event::kind
// means something per protocol), its decode function and its text function.
// core/decoders.h includes them all.

#include <cstdint>
#include <string>
#include <vector>

namespace dec {

// One transition: from sample `at` on, the line is `high`.
struct Edge {
    int64_t at = 0;
    bool high = false;
};

// A digitized channel: its level at sample 0 and every transition after it.
// Edges are strictly increasing in `at` and alternate in level.
struct Line {
    bool initial = true;
    std::vector<Edge> edges;
    int64_t samples = 0; // record length
    bool levelAt(int64_t i) const; // level of sample i (binary search)
    // Index of the first edge at or after sample i (edges.size() if none).
    size_t edgeAtOrAfter(int64_t i) const;
};

// Schmitt trigger: a sample at or above threshold + hysteresis/2 is high, at
// or below threshold - hysteresis/2 is low, anything between keeps the last
// level. The first sample decides `initial` against the bare threshold.
// invert swaps the logical levels (an idle-low line read as idle-high).
Line digitize(const float *volts, size_t count, float threshold, float hysteresis, bool invert = false);

// The low and high levels of a logic signal, for an automatic threshold
// (their middle) and hysteresis (a share of hi - lo). Each is the median of
// the points on its side of the middle of the record's range, so it is the
// level the line rests at however rarely it goes there (one short burst in a
// long idle record) and ringing or slow edges do not move it. The range
// leaves out count / 100000 points at each end: lone spikes.
// A flat record gives lo == hi; an empty one 0, 0.
void levels(const float *volts, size_t count, float &lo, float &hi);

// a - b, point by point (a differential pair on two channels: RS-485, CAN).
std::vector<float> difference(const float *a, const float *b, size_t count);

// Flags common to all protocols. A protocol uses those that apply.
enum Flag : uint16_t {
    ParityError = 1 << 0,  // a parity bit does not match
    FramingError = 1 << 1, // a stop bit read low; a byte cut by a START/STOP; a malformed field
    Nack = 1 << 2,         // a negative acknowledge (I2C 9th bit high, CAN no ACK)
    Partial = 1 << 3,      // cut by the record's start or end, or fewer bits than a word
    Ambiguous = 1 << 4,    // two lines changed on the same sample, or the start is not known
    Glitch = 1 << 5,       // a pulse too short to be a bit
    CheckError = 1 << 6,   // CRC or checksum does not match (Event::check vs checkCalc)
    StuffError = 1 << 7,   // CAN: six equal bits in a row
    TimingError = 1 << 8,  // a pulse or gap outside the protocol's timing limits
    NoResponse = 1 << 9,   // no answer where one was due (1-Wire presence, MDIO turnaround)
    Note = 1 << 10,        // worth a look, not an error (I2C general call, an exception response)
    NotChecked = 1 << 11,  // the check could not be done (the frame is cut)
    EndNack = 1 << 12,     // I2C: the master's NACK after a byte it read: the normal end of a read
};
constexpr uint16_t ErrorFlags = ParityError | FramingError | Nack | Glitch | CheckError | StuffError |
                                TimingError | NoResponse;

struct Event {
    int64_t start = 0;    // first sample of the event
    int64_t end = 0;      // sample after its last one
    uint8_t kind = 0;     // per protocol: see its header
    uint8_t bits = 8;     // width of value
    uint16_t flags = 0;
    uint32_t value = 0;   // the main number: a byte, an address, an ID
    uint32_t aux = 0;     // a second number, per protocol
    uint32_t check = 0;   // received CRC or checksum, when the protocol has one
    uint32_t checkCalc = 0; // ... and the one computed from the data
    uint32_t data = 0;    // payload: Result::bytes[data, data + count)
    uint32_t count = 0;
};

struct Result;

// What the table and the waveform show for one event.
struct Text {
    std::string type;  // table "Type" column: "Data", "Address", "Frame"
    std::string data;  // table "Data" column: "0x41 'A'", "ID 0x123 [3] 01 02 03"
    std::string label; // short waveform label: "41", "W 50", "123"
};

struct Result {
    std::string protocol;          // "UART", "I2C", "CAN", ...
    double t0 = 0.0;               // time of sample 0, s (trigger-relative)
    double dt = 0.0;               // s between samples
    std::vector<Event> events;
    std::vector<uint8_t> bytes;    // payload pool, see Event::data
    std::vector<std::string> notes; // record-wide warnings (sample rate too low, ...)
    Text (*text)(const Result &, const Event &) = nullptr; // set by the decoder
    double timeOf(int64_t sample) const { return t0 + double(sample) * dt; }
    const uint8_t *payload(const Event &e) const { return e.count ? bytes.data() + e.data : nullptr; }
    // Appends bytes to the pool and points e at them.
    void setPayload(Event &e, const uint8_t *p, size_t n);
    Text textOf(const Event &e) const;
};

// Helpers for text functions.
std::string flagText(uint16_t flags); // "parity framing CRC ..."
std::string hex(uint32_t value, int bits); // "0x41", "0x1A5", "0x0123"
std::string hexBytes(const uint8_t *p, size_t n, size_t max = 64); // "01 02 03"
std::string asciiOf(uint32_t value);  // "'A'" for printable, else ""

// A note about too few samples per bit: "3.5 samples per bit: ...".
// Returns false when decoding is pointless (under `minimum`).
bool checkRate(double samplesPerBit, double wanted, double minimum, Result &out);

} // namespace dec
