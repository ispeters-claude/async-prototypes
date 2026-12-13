// Coroutines under the deferral protocol: results, and machine-stack depth
// by N for a task awaiting an inline sender and a task awaiting tasks (the
// coroutine round trip), driven by the protocol and resumed foreignly.
// DEFER only; CORO_S1 and CORO_S2 select symmetric transfer.
#include "coro.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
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
// first co_await runs its sender on a local trampoline.
static bool check_foreign(long n) {
    using S = task<long>;
    mark_top();
    root_task<S> t(sum_senders(n));
    (*t.op).h.resume(); // not through resume_handle
    bool ok = t.st.template has<set_value_t(long)>() &&
              t.st.template get<set_value_t(long)>() == n * (n - 1) / 2;
    std::printf("foreign start, %7ld awaits     stack %6ld B: %s\n", n, depth(), ok ? "ok" : "FAIL");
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
