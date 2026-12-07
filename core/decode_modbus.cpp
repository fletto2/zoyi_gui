// Modbus RTU: decodeUart reads the characters, this groups them into frames
// by the silent intervals between them and checks each frame's CRC.
//
// The CRC's two bytes are known only once a frame ends: a silent interval of
// t3.5 ends it, so its last two bytes are the CRC. When the record ends
// first, no byte is known to be the CRC and every byte after the address is
// data (Partial, NotChecked).
#include "decode_modbus.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace dec {

namespace modbus {

uint16_t crc16(uint16_t crc, uint8_t byte)
{
    crc ^= byte;
    for (unsigned i = 0; i < 8; ++i)
        crc = uint16_t(crc & 1u ? (crc >> 1) ^ 0xA001u : crc >> 1);
    return crc;
}

const char *functionName(unsigned code)
{
    switch (code) {
    case 0x01: return "Read Coils";
    case 0x02: return "Read Discrete Inputs";
    case 0x03: return "Read Holding Registers";
    case 0x04: return "Read Input Registers";
    case 0x05: return "Write Single Coil";
    case 0x06: return "Write Single Register";
    case 0x07: return "Read Exception Status";
    case 0x08: return "Diagnostics";
    case 0x0B: return "Get Comm Event Counter";
    case 0x0C: return "Get Comm Event Log";
    case 0x0F: return "Write Multiple Coils";
    case 0x10: return "Write Multiple Registers";
    case 0x11: return "Report Slave ID";
    case 0x14: return "Read File Record";
    case 0x15: return "Write File Record";
    case 0x16: return "Mask Write Register";
    case 0x17: return "Read/Write Registers";
    case 0x18: return "Read FIFO Queue";
    default: return "";
    }
}

} // namespace modbus

namespace {
// One sample of tolerance on both gaps: an edge is known to a sample.
bool atLeast(double samples, double limit) { return samples + 1.0 >= limit; }
} // namespace

