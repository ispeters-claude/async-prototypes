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
//   CORO_AWAIT=1   the coroutine awaits just(i) instead of a child task, run
//                  on a run_loop. Both tasks wrap it in affine, with their
//                  default (erased) start scheduler; just has an affine()
//                  member, so it comes back unchanged, and th::task's awaiter
//                  starts it without atomics. (CORO_AWAIT=2: a th::task whose
//                  start scheduler type is inline_scheduler, which wraps
//                  nothing.)
//   CORO_AWAIT=3   the coroutine awaits hidden_inline(i): a sender that completes
//                  inline but whose type doesn't say so, wrapped in affine by
//                  the task. stdexec's task reschedules onto its scheduler
//                  after it; th::task compares the driver's token with the
//                  one its task_scheduler captured, and doesn't.
//   CORO_AWAIT=4   a coroutine whose promise doesn't opt in to resumption
//                  records, resumed directly, awaits hidden_inline(i): every
//                  await is foreign.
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
// Completes inline, with no completion behaviour declared.
struct hidden_inline {
    using sender_concept = ex::sender_t;
    long v;
    template <class Self, class... Env>
    static consteval auto get_completion_signatures() {
        return ex::completion_signatures<ex::set_value_t(long)>();
    }
    template <class R>
    struct op {
        using operation_state_concept = ex::operation_state_t;
        R    r;
        long v;
        void start() & noexcept { ex::set_value(std::move(r), v); }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), v};
    }
};
ex::task<long, env_t> child(long i) { co_return i; }
ex::task<long, env_t> parent(long n) {
    long s = 0;
    for (long i = 0; i < n; ++i) {
    #if CORO_AWAIT == 3
        s += co_await hidden_inline{i};
    #elif CORO_AWAIT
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
// Completes inline with set_value_t(long), but its type doesn't say so.
struct hidden_inline {
    long v;
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t(long)>();
    }
    template <class R>
    struct op {
        R    rcvr;
        long v;
        TH_INLINE auto start() & noexcept {
            construct_payload<set_value_t(long)>(destination_of<R, set_value_t(long)>(rcvr), v);
            return later<set_value_t(long)>(rcvr);
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), v};
    }
};
    #if CORO_AWAIT == 4
// A coroutine whose promise doesn't opt in: every resumption is foreign.
struct plain_coro {
    struct promise_type {
        long       value = 0;
        plain_coro get_return_object() noexcept {
            return plain_coro{std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_always final_suspend() noexcept { return {}; }
        void                return_value(long v) noexcept { value = v; }
        void                unhandled_exception() noexcept { std::terminate(); }
        template <class S>
        auto await_transform(S&& s) noexcept {
            return await_sender(*this, std::forward<S>(s));
        }
    };
    std::coroutine_handle<promise_type> h;
    explicit plain_coro(std::coroutine_handle<promise_type> c) noexcept : h(c) {}
    plain_coro(plain_coro&&) = delete;
    ~plain_coro() { h.destroy(); }
};
plain_coro plain_parent(long n) {
    long s = 0;
    for (long i = 0; i < n; ++i) {
        s += co_await hidden_inline{i};
    }
    co_return s;
}
static long run(long n) {
    plain_coro c = plain_parent(n);
    c.h.resume();
    return c.h.promise().value;
}
    #else
struct inline_env {
    using start_scheduler_type = inline_scheduler;
};
using parent_env = std::conditional_t<CORO_AWAIT == 2, inline_env, default_task_environment>;
task<long, parent_env> parent(long n) {
    long s = 0;
    for (long i = 0; i < n; ++i) {
    #if CORO_AWAIT == 3
        s += co_await hidden_inline{i};
    #else
        s += co_await just(i);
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
    #endif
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
