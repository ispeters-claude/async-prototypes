// The deferral protocol's measured scenarios. Callgrind counts only what runs
// inside measured() (--toggle-collect=measured), so a scenario's cost is the
// delivery or release alone, not building and starting its operations:
//
//   rt4          one asynchronous completion delivered through four `then`s,
//                each of which may throw (two outcomes: VARIANT needs a
//                choice), as the clean-room red team's rt4 measured
//   gate_alone   acquire and release a serial_gate nobody waits on: the whole
//                locked operation, uncontended
//   gate_handoff the holder's child completes with one waiter queued: the
//                release admits the waiter, whose child completes inline, and
//                completes the holder's parent
//
//   bench_defer <scenario> <n>
#include "gate.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

using namespace th;

namespace {
erased_handle g_pending;
int           g_sink = 0;
} // namespace

// Completes with set_value_t(int) when g_pending is run.
struct async_leaf {
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t(int)>();
    }
    template <class R>
    struct op {
        R rcvr;
        TH_INLINE no_operation start() & noexcept {
            construct_payload<set_value_t(int)>(destination_of<R, set_value_t(int)>(rcvr), 1);
            g_pending = erased_handle(rcvr.template complete<set_value_t(int)>());
            return {};
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r)};
    }
};

// Completes inline with set_value_t().
struct inline_leaf {
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R rcvr;
        TH_INLINE auto start() & noexcept { return later<set_value_t()>(rcvr); }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r)};
    }
};

// Completes with set_value_t() when g_pending is run.
struct manual_leaf {
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R rcvr;
        TH_INLINE no_operation start() & noexcept {
            g_pending = erased_handle(rcvr.template complete<set_value_t()>());
            return {};
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r)};
    }
};

template <class S>
struct task {
    using sigs = completions_of_t<S, root_env_t<never_stop_token>>;
    using op_t = connect_result_t<S, root_rcvr<sigs>>;
    root_state<sigs> st;
    slot<op_t>       op;
    explicit task(S s) {
        op.emplace_from([&] { return th::connect(std::move(s), root_rcvr<sigs>{&st}); });
    }
    task(task&&) = delete;
    TH_INLINE void start() noexcept { th::run(th::start(*op)); }
};

// Everything counted happens in here.
template <class F>
[[gnu::noinline]] void measured(F& f) {
    f();
}

static int add1(int x) { // may throw, as far as `then` knows
    return x + 1;
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: bench_defer rt4|gate_alone|gate_handoff <n>\n");
        return 2;
    }
    const char* s = argv[1];
    long        n = std::atol(argv[2]);
    if (!std::strcmp(s, "rt4")) {
        for (long i = 0; i < n; ++i) {
            task t(then(then(then(then(async_leaf{}, add1), add1), add1), add1));
            t.start();
            auto f = [] { th::run(g_pending); };
            measured(f);
            g_sink += t.st.template get<set_value_t(int)>();
        }
    } else if (!std::strcmp(s, "gate_alone")) {
        serial_gate g;
        for (long i = 0; i < n; ++i) {
            task t(locked(g, inline_leaf{}));
            auto f = [&] { t.start(); };
            measured(f);
            g_sink += t.st.which;
        }
    } else if (!std::strcmp(s, "gate_handoff")) {
        serial_gate g;
        for (long i = 0; i < n; ++i) {
            task holder(locked(g, manual_leaf{}));
            holder.start();
            task waiter(locked(g, inline_leaf{}));
            waiter.start(); // queued
            auto f = [] { th::run(g_pending); };
            measured(f);
            g_sink += holder.st.which + waiter.st.which;
        }
    } else {
        return 2;
    }
    return g_sink == -1;
}
