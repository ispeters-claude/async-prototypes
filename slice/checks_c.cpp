// The C binding's checks (W-170): a serial gate written in C, with its
// cascade's order and stack depth by N; a leaf written in C; and a C entry
// point driving a chain. DEFER only; link with th_c.cpp and c_gate.c.
#include "c_binding.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

namespace {

std::uintptr_t   g_top = 0, g_low = ~std::uintptr_t(0);
std::vector<int> g_trace; // +id: a protected child started; -id: its parent completed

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

namespace th {

struct leaf {
    int id = 0;
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R   rcvr;
        int id;
        TH_INLINE auto start() & noexcept {
            touch();
            g_trace.push_back(id);
            return later<set_value_t()>(rcvr);
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), id};
    }
};

struct manual {
    erased_handle* slot;
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t()>();
    }
    template <class R>
    struct op {
        R              rcvr;
        erased_handle* slot;
        TH_INLINE no_operation start() & noexcept {
            *slot = erased_handle(rcvr.template complete<set_value_t()>());
            return {};
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), slot};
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
    void start() noexcept { th::run(th::start(*op)); }
    // Started from C: th_run, the C entry point, drives it.
    void start_from_c() noexcept { th_run(to_c(erased_handle(operation_handle<op_t>(&*op)))); }
    bool done() const noexcept { return st.which >= 0; }
};

} // namespace th

using namespace th;

static bool check_c_gate(int n) {
    c_gate_ref    g;
    erased_handle finish;
    g_trace.clear();
    mark_top();
    auto parent = [](int i) { return [i]() noexcept { g_trace.push_back(-i); }; };
    using waiter_t = task<decltype(then(c_locked(g, leaf{1}), parent(1)))>;
    task holder(then(c_locked(g, manual{&finish}), []() noexcept {}));
    holder.start();
    std::vector<std::unique_ptr<waiter_t>> ws;
    for (int i = 1; i <= n; ++i) {
        ws.push_back(std::make_unique<waiter_t>(then(c_locked(g, leaf{i}), parent(i))));
        ws.back()->start();
    }
    bool queued = g_trace.empty() && !holder.done();
    th::run(finish);
    std::vector<long> w(n + 2, -1), r(n + 2, -1);
    for (long i = 0; i < long(g_trace.size()); ++i) {
        (g_trace[i] > 0 ? w : r)[std::abs(g_trace[i])] = i;
    }
    bool ok = queued && holder.done() && g.idle() && long(g_trace.size()) == 2L * n;
    for (int i = 1; i <= n; ++i) {
        ok = ok && ws[i - 1]->done() && w[i] >= 0 && r[i] > w[i];
        if (i < n) {
            ok = ok && w[i + 1] < r[i]; // W before R
        }
    }
    std::printf("C gate cascade: %7d waiters, stack %6ld B: %s\n", n, depth(), ok ? "ok" : "FAIL");
    return ok;
}

static bool check_c_leaf() {
    task t(then(c_leaf{41}, [](int x) noexcept { return x + 1; }));
    t.start();
    bool ok = t.done() && t.st.template get<set_value_t(int)>() == 42;
    c_gate_ref g;
    task       u(c_locked(g, c_leaf{7})); // C inside C
    u.start_from_c();
    ok = ok && u.done() && u.st.template get<set_value_t(int)>() == 7 && g.idle();
    std::printf("%-44s %s\n", "C leaf, alone and in the C gate, from C", ok ? "ok" : "FAIL");
    return ok;
}

int main(int argc, char** argv) {
    long cap = argc > 1 ? std::atol(argv[1]) : 1000000;
    bool ok  = check_c_leaf();
    for (long n : {1L, 1000L, 1000000L}) {
        if (n <= cap) {
            ok = check_c_gate(int(n)) && ok;
        }
    }
    std::printf("C binding checks: %s\n", ok ? "all pass" : "FAIL");
    return ok ? 0 : 1;
}
