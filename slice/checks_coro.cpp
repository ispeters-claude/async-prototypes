// Coroutines under the deferral protocol: results, and machine-stack depth
// by N for a task awaiting an inline sender and a task awaiting tasks (the
// coroutine round trip), driven by the protocol and resumed foreignly; and
// awaits of senders that complete on a pool's thread, racing the awaiter's
// suspension, with and without work left over (run under ThreadSanitizer
// too). DEFER only; CORO_S1 and CORO_S2 select symmetric transfer.
#include "coro.hpp"
#include "sched.hpp"

#include <atomic>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>

namespace {
std::uintptr_t g_top = 0, g_low = ~std::uintptr_t(0);
[[gnu::noinline]] void touch() noexcept {
    char c;
    auto a = reinterpret_cast<std::uintptr_t>(&c);
    if (a < g_low) {
        g_low = a;
    }
}
[[gnu::noinline]] void mark_top() noexcept {
    char c;
    g_top = reinterpret_cast<std::uintptr_t>(&c);
    g_low = g_top;
}
long depth() noexcept { return long(g_top - g_low); }
} // namespace

using namespace th;

template <class S>
struct root_task {
    using sigs = completions_of_t<S, root_env_t<never_stop_token>>;
    using op_t = connect_result_t<S, root_rcvr<sigs>>;
    root_state<sigs> st;
    slot<op_t>       op;
    explicit root_task(S s) {
        op.emplace_from([&] { return th::connect(std::move(s), root_rcvr<sigs>{&st}); });
    }
    root_task(root_task&&) = delete;
    void start() noexcept { th::run(th::start(*op)); }
};

// Completes inline with its value, noting where the stack is.
struct value_leaf {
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
            touch();
            construct_payload<set_value_t(long)>(destination_of<R, set_value_t(long)>(rcvr), v);
            return later<set_value_t(long)>(rcvr);
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), v};
    }
};

// Completes with its value on a pool's thread; if leftover, its start also
// leaves the driver some work of its own, which counts itself.
std::atomic<long> g_leftovers{0};
struct pool_leaf {
    thread_pool* pool;
    long         v;
    bool         leftover;
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t(long)>();
    }
    template <class R>
    struct op : work_item {
        R            rcvr;
        long         v;
        bool         leftover;
        thread_pool* pool;
        op(R r, long x, bool l, thread_pool* p) noexcept
            : rcvr(std::move(r)), v(x), leftover(l), pool(p) {}
        op(op&&) = delete;

        static erased_handle count(TH_ERASED_PARAMS()) noexcept {
            g_leftovers.fetch_add(1, std::memory_order_relaxed);
            return {};
        }
        erased_handle start() & noexcept {
            construct_payload<set_value_t(long)>(destination_of<R, set_value_t(long)>(rcvr), v);
            this->work = later<set_value_t(long)>(rcvr);
            bool l     = leftover; // *this may be gone once pushed
            pool->get_scheduler().queue->push(this);
            return l ? erased_handle(&count, nullptr) : erased_handle{};
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return op<R>(std::move(r), v, leftover, pool);
    }
};

task<long> sum_pool(thread_pool* pool, long n, bool leftover) {
    long s = 0;
    for (long i = 0; i < n; ++i) {
        s += co_await pool_leaf{pool, i, leftover};
    }
    co_return s;
}

task<long> sum_senders(long n) {
    long s = 0;
    for (long i = 0; i < n; ++i) {
        s += co_await value_leaf{i};
    }
    co_return s;
}

task<long> child(long i) {
    touch();
    co_return i;
}
task<long> sum_tasks(long n) {
    long s = 0;
    for (long i = 0; i < n; ++i) {
        s += co_await child(i);
    }
    co_return s;
}

task<long> thrower() {
    throw std::runtime_error("thrown");
    co_return 0;
}
task<long> catcher() {
    try {
        co_await thrower();
    } catch (const std::runtime_error&) {
        co_return 1;
    }
    co_return 0;
}
task<long> stops() {
    co_await just_stopped();
    co_return 0;
}

template <class S>
static bool check_value(const char* what, S s, long want, bool report_depth) {
    mark_top();
    root_task<S> t(std::move(s));
    t.start();
    bool ok = t.st.template has<set_value_t(long)>() &&
              t.st.template get<set_value_t(long)>() == want;
    if (report_depth) {
        std::printf("%-34s stack %6ld B: %s\n", what, depth(), ok ? "ok" : "FAIL");
    } else {
        std::printf("%-34s %s\n", what, ok ? "ok" : "FAIL");
    }
    return ok;
}

// The first resumption is foreign: resumed directly, with no record, so the
// first co_await transfers to the awaiter's frame, which starts its sender on
// a local trampoline; the completion resumes the coroutine with a record, so
// every later await is flat.
static bool check_foreign(long n) {
    using S = task<long>;
    mark_top();
    root_task<S> t(sum_senders(n));
    (*t.op).h.resume(); // not through operation_handle<coroutine_handle<P>>
    bool ok = t.st.template has<set_value_t(long)>() &&
              t.st.template get<set_value_t(long)>() == n * (n - 1) / 2;
    std::printf("foreign start, %7ld awaits     stack %6ld B: %s\n", n, depth(), ok ? "ok" : "FAIL");
    return ok;
}

