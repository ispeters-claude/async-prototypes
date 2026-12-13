// Target 7 on nvptx64: device code built with Clang's CUDA support
// (ptx_check.sh). device_entry is a closed typed chain, which must compile
// to no calls at all; device_erased runs an erased boundary on the device's
// trampoline, so its two calls go through registers.
#include "algos.hpp"
using namespace th;
// A closed typed chain: just into two thens, into a root; run on the device.
extern "C" __attribute__((device)) int device_entry(int x) {
    int out = -1;
    run_root(then(then(just(x), [](int v) noexcept { return v + 1; }), [](int v) noexcept { return v * 2; }),
             [&](auto& st) { if (st.template has<set_value_t(int)>()) out = st.template get<set_value_t(int)>(); });
    return out;
}
// An erased boundary: the child runs through a function pointer, on the
// device's trampoline.
extern "C" __attribute__((device)) int device_erased(int x) {
    int out = -1;
    run_root(then(erase_boundary(then(just(x), [](int v) noexcept { return v * 7; })),
                  [](int v) noexcept { return v + 1; }),
             [&](auto& st) { if (st.template has<set_value_t(int)>()) out = st.template get<set_value_t(int)>(); });
    return out;
}
