// Task awaits task: one coroutine awaiting n inline-completing child tasks.
// Counted whole under Callgrind (cg_coro.sh takes the difference between n
// and 3n), so a figure is one child: create, start, complete, resume.
//
//   CORO_SYM=1     the C++26-style baseline, sym_task (symmetric transfer
//                  both ways, no protocol)
//   otherwise      th::task in DEFER, with CORO_S1 and CORO_S2
//
//   bench_coro <n>
#include <cstdio>
#include <cstdlib>

#if CORO_SYM
    #include "coro.hpp"
using namespace th;
sym_task<long> child(long i) { co_return i; }
sym_task<long> parent(long n) {
    long s = 0;
    for (long i = 0; i < n; ++i) {
        s += co_await child(i);
    }
    co_return s;
}
static long run(long n) { return parent(n).run(); }
#else
    #include "coro.hpp"
using namespace th;
task<long> child(long i) { co_return i; }
task<long> parent(long n) {
    long s = 0;
    for (long i = 0; i < n; ++i) {
        s += co_await child(i);
    }
    co_return s;
}
static long run(long n) {
    using S    = task<long>;
    using sigs = completions_of_t<S, root_env_t<never_stop_token>>;
    root_state<sigs> st;
    auto             op = th::connect(parent(n), root_rcvr<sigs>{&st});
    th::run(th::start(op));
    return st.template get<set_value_t(long)>();
}
#endif

int main(int argc, char** argv) {
    long n = argc > 1 ? std::atol(argv[1]) : 1000;
    return run(n) == n * (n - 1) / 2 ? 0 : 1;
}