// A coroutine whose promise doesn't opt in to resumption records: every
// resumption is foreign, so every await that isn't inline by its type goes
// through the awaiter's frame, and an inline completion resumes the
// coroutine by a call from the frame's trampoline. That nests: the stack
// grows with each await (Ian's 2026-12-13 analysis, measured).
struct plain_coro {
    struct promise_type {
        long value = 0;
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
    plain_coro(plain_coro&& o) noexcept : h(std::exchange(o.h, {})) {}
    explicit plain_coro(std::coroutine_handle<promise_type> c) noexcept : h(c) {}
    ~plain_coro() {
        if (h) {
            h.destroy();
        }
    }
};
static_assert(!opts_in<plain_coro::promise_type>);
static_assert(opts_in<task<long>::promise_type>);

plain_coro plain_sum(long n) {
    long s = 0;
    for (long i = 0; i < n; ++i) {
        s += co_await value_leaf{i};
    }
    co_return s;
}

static long plain_depth(long n, bool& ok) {
    mark_top();
    plain_coro c = plain_sum(n);
    c.h.resume();
    ok = ok && c.h.done() && c.h.promise().value == n * (n - 1) / 2;
    return depth();
}

// The awaiter's frame path: with a promise that opts in, a foreign start
// costs one frame and trampoline, and the stack stays flat (check_foreign);
// with one that doesn't, each inline completion nests.
static bool check_plain() {
    bool ok = true;
    long d1 = plain_depth(1, ok), d2 = plain_depth(1000, ok), d3 = plain_depth(2000, ok);
    bool grows = d3 - d2 > 0 && d2 > d1;
    std::printf("plain coroutine: stack %ld B at 1, %ld at 1000, %ld at 2000 awaits "
                "(%.0f B per await): %s\n",
                d1, d2, d3, double(d3 - d2) / 1000, ok && grows ? "ok, grows" : "FAIL");
    return ok && grows;
}

// The handle's conversions: an erased handle, and explicitly the coroutine.
static bool check_handle_conversions() {
    plain_coro c = plain_sum(3);
    auto       h = coro_detail::resume_of(&c.h.promise());
    static_assert(!std::is_convertible_v<decltype(h), std::coroutine_handle<plain_coro::promise_type>>);
    bool same = std::coroutine_handle<plain_coro::promise_type>(h) == c.h;
    th::run(erased_handle(h)); // not opted in: just resumes
    bool ok = same && c.h.done() && c.h.promise().value == 3;
    std::printf("%-34s %s\n", "coroutine handle conversions", ok ? "ok" : "FAIL");
    return ok;
}

// n awaits completed on a pool's thread; the root completes there too.
static bool check_pool(long n, bool leftover) {
    auto              pool = std::make_unique<thread_pool>(2);
    std::atomic<bool> done{false};
    long              got = -1;
    g_leftovers.store(0);
    auto s = then(sum_pool(pool.get(), n, leftover), [&](long v) noexcept {
        got = v;
        done.store(true, std::memory_order_release);
    });
    root_task<decltype(s)> t(std::move(s));
    t.start();
    while (!done.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    pool.reset(); // join: the root completes on a worker, after the flag
    bool ok = got == n * (n - 1) / 2 && g_leftovers.load() == (leftover ? n : 0);
    std::printf("%-34s %s\n",
                leftover ? "pool completions, work left over" : "pool completions", ok ? "ok" : "FAIL");
    return ok;
}

int main(int argc, char** argv) {
    std::printf("coroutines: S1 %s, S2 %s%s\n", CORO_S1 ? "on" : "off", CORO_S2 ? "on" : "off",
#ifdef TH_MUSTTAIL
                ", guaranteed tail calls"
#else
                ""
#endif
    );
    long cap = argc > 1 ? std::atol(argv[1]) : 1000000;
    bool ok  = true;
    for (long n : {1L, 1000L, 1000000L}) {
        if (n > cap) {
            break;
        }
        char what[64];
        std::snprintf(what, sizeof what, "co_await sender x %7ld", n);
        ok = check_value(what, sum_senders(n), n * (n - 1) / 2, true) && ok;
        std::snprintf(what, sizeof what, "co_await task   x %7ld", n);
        ok = check_value(what, sum_tasks(n), n * (n - 1) / 2, true) && ok;
        ok = check_foreign(n) && ok;
    }
    ok = check_plain() && ok;
    ok = check_handle_conversions() && ok;
    ok = check_pool(cap < 10000 ? cap : 10000, false) && ok;
    ok = check_pool(cap < 10000 ? cap : 10000, true) && ok;
    ok = check_value("exception through a task", catcher(), 1, false) && ok;
    {
        root_task<task<long>> t(stops());
        t.start();
        bool r = t.st.template has<set_stopped_t()>();
        std::printf("%-34s %s\n", "unhandled stop", r ? "ok" : "FAIL");
        ok = ok && r;
    }
    std::printf("coroutine checks: %s\n", ok ? "all pass" : "FAIL");
    return ok ? 0 : 1;
}
