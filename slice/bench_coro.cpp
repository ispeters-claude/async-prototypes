// Task awaits task: one coroutine awaiting n inline-completing child tasks.
// Counted whole under Callgrind (cg_coro.sh takes the difference between n
// and 3n), so a figure is one child: create, start, complete, resume.
//
//   CORO_SYM=1     the C++26-style baseline, sym_task (symmetric transfer
//                  both ways, no protocol)
//   CORO_STD=1     stdexec's std::execution::task, run by sync_wait, its
//                  start scheduler inline_scheduler; CORO_STD=2, the default
//                  (task_scheduler, type-erased, over sync_wait's run_loop)
//   otherwise      th::task in DEFER, with CORO_S1 and CORO_S2
//
//   CORO_AWAIT=1   the coroutine awaits just(i) instead of a child task:
//                  affinely, as std::execution::task does; th::task through
//                  affine(just(i), sch), run on a run_loop (CORO_AWAIT=2:
//                  just(i) itself, not affinely)
//
//   bench_coro <n>
#include <cstdio>
#include <cstdlib>

#if CORO_STD
    #include <stdexec/execution.hpp>
namespace ex = stdexec;
struct inline_env {
    using start_scheduler_type = ex::inline_scheduler;
};
using env_t = std::conditional_t<CORO_STD == 1, inline_env, ex::env<>>;
ex::task<long, env_t> child(long i) { co_return i; }
ex::task<long, env_t> parent(long n) {
    long s = 0;
    for (long i = 0; i < n; ++i) {
    #if CORO_AWAIT
        s += co_await ex::just(i);
    #else
        s += co_await child(i);
    #endif
    }
    co_return s;
}
static long run(long n) {
    auto [v] = *ex::sync_wait(parent(n));
    return v;
}
#elif CORO_SYM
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
#elif CORO_AWAIT
    #include "coro.hpp"
    #include "sched.hpp"
using namespace th;
queue_scheduler g_sch;
task<long>      parent(long n) {
    long s = 0;
    for (long i = 0; i < n; ++i) {
    #if CORO_AWAIT == 2
        s += co_await just(i);
    #else
        s += co_await affine(just(i), g_sch);
    #endif
    }
    co_return s;
}
static long run(long n) {
    run_loop loop;
    g_sch     = loop.get_scheduler();
    long r    = 0;
    auto s    = then(starts_on(g_sch, parent(n)), [&](long v) noexcept {
        r = v;
        loop.finish();
    });
    using S    = decltype(s);
    using sigs = completions_of_t<S, root_env_t<never_stop_token>>;
    root_state<sigs> st;
    auto             op = th::connect(std::move(s), root_rcvr<sigs>{&st});
    th::run(th::start(op));
    loop.run();
    return r;
}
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
