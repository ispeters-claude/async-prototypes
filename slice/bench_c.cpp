// The C binding's costs (W-170), DEFER only. Callgrind counts only what runs
// inside measured(), as in bench_defer:
//
//   gate_alone, gate_handoff      serial_gate, in C++ (as bench_defer's)
//   c_gate_alone, c_gate_handoff  the same with the gate in C (c_gate.c): the
//                                 release decides in C, and R is erased
//   leaf, c_leaf                  then(leaf, f) whole, with the leaf in C++
//                                 and in C
//   push, c_push                  a deferring step that pushes one node,
//                                 inline and through th_push_back
//
//   bench_c <scenario> <n>
#include "c_binding.hpp"
#include "gate.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace th;

namespace {
erased_handle g_pending;
int           g_sink = 0;
} // namespace

struct inline_leaf {
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R                       rcvr;
        TH_INLINE auto start() & noexcept { return later<set_value_t()>(rcvr); }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r)};
    }
};
struct int_leaf {
    int v;
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t(int)>();
    }
    template <class R>
    struct op {
        R              rcvr;
        int            v;
        TH_INLINE auto start() & noexcept {
            construct_payload<set_value_t(int)>(destination_of<R, set_value_t(int)>(rcvr), v);
            return later<set_value_t(int)>(rcvr);
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), v};
    }
};
struct manual_leaf {
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R                          rcvr;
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

// A step that pushes one node (whose handle does nothing) and ends.
template <bool C>
struct push_step {
    deferral node;
    TH_INLINE no_operation defer(deferrer& d) noexcept {
        if constexpr (C) {
            th_push_back(to_c(d), reinterpret_cast<th_deferral*>(&node));
        } else {
            d.push_back(node);
        }
        return {};
    }
};

template <class F>
[[gnu::noinline]] void measured(F& f) {
    f();
}

template <class Gate, class Lock>
static void gate_alone(long n, Lock lock) {
    Gate g;
    for (long i = 0; i < n; ++i) {
        task t(lock(g, inline_leaf{}));
        auto f = [&] { t.start(); };
        measured(f);
        g_sink += t.st.which;
    }
}
template <class Gate, class Lock>
static void gate_handoff(long n, Lock lock) {
    Gate g;
    for (long i = 0; i < n; ++i) {
        task holder(lock(g, manual_leaf{}));
        holder.start();
        task waiter(lock(g, inline_leaf{}));
        waiter.start();
        auto f = [] { th::run(g_pending); };
        measured(f);
        g_sink += holder.st.which + waiter.st.which;
    }
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: bench_c gate_alone|gate_handoff|c_gate_alone|c_gate_handoff|"
                             "leaf|c_leaf|push|c_push <n>\n");
        return 2;
    }
    const char* s      = argv[1];
    long        n      = std::atol(argv[2]);
    auto        cxx_l  = [](serial_gate& g, auto c) { return locked(g, c); };
    auto        c_l    = [](c_gate_ref& g, auto c) { return c_locked(g, c); };
    auto        plus1  = [](int x) noexcept { return x + 1; };
    if (!std::strcmp(s, "gate_alone")) {
        gate_alone<serial_gate>(n, cxx_l);
    } else if (!std::strcmp(s, "c_gate_alone")) {
        gate_alone<c_gate_ref>(n, c_l);
    } else if (!std::strcmp(s, "gate_handoff")) {
        gate_handoff<serial_gate>(n, cxx_l);
    } else if (!std::strcmp(s, "c_gate_handoff")) {
        gate_handoff<c_gate_ref>(n, c_l);
    } else if (!std::strcmp(s, "leaf") || !std::strcmp(s, "c_leaf")) {
        bool c = s[0] == 'c';
        for (long i = 0; i < n; ++i) {
            if (c) {
                task t(then(c_leaf{int(i)}, plus1));
                auto f = [&] { t.start(); };
                measured(f);
                g_sink += t.st.template get<set_value_t(int)>();
            } else {
                task t(then(int_leaf{int(i)}, plus1));
                auto f = [&] { t.start(); };
                measured(f);
                g_sink += t.st.template get<set_value_t(int)>();
            }
        }
    } else if (!std::strcmp(s, "push") || !std::strcmp(s, "c_push")) {
        bool c = s[0] == 'c';
        for (long i = 0; i < n; ++i) {
            if (c) {
                push_step<true> p;
                auto            f = [&] { th::run(deferring_handle<push_step<true>>(&p)); };
                measured(f);
            } else {
                push_step<false> p;
                auto             f = [&] { th::run(deferring_handle<push_step<false>>(&p)); };
                measured(f);
            }
        }
    } else {
        return 2;
    }
    return g_sink == -1;
}
