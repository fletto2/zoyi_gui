#include "check.h"

#include <cstring>
#include <string>

namespace check {
int failed = 0, checks = 0;
namespace {
struct Entry {
    const char *name;
    Fn fn;
};
std::vector<Entry> &registry()
{
    static std::vector<Entry> r;
    return r;
}
} // namespace
Register::Register(const char *name, Fn fn) { registry().push_back({name, fn}); }
} // namespace check

std::vector<float> Signal::sample(double dt, double total, float vHigh, float vLow) const
{
    const double end = total > 0.0 ? total : t;
    std::vector<float> v(size_t(end / dt));
    size_t k = 0;
    for (size_t i = 0; i < v.size(); ++i) {
        const double ti = double(i) * dt;
        while (k + 1 < segs.size() && ti >= segs[k].first)
            ++k;
        v[i] = segs.empty() ? vLow : segs[k].second ? vHigh : vLow;
    }
    return v;
}

dec::Line digital(const Signal &s, double dt, double total)
{
    const auto v = s.sample(dt, total);
    return dec::digitize(v.data(), v.size(), 1.65f, 0.2f);
}

// Usage: decode_test [name-substring]
int main(int argc, char **argv)
{
    const char *only = argc > 1 ? argv[1] : nullptr;
    int run = 0;
    for (const auto &t : check::registry()) {
        if (only && !std::strstr(t.name, only))
            continue;
        const int before = check::failed;
        t.fn();
        ++run;
        std::printf("%s %s\n", check::failed == before ? "PASS" : "FAIL", t.name);
    }
    std::printf("%d tests, %d checks, %d failed\n", run, check::checks, check::failed);
    return check::failed ? 1 : 0;
}
