#pragma once
// A small test harness for the decoder tests. Each test file registers its
// tests with TEST(name) { ... }; tests/check.cpp holds main(). A test binary
// is any set of test files linked with check.cpp and the decoders they use.
#include "core/decode.h"

#include <cstdio>
#include <utility>
#include <vector>

namespace check {
extern int failed, checks;
using Fn = void (*)();
struct Register {
    Register(const char *name, Fn fn);
};
} // namespace check

#define TEST(name)                                                    \
    static void name();                                               \
    static check::Register register_##name(#name, name);              \
    static void name()

#define CHECK(cond)                                                                        \
    do {                                                                                   \
        ++check::checks;                                                                   \
        if (!(cond)) {                                                                     \
            ++check::failed;                                                               \
            std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
        }                                                                                  \
    } while (0)
#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        ++check::checks;                                                                   \
        const long long va = (long long)(a), vb = (long long)(b);                          \
        if (va != vb) {                                                                    \
            ++check::failed;                                                               \
            std::printf("  FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, \
                        #b, va, vb);                                                       \
        }                                                                                  \
    } while (0)

// A logic signal as levels held for durations (seconds), then sampled at 1/dt,
// so bit times need not be whole numbers of samples, as on the meter.
struct Signal {
    std::vector<std::pair<double, bool>> segs; // (end time, level)
    double t = 0.0;
    void hold(bool level, double seconds)
    {
        t += seconds;
        segs.push_back({t, level});
    }
    // vLow/vHigh: the volts of the two levels.
    std::vector<float> sample(double dt, double total = -1.0, float vHigh = 3.3f, float vLow = 0.0f) const;
};

// The signal sampled and digitized at 1.65 V with 0.2 V of hysteresis.
dec::Line digital(const Signal &s, double dt, double total = -1.0);
