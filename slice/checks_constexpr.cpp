// Small programs run inside static_assert: what the deferral protocol's
// constant-evaluation criterion measures. Each runs to completion at compile
// time, through a root, in whichever TH_MODE the build has; the same
// functions run again at run time, so the folding criterion can compare what
// the optimizer makes of them. Receivers are stored: an inlined receiver finds
// its parent by address arithmetic (container_of), which a constant
// expression doesn't allow.
// Everything the protocol's inline functions do may run in a constant
// expression here (handle.hpp, TH_CONSTEXPR_ALL).
#define TH_CONSTEXPR_ALL 1
#include "algos.hpp"

#include <cstdio>

namespace cx {

using namespace th;

template <class Sig, class S>
constexpr int value_of(S&& s) {
    int out = -1;
    run_root(std::forward<S>(s), [&](auto& st) {
        if (st.template has<Sig>()) {
            if constexpr (has_payload<Sig>) {
                out = st.template get<Sig>();
            } else {
                out = 0;
            }
        }
    });
    return out;
}

// A value through a transformation.
constexpr int just_then() {
    return value_of<set_value_t(int)>(then(just(20), [](int x) { return x + 22; }));
}

// Two values in one payload (values<...>), into one.
constexpr int two_values() {
    return value_of<set_value_t(int)>(then(just(40, 2), [](int a, int b) { return a + b; }));
}

// The error path: an error handled into a value.
constexpr int error_handled() {
    return value_of<set_value_t(int)>(upon_error(just_error(41), [](int e) { return e + 1; }));
}

// let_value: the arguments kept while a second operation, connected in
// place, runs.
constexpr int let_second() {
    return value_of<set_value_t(int)>(
        let_value(just(21), [](int& x) { return then(just(x), [](int y) { return 2 * y; }); }));
}

// A loop of known types: the child is restarted until it says it's done.
template <int N>
constexpr int loop() {
    int trips = 0;
    int out   = value_of<set_value_t(int)>(
        then(repeat_until(then(just(), [&] { return ++trips == N; })), [] { return 0; }));
    return out == 0 ? trips : -1;
}

// An erased boundary: the child is run through a function pointer.
constexpr int erased() {
    return value_of<set_value_t(int)>(
        then(erase_boundary(then(just(6), [](int x) { return x * 7; })), [](int x) { return x; }));
}

#if TH_MODE != TH_EAGER // (see CX_NOT_EAGER)
// Several children, joined.
constexpr int joined() {
    return value_of<set_value_t(int)>(
        then(when_all(just(10), just(20), just(12)), [](int a, int b, int c) { return a + b + c; }));
}
#endif

// EAGER can't build these at all, at run time either: running each
// completion at once makes the deduced return types of a loop of typed
// handles, and of a then after when_all, depend on themselves.
#if TH_MODE == TH_EAGER
    #define CX_NOT_EAGER(X, f, v)
#else
    #define CX_NOT_EAGER(X, f, v) X(f, v)
#endif

// The programs: each in a static_assert, and again at run time.
#define CX_PROGRAMS(X)                                                                         \
    X(just_then, 42)                                                                            \
    X(two_values, 42)                                                                           \
    X(error_handled, 42)                                                                        \
    X(let_second, 42)                                                                           \
    CX_NOT_EAGER(X, loop<1000>, 1000)                                                           \
    X(erased, 42)

// At run time only, until what stops them is fixed: when_all's children
// share a stop source, and stdexec's inplace_stop_source can't be
// constructed in a constant expression.
#define CX_RUNTIME_PROGRAMS(X) CX_NOT_EAGER(X, joined, 42)

} // namespace cx

#ifndef CX_ONLY
    #define CX_ASSERT(f, v) static_assert(cx::f() == (v), #f);
CX_PROGRAMS(CX_ASSERT)
#endif

int main() {
    int failed = 0;
#define CX_RUN(f, v)                                                                            \
    if (cx::f() != (v)) {                                                                       \
        std::printf("%s: FAIL\n", #f);                                                         \
        ++failed;                                                                               \
    }
    CX_PROGRAMS(CX_RUN)
    CX_RUNTIME_PROGRAMS(CX_RUN)
    std::printf("constexpr checks: %s\n", failed ? "FAIL" : "all pass");
    return failed ? 1 : 0;
}
