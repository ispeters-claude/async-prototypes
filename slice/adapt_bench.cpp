// What adapting a C++26 sender costs: the same work behind a `function`
// twice, composed from this protocol's algorithms and from stdexec's through
// adapt(), and at a root without a `function`. Both are in this translation
// unit, so they're compiled under the same conditions.
//
//   adapt_bench            check the outcomes; with SLICE_COUNT, print moves,
//                          frame storage and heap allocations
//   adapt_bench NAME N     run scenario NAME N times (for Callgrind)
#include "adapt.hpp"
#include "scenarios.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace scn;

namespace {

using int_sigs = completion_signatures<set_value_t(int)>;
using int_fn   = function<int_sigs>;

struct src {
    // str value() const { co_return co_await then(just(str("value-g")), id); }
    generic_fn native() const {
        return generic_fn(*this, [](const src&) noexcept {
            return then(just(str("value-g")), [](str v) noexcept { return v; });
        });
    }
    generic_fn adapted() const {
        return generic_fn(*this, [](const src&) noexcept {
            return adapt(stdexec::then(stdexec::just(str("value-g")),
                                       [](str v) noexcept { return v; }));
        });
    }
    int_fn native_int() const {
        return int_fn(*this, [](const src&) noexcept {
            return then(just(6), [](int v) noexcept { return v + 1; });
        });
    }
    int_fn adapted_int() const {
        return int_fn(*this, [](const src&) noexcept {
            return adapt(
                stdexec::then(stdexec::just(6), [](int v) noexcept { return v + 1; }));
        });
    }
};

volatile int sink;
src          g_src;

#define ADAPT_SCENARIOS(X)                                                       \
    X(fn_native, "value-g", g_src.native())                                      \
    X(fn_adapted, "value-g", g_src.adapted())                                    \
    X(fn_native_int, "7", g_src.native_int())                                    \
    X(fn_adapted_int, "7", g_src.adapted_int())                                  \
    X(root_native_int, "7", then(just(6), [](int v) noexcept { return v + 1; })) \
    X(root_adapted_int,                                                          \
      "7",                                                                       \
      adapt(stdexec::then(stdexec::just(6), [](int v) noexcept { return v + 1; })))

#define X(name, expect, expr)                               \
    [[gnu::noinline]] void name() {                         \
        run_slice(expr, [](auto& st) { sink = st.which; }); \
    }
ADAPT_SCENARIOS(X)
#undef X

} // namespace

#ifdef SLICE_COUNT
static long g_heap = 0;
void*       operator new(std::size_t n) {
    ++g_heap;
    if (void* p = std::malloc(n ? n : 1)) {
        return p;
    }
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
#endif

int main(int argc, char** argv) {
    if (argc == 3) {
        long n = std::atol(argv[2]);
#define X(name, expect, expr)               \
    if (std::strcmp(argv[1], #name) == 0) { \
        for (long i = 0; i < n; ++i) {      \
            name();                         \
        }                                   \
        return 0;                           \
    }
        ADAPT_SCENARIOS(X)
#undef X
        return 2;
    }
    int failed = 0;
#define X(name, expect, expr)                                                 \
    {                                                                         \
        std::string got = call(expr);                                         \
        bool        ok  = got == expect;                                      \
        failed += !ok;                                                        \
        std::printf("%-18s %-8s %s", #name, got.c_str(), ok ? "ok" : "FAIL"); \
        ADAPT_COUNTS(expr);                                                   \
        std::printf("\n");                                                    \
    }
#ifdef SLICE_COUNT
    #define ADAPT_COUNTS(expr)                                    \
        str::reset();                                             \
        th::g_frame_high = 0;                                     \
        g_heap           = 0;                                     \
        run_slice(expr, [](auto&) {});                            \
        std::printf("   value moves %ld, frames %zu B, heap %ld", \
                    str::val_moves,                               \
                    th::g_frame_high,                             \
                    g_heap)
#else
    #define ADAPT_COUNTS(expr) ((void)0)
#endif
    ADAPT_SCENARIOS(X)
#undef X
    std::printf(failed ? "%d FAILED\n" : "all pass\n", failed);
    return failed ? 1 : 0;
}
