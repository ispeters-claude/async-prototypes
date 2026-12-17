// A stop-callback leaf: an operation that completes only when stop is
// requested, through a stop callback.
//
// Under DEFER, with the slice's own token (stop_source.hpp), the callback
// returns the handle that completes the operation, and the stop request
// defers it to the requester's driver. With any other token (stdexec's, or
// outside DEFER) the callback can't: C++26 asks only invocable<CallbackFn>
// and discards the result ([stoptoken.concepts]/3). So it drives its handle
// by hand, on a local trampoline: a bridge, which bounds the stack but
// orders the completion only within the stop request.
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

        static constexpr bool returns_handle =
#if TH_HAS_DEFERRER
            same_as<token_t, inplace_stop_token>;
#else
            false;
#endif
        // Named, not deduced: the callback's type asks for it while op is
        // still being defined.
#if TH_MODE == TH_SLOT
        using stopped_t = erased_handle; // tokens can't be run later, and handles can
#else
        using stopped_t = common_handle_t<later_t<set_stopped_t(), R>, no_operation>;
#endif
        struct on_stop {
            op*                                                  self;
            std::conditional_t<returns_handle, stopped_t, void> operator()() noexcept {
                if constexpr (returns_handle) {
                    return self->stopped();
                } else {
                    // By hand: the stop source discards anything returned.
                    // Nothing here after: completing may destroy *this, the
                    // callback with it (allowed from inside its own
                    // invocation, [stoptoken.concepts]/3.3.4).
                    th::run(self->stopped());
                }
            }
        };
        using callback_t = stdexec::stop_callback_for_t<token_t, on_stop>;
        enum : int { starting, waiting, done };

        R                rcvr;
        slot<callback_t> callback;
        std::atomic<int> state{starting};

        op(R r) noexcept : rcvr(std::move(r)) {}
        op(op&&) = delete;

        TH_INLINE auto start(TH_DRIVER) & noexcept {
            token_t token = get_stop_token(th::get_env(rcvr));
            return either(
                token.stop_requested(),
                [this TH_AND_CAPTURE] TH_BRANCH {
                    state.store(done, std::memory_order_relaxed);
                    return later<set_stopped_t()>(rcvr TH_AND_PASS);
                },
                [this, token TH_AND_CAPTURE] TH_BRANCH {
                    callback.emplace_from([&] { return callback_t(token, on_stop{this}); });
                    int  expected = starting;
                    bool registered =
                        state.compare_exchange_strong(expected, waiting, std::memory_order_acq_rel);
                    return either(
                        registered,
                        [] { return no_operation{}; },
                        [this TH_AND_CAPTURE] TH_BRANCH { // the callback ran during
                                                          // registration
                            callback.reset();
                            return later<set_stopped_t()>(rcvr TH_AND_PASS);
                        });
                });
        }

        // The callback: stop has been requested. Start, if it's still
        // registering the callback, completes us instead.
        TH_INLINE stopped_t stopped() noexcept {
            bool ours = state.exchange(done, std::memory_order_acq_rel) == waiting;
#if TH_MODE == TH_SLOT
            return ours ? erased_handle(rcvr.template complete<set_stopped_t()>())
                        : erased_handle();
#else
            return either(
                ours,
                [this] { return later<set_stopped_t()>(rcvr); },
                [] { return no_operation{}; });
#endif
        }
    };

    template <class R>
    op<R> connect(R r) && noexcept {
        return op<R>(std::move(r));
    }
};

} // namespace th
