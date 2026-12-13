// How deep the machine stack gets during a call (SLICE_STACK_DEPTH): bytes
// from the caller of the root down to the leaf's lookup, on the way in, and
// down to the deepest resume function, on the way out. One build per mode:
// in EAGER a completion is a nested call, and in the others it returns a
// handle to the root's loop.
#include "scenarios.hpp"

#include <cstdio>

using namespace scn;

namespace {

template <class F>
[[gnu::noinline]] void measure(const char* name, F f) {
    auto base       = reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
    th::g_sp_low_in = th::g_sp_low_out = ~std::uintptr_t(0);
    f();
    auto depth = [&](std::uintptr_t low) { return low == ~std::uintptr_t(0) ? 0L : long(base - low); };
    std::printf("%-22s %8ld %8ld\n", name, depth(th::g_sp_low_in), depth(th::g_sp_low_out));
}

} // namespace

int main() {
    world              w;
    static const char* modes[] = {"EAGER", "ERASED", "TYPED", "VARIANT", "DEFER"};
    std::printf("%s\n%-22s %8s %8s\n", modes[TH_MODE], "call", "in", "out");
#define ASYNC(name, expr) \
    measure(name, [&] { run_slice(expr, [](auto&) {}); })
    ASYNC("pass1", w.chain[0]->fetch(str("k1")));
    ASYNC("pass8", w.chain[7]->fetch(str("k1")));
    ASYNC("pass40", w.chain_deep[39]->fetch(str("k1")));
    ASYNC("pass4, deferred leaf", w.chain_deferred[3]->fetch(str("k1")));
    ASYNC("eager3", eager_of(w).three.fetch(str("k1")));
    measure("sync pass1", [&] { (void)w.ychain[0]->fetch(str("k1")); });
    measure("sync pass8", [&] { (void)w.ychain[7]->fetch(str("k1")); });
    return 0;
}
