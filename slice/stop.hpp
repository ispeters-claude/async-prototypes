// A stop-callback leaf: an operation that completes only when stop is
// requested, through a stop callback.
//
// Under the deferral protocol a callback that can complete an operation
// would return the handle that does it. C++26's stop callbacks can't: the
// callback concept asks only invocable<CallbackFn>, and a stop request
// evaluates std::forward<CallbackFn>(callback_fn)() and discards the result
// ([stoptoken.concepts]/3). So, as for any user-defined token, this callback
// drives its handle by hand, on a local trampoline: a bridge, which bounds
// the stack but orders the completion only within the stop request.
//
// A stop request made before the callback is registered runs the callback
// in its constructor, inside start ([stoptoken.concepts]/3.2.1.3.2), where
// there is no driver to hand the completion to. So start checks first, and a
// request that lands during registration is handed back to start, which
// returns the completion as a handle instead.
#pragma once
#include "algos.hpp"

#include <atomic>

namespace th {

struct stop_leaf {
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<set_stopped_t()>();
    }

    template <class R>
    struct op {
        using token_t = stop_token_of_t<R>;
        static_assert(!unstoppable<token_t>, "a stop_leaf with no way to stop never completes");

        struct on_stop {
            op*  self;
            void operator()() noexcept { self->stopped(); }
        };
        using callback_t = stdexec::stop_callback_for_t<token_t, on_stop>;
        enum : int { starting, waiting, done };

        R                rcvr;
        slot<callback_t> callback;
        std::atomic<int> state{starting};

        op(R r) noexcept : rcvr(std::move(r)) {}
        op(op&&) = delete;

        TH_INLINE auto start() & noexcept {
            token_t token = get_stop_token(th::get_env(rcvr));
            return either(
                token.stop_requested(),
                [this] {
                    state.store(done, std::memory_order_relaxed);
                    return later<set_stopped_t()>(rcvr);
                },
                [this, token] {
                    callback.emplace_from([&] { return callback_t(token, on_stop{this}); });
                    int  expected = starting;
                    bool registered =
                        state.compare_exchange_strong(expected, waiting, std::memory_order_acq_rel);
                    return either(
                        registered,
                        [] { return no_operation{}; },
                        [this] { // the callback ran during registration
                            callback.reset();
                            return later<set_stopped_t()>(rcvr);
                        });
                });
        }

        // The callback: stop has been requested.
        void stopped() noexcept {
            if (state.exchange(done, std::memory_order_acq_rel) != waiting) {
                return; // start, still registering, completes us
            }
            // By hand: the stop source discards anything returned. Nothing
            // here after: completing may destroy *this, the callback with it
            // (allowed from inside its own invocation, [stoptoken.concepts]/3.3.4).
            th::run(later<set_stopped_t()>(rcvr));
        }
    };

    template <class R>
    op<R> connect(R r) && noexcept {
        return op<R>(std::move(r));
    }
};

} // namespace th
