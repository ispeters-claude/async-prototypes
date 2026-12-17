// The stop-callback leaf: stopped before start, after start, from another
// thread while it registers (run under ThreadSanitizer too), and inside
// when_any, where the winner's stop request completes the loser through its
// callback, in a loop whose machine-stack depth is reported by N. Under
// DEFER and SLOT, the stop source too: callbacks that return handles, which run in
// the request and whose handles run after it has visited every callback;
// stop forwarded down a tree of when_alls; and a leaf that can complete by
// value or by stop, whose callback arbitrates when the request runs it.
#include "stop.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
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
        TH_INLINE auto start(TH_DRIVER) & noexcept {
            touch();
            construct_payload<set_value_t(int)>(destination_of<R, set_value_t(int)>(rcvr), v);
            return later<set_value_t(int)>(rcvr TH_AND_PASS);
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
    void start() noexcept { th::run_start(*op); }
};

#if TH_HAS_DEFERRER
// A handle that logs a letter when it runs.
std::string g_log;
struct log_step {
    char         c;
    no_operation defer(deferrer&) noexcept {
        g_log += c;
        return {};
    }
};
struct log_callback {
    log_step* step;
    char      c;
    deferring_handle<log_step> operator()() noexcept {
        g_log += c;
        return deferring_handle<log_step>(step);
    }
};
#endif

#if TH_HAS_DEFERRER
// Completes with set_value_t() when the handle it leaves in *slot runs, or
// with set_stopped_t() if stop is requested first: a timer's shape. The two
// paths arbitrate; the loser does nothing. The callback is destroyed by
// whichever path wins, when its handle runs.
struct race_leaf {
    erased_handle* pending;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_value_t(), set_stopped_t()>();
    }

    template <class R>
    struct op {
        using token_t = stop_token_of_t<R>;

        // Each path's handle: destroy the callback, then complete.
        template <class Sig>
        struct path {
            op*       self;
            TH_INLINE auto start(TH_DRIVER) & noexcept {
                self->callback.reset();
                return later<Sig>(self->rcvr TH_AND_PASS);
            }
        };
    #if TH_MODE == TH_SLOT
        using won_t = erased_handle;
    #else
        using won_t = common_handle_t<operation_handle<path<set_stopped_t()>>, no_operation>;
    #endif

        struct on_stop {
            op*   self;
            won_t operator()() noexcept {
                if (self->decide()) {
                    return operation_handle<path<set_stopped_t()>>(&self->stopping);
                }
                return no_operation{};
            }
        };
        using callback_t = stdexec::stop_callback_for_t<token_t, on_stop>;

        struct value_path {
            op*       self;
            TH_INLINE auto start(TH_DRIVER) & noexcept {
                return either(
                    self->decide(),
                    [s = self TH_AND_CAPTURE] TH_BRANCH {
                        return th::start(s->valuing TH_AND_PASS);
                    },
                    [] { return no_operation{}; });
            }
        };

        R                       rcvr;
        erased_handle*          pending;
        slot<callback_t>        callback;
        std::atomic<bool>       decided{false};
        path<set_stopped_t()>   stopping{this};
        path<set_value_t()>     valuing{this};
        value_path              value{this};

        op(R r, erased_handle* s) noexcept : rcvr(std::move(r)), pending(s) {}
        op(op&&) = delete;

        bool decide() noexcept { return !decided.exchange(true, std::memory_order_acq_rel); }

        TH_INLINE no_operation start(TH_DRIVER) & noexcept {
            token_t token = get_stop_token(th::get_env(rcvr));
            callback.emplace_from([&] { return callback_t(token, on_stop{this}); });
            *pending = erased_handle(operation_handle<value_path>(&value));
            return {};
        }
    };

    template <class R>
    op<R> connect(R r) && noexcept {
        return op<R>(std::move(r), pending);
    }
};

// A root on the heap, with a stop token, that frees its operation as it
// completes, noting which completion it was.
template <class S>
struct freeing_task {
    using Token = inplace_stop_token;
    using sigs  = completions_of_t<S, root_env_t<Token>>;

    struct rcvr_t : operation_handle<rcvr_t, freeing_task> {
        using base_t = operation_handle<rcvr_t, freeing_task>;
        using base_t::base_t;

      private:
        friend base_t;
        TH_INLINE static prop<get_stop_token_t, Token> env_for(freeing_task& self) noexcept {
            return {self.token};
        }
        template <class Sig>
        constexpr static void* destination_for(freeing_task& self) noexcept {
            return self.st.storage.template destination<Sig>();
        }
        template <class Sig>
        TH_INLINE static no_operation resume(freeing_task& self TH_AND_DRIVER) noexcept {
            *self.result = std::same_as<Sig, set_stopped_t()> ? 2 : 1;
            delete &self;
            return {};
        }
    };

    Token                       token;
    int*                        result;
    root_state<sigs>            st;
    connect_result_t<S, rcvr_t> op;

    freeing_task(S s, Token t, int* r)
        : token(t), result(r), op(th::connect(std::move(s), rcvr_t{this})) {}
    freeing_task(freeing_task&&) = delete;
};

// A step that requests stop, then runs a handle: the value's arrival, after
// the request on the same driver.
struct stop_then {
    inplace_stop_source* src;
    erased_handle*       next;
    erased_handle        defer(deferrer& d) noexcept {
        src->request_stop(d);
        return *next;
    }
};
#endif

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
#if TH_HAS_DEFERRER
    {
        // The request reaches callbacks newest first, as in stdexec, and
        // runs each there; the handles they return run after, in the order
        // the request reached them.
        g_log.clear();
        inplace_stop_source src;
        log_step            a{'A'}, b{'B'};
        inplace_stop_callback<log_callback> ca(src.get_token(), log_callback{&a, 'a'});
        inplace_stop_callback<log_callback> cb(src.get_token(), log_callback{&b, 'b'});
        bool v = false;
        auto plain = [&]() noexcept { g_log += 'v'; v = true; };
        inplace_stop_callback<decltype(plain)> cv(src.get_token(), plain);
        src.request_stop();
        ok = expect("callbacks run in the request, handles after it", g_log == "vbaBA") && ok;
        g_log.clear();
        log_step late{'L'};
        inplace_stop_callback<log_callback> cl(src.get_token(), log_callback{&late, 'l'});
        ok = expect("registered after the request: runs, handle too", g_log == "lL") && ok;
    }
    {
        // Stop forwarded down a tree: every leaf completes, on the
        // requester's trampoline.
        inplace_stop_source src;
        root_task t(when_all(when_all(stop_leaf{}, stop_leaf{}),
                             when_all(stop_leaf{}, when_all(stop_leaf{}, stop_leaf{}))),
                    src.get_token());
        t.start();
        bool waiting = !t.st.stopped();
        src.request_stop();
        ok = expect("stop forwarded through nested when_all", waiting && t.st.stopped()) && ok;
    }
    {
        // Stop is requested, then the value arrives, on one driver. The
        // callback runs in the request, so stop wins, and the value's path
        // does nothing. (With the callback itself deferred, the value won,
        // destroyed the callback and freed the operation while the
        // callback's node was still queued: a use after free under ASan.)
        inplace_stop_source src;
        erased_handle       value;
        int                 result = 0;
        auto* t = new freeing_task<race_leaf>(race_leaf{&value}, src.get_token(), &result);
        th::run_start(t->op);
        stop_then step{&src, &value};
        th::run(deferring_handle<stop_then>(&step));
        ok = expect("a two-path leaf: stop, then the value, on one driver", result == 2) && ok;
    }
#endif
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
