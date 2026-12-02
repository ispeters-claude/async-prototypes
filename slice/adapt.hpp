// A C++26 sender inside the asynchronous calling convention: the generic
// adaptor.
//
//   adapt(s)
//
// is a sender of this protocol that completes as the C++26 sender s does.
// Its operation holds s's operation state, connected to a C++26 receiver
// that constructs each completion's payload at the destination the
// adaptor's own receiver gives and then delivers the completion.
//
// A C++26 completion is a call, with no handle to hand back, so the bridge
// has to run the handle its receiver returns. If s completes inside its
// start, the bridge keeps the handle and the adaptor's start returns it, so
// that an inline completion doesn't nest; a completion that arrives later
// is run where it arrives, by a loop of the bridge's own. In TAIL mode the
// bridge is the same, and start tail-calls the handle it kept.
//
// Not forwarded: the environment. s sees no stop token, scheduler or frame
// allocator, so whatever it allocates comes from wherever it chooses.
#pragma once
#include "function.hpp"

#include <stdexec/execution.hpp>

namespace th {

template <class S>
struct adapt_sender {
    S sndr;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return stdexec::get_completion_signatures<S, stdexec::env<>>();
    }

    template <class R>
    struct op {
        struct bridge {
            using receiver_concept = stdexec::receiver_tag;
            op* self;

            template <class Sig, class... Xs>
            void deliver(Xs&&... xs) noexcept {
                if constexpr (has_payload<Sig>) {
                    construct_payload<Sig>(destination_of<R, Sig>(self->rcvr),
                                           std::forward<Xs>(xs)...);
                }
                // pick: in TAIL mode, the handle rather than the completion.
                erased_handle next = erased_handle(pick<Sig>(self->rcvr));
                if (self->starting) {
                    self->next = next; // start returns it
                } else {
                    th::run(next);
                }
            }
            template <class... Vs>
            void set_value(Vs&&... vs) noexcept {
                deliver<set_value_t(std::decay_t<Vs>...)>(std::forward<Vs>(vs)...);
            }
            template <class E>
            void set_error(E&& e) noexcept {
                deliver<set_error_t(std::decay_t<E>)>(std::forward<E>(e));
            }
            void           set_stopped() noexcept { deliver<set_stopped_t()>(); }
            stdexec::env<> get_env() const noexcept { return {}; }
        };

        [[no_unique_address]] receiver_member_t<R, op> rcvr;
        stdexec::connect_result_t<S, bridge>           inner;
        erased_handle                                  next{};
        bool                                           starting = false;

        op(S&& s, R r)
            : rcvr(std::move(r)), inner(stdexec::connect(std::move(s), bridge{this})) {}
        op(op&&) = delete;

#if TH_MODE == TH_TAIL
        // The bridge is the same in TAIL mode: a C++26 completion is a call
        // that can't be a tail call, so an inline one is kept, and start
        // makes the tail call once stdexec::start has returned.
        TH_TC erased_result start() & noexcept {
            starting = true;
            stdexec::start(inner);
            starting = false;
            if (!next) {
                return {}; // s hasn't completed yet
            }
            TH_TR return erased_handle::invoke(next);
        }
#else
        erased_handle start() & noexcept {
            starting = true;
            stdexec::start(inner);
            starting = false;
            return next; // null if s hasn't completed yet
        }
#endif
    };

    template <class R>
    op<R> connect(R rcvr) && {
        return {std::move(sndr), std::move(rcvr)};
    }
};

template <class S>
adapt_sender<std::decay_t<S>> adapt(S&& s) {
    return {std::forward<S>(s)};
}

} // namespace th
