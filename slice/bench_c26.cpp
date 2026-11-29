// The C++26 baselines' scenarios (c26_scenarios.hpp), for bench.cpp's table.
// They're in their own translation unit so that the slice's scenarios
// compile as they did before the baselines existed.
#include "bench.hpp"
#include "c26_scenarios.hpp"

using namespace scn26;

namespace {

world26* g_world = nullptr;

template <class Make>
TH_INLINE void bench_c26(Make make) {
    int which = -1;
    run_root(make, nullptr, &which);
    sink = which;
}
template <class T>
TH_INLINE void bench_sync(T&& r) {
    if constexpr (requires { bool(r); }) {
        sink = bool(r);
    } else {
        sink = int(r.size());
    }
}
#define BENCH_C(expr) bench_c26([&]([[maybe_unused]] th::strand* sp) { return expr; })
#define BENCH_S(expr) bench_sync(expr)

#define X(name, expect, kind, expr)          \
    [[gnu::noinline]] void name() {          \
        [[maybe_unused]] world26& w = *g_world; \
        BENCH_##kind(expr);                  \
    }
C26_SCENARIOS(X)
#undef X

} // namespace

#define X(name, expect, kind, expr) {#name, &name},
extern const bench_entry c26_entries[] = {C26_SCENARIOS(X)};
#undef X
extern const std::size_t c26_entry_count = sizeof c26_entries / sizeof c26_entries[0];

void c26_setup() {
    static world26 w;
    g_world = &w;
}
