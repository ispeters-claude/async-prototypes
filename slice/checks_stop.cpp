// The stop-callback leaf: stopped before start, after start, from another
// thread while it registers (run under ThreadSanitizer too), and inside
// when_any, where the winner's stop request completes the loser through its
// callback, in a loop whose machine-stack depth is reported by N.
#include "stop.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>

using namespace th;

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

// Completes inline with set_value_t(int).
struct value_leaf {
    int v;
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t(int)>();
    }
    template <class R>
    struct op {
        R   rcvr;
        int v;
        TH_INLINE auto start() & noexcept {
            touch();
            construct_payload<set_value_t(int)>(destination_of<R, set_value_t(int)>(rcvr), v);
            return later<set_value_t(int)>(rcvr);
        }
    };
    template <class R>
    op<R> connect(R r) && noexcept {
        return {std::move(r), v};
    }
};

// A root with a stop token, that outlives its start.
template <class S, class Token = inplace_stop_token>
struct root_task {
    using sigs = completions_of_t<S, root_env_t<Token>>;
    using op_t = connect_result_t<S, root_rcvr<sigs, Token>>;
    root_state<sigs, Token> st;
    slot<op_t>              op;
    root_task(S s, Token t) {
        st.token = t;
        op.emplace_from([&] { return th::connect(std::move(s), root_rcvr<sigs, Token>{&st}); });
    }
    root_task(root_task&&) = delete;
    void start() noexcept { th::run(th::start(*op)); }
};

bool expect(const char* what, bool ok) {
    std::printf("%-52s %s\n", what, ok ? "ok" : "FAIL");
    return ok;
}
} // namespace

int main(int argc, char** argv) {
    long cap = argc > 1 ? std::atol(argv[1]) : 1000000;
    bool ok  = true;
    {
        inplace_stop_source src;
        src.request_stop();
        root_task t(stop_leaf{}, src.get_token());
        t.start();
        ok = expect("stopped before start: completes from start", t.st.stopped()) && ok;
    }
    {
        inplace_stop_source src;
        root_task           t(stop_leaf{}, src.get_token());
        t.start();
        bool waiting = !t.st.stopped();
        src.request_stop();
        ok = expect("stopped after start: completes from the callback", waiting && t.st.stopped()) &&
             ok;
    }
    {
        // Another thread requests stop while this one starts: exactly one
        // completion, whichever way it comes.
        int good = 0;
        for (int i = 0; i < 2000; ++i) {
            inplace_stop_source src;
            root_task           t(stop_leaf{}, src.get_token());
            std::atomic<bool>   go{false};
            std::thread         stopper([&] {
                while (!go.load(std::memory_order_acquire)) {
                }
                src.request_stop();
            });
            go.store(true, std::memory_order_release);
            t.start();
            stopper.join();
            good += t.st.stopped() ? 1 : 0;
        }
        ok = expect("stop racing start, 2000 times: each completes once", good == 2000) && ok;
    }
#if TH_MODE != TH_EAGER // EAGER can't build repeat_until over these children
    // when_any: the value wins inline, and its stop request completes the
    // stop_leaf through its callback.
    for (long n : {1L, 1000L, 1000000L}) {
        if (n > cap) {
            break;
        }
        long k = 0, sum = 0;
        mark_top();
        root_task t(repeat_until(then(when_any(stop_leaf{}, value_leaf{2}),
                                      [&](int v) noexcept {
                                          sum += v;
                                          return ++k == n;
                                      })),
                    never_stop_token{});
        t.start();
        char what[80];
        std::snprintf(what, sizeof what, "when_any(stop_leaf, value) x %7ld: stack %6ld B", n,
                      depth());
        ok = expect(what, t.st.template has<set_value_t()>() && k == n && sum == 2 * n) && ok;
    }
#endif
    std::printf("stop checks: %s\n", ok ? "all pass" : "FAIL");
    return ok ? 0 : 1;
}