void decodeModbus(const Line &line, double dt, const ModbusOptions &o, Result &out)
{
    out.protocol = "Modbus RTU";
    out.dt = dt;
    out.text = modbusText;
    if (!(dt > 0.0) || !(o.baud > 0.0) || line.samples <= 0)
        return;
    UartOptions u;
    u.baud = o.baud;
    u.dataBits = 8;
    u.parity = o.parity;
    u.stopBits = o.stopBits;
    Result chars; // decodeUart sets its own protocol and text: a Result of its own
    decodeUart(line, dt, u, chars);
    out.notes.insert(out.notes.end(), chars.notes.begin(), chars.notes.end());
    const double spb = 1.0 / (o.baud * dt); // samples per bit
    if (spb < 2.0)                          // decodeUart's own minimum: nothing was decoded
        return;

    const int64_t samples = line.samples;
    const int pbits = o.parity == Parity::None ? 0 : 1;
    const double stops = o.stopBits < 1.0 ? 1.0 : o.stopBits;
    const double charLen = (1.0 + 8 + pbits + stops) * spb; // samples a character
    double t15, t35;
    if (o.baud > modbus::FixedTimingAbove) {
        t15 = double(std::llround(modbus::InterCharacter / dt));
        t35 = double(std::llround(modbus::InterFrame / dt));
    } else {
        t15 = double(std::llround(1.5 * charLen));
        t35 = double(std::llround(3.5 * charLen));
    }

    enum class State { Hunt, Idle, Frame } state = State::Hunt;
    // At space when the record begins: inside something.
    bool fragment = !line.initial;
    int64_t fragmentFirst = 0;
    Event frame;
    std::vector<uint8_t> bytes; // every byte of the open frame, the address first
    double lastEnd = 0.0;       // nominal end of the frame's last character
    int64_t lastEndSample = 0;  // ... as its event end
    bool cut = false;           // the record ends inside a character or a break

    auto pushFragment = [&](int64_t end) {
        if (fragment && fragmentFirst < end) {
            Event e;
            e.kind = modbus::Fragment;
            e.start = fragmentFirst;
            e.end = end;
            e.bits = 0;
            e.flags = Partial;
            out.events.push_back(e);
        }
        fragment = false;
    };
    // complete: a silent interval ended the frame, so its last two bytes are the CRC.
    auto close = [&](bool complete, int64_t limit) {
        if (state != State::Frame)
            return;
        state = State::Idle;
        const size_t count = bytes.size();
        if (!count)
            return;
        Event e = frame;
        e.aux = uint32_t(std::min<size_t>(count, UINT32_MAX));
        size_t dataEnd = count; // the PDU is bytes [1, dataEnd)
        if (count > modbus::MaximumFrame)
            e.flags |= FramingError;
        if (complete && count >= 4) {
            uint16_t crc = 0xFFFF;
            for (size_t i = 0; i + 2 < count; ++i)
                crc = modbus::crc16(crc, bytes[i]);
            const uint16_t received = uint16_t(bytes[count - 2] | bytes[count - 1] << 8); // the low byte first
            e.check = received;
            e.checkCalc = crc;
            if (received != crc)
                e.flags |= CheckError;
            if (bytes[1] & 0x80u)
                e.flags |= Note; // an exception response
            dataEnd = count - 2;
        } else {
            e.flags |= NotChecked;
            e.flags |= complete ? uint16_t(FramingError) : uint16_t(Partial);
        }
        const size_t n = std::min<size_t>(dataEnd - 1, modbus::MaximumFrame - 3);
        if (n)
            out.setPayload(e, bytes.data() + 1, n);
        e.end = std::min(lastEndSample, limit);
        out.events.push_back(e);
    };

    const auto &edges = line.edges;
    for (const Event &c : chars.events) {
        if (c.kind == uart::Break) {
            if (state == State::Frame) {
                if (atLeast(double(c.start) - lastEnd, t35)) {
                    close(true, c.start);
                } else {
                    frame.flags |= FramingError;
                    lastEnd = double(c.end);
                    lastEndSample = c.end;
                }
            } else if (state == State::Hunt && !fragment) {
                fragment = true;
                fragmentFirst = c.start;
            }
            if (c.flags & Partial)
                cut = state == State::Frame;
            continue;
        }
        if (state == State::Hunt) {
            // Idle before this START: since the line last rose, or since sample 0.
            const size_t k = line.edgeAtOrAfter(c.start);
            const int64_t rise = k ? edges[k - 1].at : 0;
            if (!atLeast(double(c.start - rise), t35)) { // not known to be a frame's first START
                if (!fragment) {
                    fragment = true;
                    fragmentFirst = c.start;
                }
                if (c.flags & Partial)
                    break;
                continue;
            }
            pushFragment(rise);
            state = State::Idle;
        }
        if (state == State::Frame) {
            const double gap = double(c.start) - lastEnd;
            if (atLeast(gap, t35))
                close(true, c.start);
            else if (gap > t15 + 1.0)
                frame.flags |= TimingError;
        }
        if (c.flags & Partial) { // the record ends inside this character: no byte
            cut = state == State::Frame;
            break;
        }
        if (state == State::Idle) {
            state = State::Frame;
            frame = Event();
            frame.kind = modbus::Frame;
            frame.start = c.start;
            frame.bits = 8;
            frame.value = c.value & 0xFFu; // the address
            bytes.clear();
        }
        bytes.push_back(uint8_t(c.value));
        frame.flags |= c.flags & (ParityError | FramingError);
        if (stops > 1.0) { // decodeUart reads the first stop bit only: the later one here
            const int64_t at = std::llround(double(c.start) - 0.5 + (2.0 + 8 + pbits + (stops - 1.0) / 2.0) * spb);
            if (at < samples && !line.levelAt(at))
                frame.flags |= FramingError;
        }
        lastEnd = double(c.start) + charLen;
        lastEndSample = c.end;
    }

    if (state == State::Frame) {
        if (cut) {
            lastEndSample = samples;
            close(false, samples);
        } else {
            const bool silent = line.levelAt(samples - 1) && atLeast(double(samples) - lastEnd, t35);
            close(silent, samples);
        }
    } else if (state == State::Hunt) {
        pushFragment(samples);
    }
}

Text modbusText(const Result &r, const Event &e)
{
    if (e.kind == modbus::Fragment)
        return {"Fragment", "before the first 3.5 characters of idle", ".."};
    char buf[64];
    std::string data;
    if (e.value) {
        std::snprintf(buf, sizeof buf, "addr %u", unsigned(e.value));
        data = buf;
    } else {
        data = "broadcast";
    }
    char label[16];
    std::snprintf(label, sizeof label, "%02X", unsigned(e.value));
    if (const uint8_t *p = r.payload(e)) {
        const unsigned function = p[0];
        std::snprintf(buf, sizeof buf, " fn %02X", function & 0x7Fu);
        data += buf;
        if (!(function & 0x80u)) {
            const char *name = modbus::functionName(function);
            if (*name)
                data += std::string(" ") + name;
        } else if (e.count > 1) {
            std::snprintf(buf, sizeof buf, " exception %02X", unsigned(p[1]));
            data += buf;
        } else {
            data += " exception";
        }
        data += "  " + hexBytes(p, e.count);
        std::snprintf(label, sizeof label, "%02X F%02X", unsigned(e.value), function);
    }
    if (e.flags & NotChecked) {
        data += "  CRC not received";
    } else {
        std::snprintf(buf, sizeof buf, "  CRC rx %04X calc %04X", unsigned(e.check), unsigned(e.checkCalc));
        data += buf;
    }
    return {(e.flags & Note) ? "Exception" : "Frame", data, label};
}

} // namespace dec
