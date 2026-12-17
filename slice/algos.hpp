// Sender algorithms against handle.hpp and payload.hpp, written once for
// every mode, for any completion signatures the standard allows:
//
//   just, just_error, just_stopped, just_unless_stopped
//   then, upon_error, upon_stopped
//   let_value, let_error, let_stopped
//   when_all (any number of children)
//   repeat_until (stdexec's exec::repeat_until, not the standard's)
//   erase_boundary, a root
//
// A start or completion returns whatever handle it ends with: in TYPED mode
// a typed handle where only one outcome is possible, and the erased handle
// where outcomes branch (either(), common_handle_t). A receiver's
// environment comes from its parent through get_env(). A receiver derives
// from operation_handle<R, Op>, writing static functions of Op&: resume<Sig>
// for the work a completion does, destination_for<Sig> and env_for, and
// parent_of where its child is at a fixed place in Op. Receivers are moved,
// never copied, and what a completion needs lives in an operation state,
// which holds its own receiver as receiver_member_t.
#pragma once
#include "env.hpp"
#include "handle.hpp"
#include "payload.hpp"

#include <atomic>
#include <cstddef>
#include <exception>
#include <functional>
#include <new>
#include <tuple>
#include <type_traits>
#include <variant>

namespace th {
using std::exception_ptr;
using std::same_as;

template <class Sig, class R>
using later_t = decltype(later<Sig>(std::declval<R&>())); // (not SLOT: see arrive_t)

// A receiver with environment Env, to ask whether connecting to one may
// throw while computing completion signatures (connect is checked again
// against the real receiver).
template <class Env>
struct probe_receiver {
    template <class Sig>
    void* destination() noexcept;
    template <class Sig>
    no_operation complete() const noexcept;
    Env          get_env() const noexcept;
};
template <class S, class Env>
inline constexpr bool nothrow_connect =
    noexcept(th::connect(std::declval<S>(), std::declval<probe_receiver<Env>>()));

// Apply a transform to the signatures of one channel, keeping the rest.
template <class Tag, class Sigs, class Fn>
consteval auto transform_channel(Sigs sigs, Fn fn) {
    if constexpr (same_as<Tag, set_value_t>) {
        return exec::transform_completion_signatures(sigs, fn);
    } else if constexpr (same_as<Tag, set_error_t>) {
        return exec::transform_completion_signatures(sigs, {}, fn);
    } else {
        return exec::transform_completion_signatures(sigs, {}, {}, fn);
    }
}

// ---- Inline completion ------------------------------------------------------
// A sender completes inline if following its start handle reaches its
// receiver's completion through typed handles alone, without a deferrer: by
// the time following returns, on whatever driver started it, it has
// completed. A sender says so with a static member `inline_completion`. It's
// static, so algorithms can act on it at compile time: a task's awaiter
// starts such a sender without atomics.
//
// A sender that completes on the execution resource it was started on
// offers an `affine()` member, as [exec.affine]/5 and /6 recommend: affine
// returns what it returns (for just: itself), with no hop. Completing
// inline is the commonest reason, but not the only one.
template <class S>
inline constexpr bool completes_inline_v =
    requires { requires std::remove_cvref_t<S>::inline_completion; };

// ---- just, just_error, just_stopped ---------------------------------------
template <class Tag, class... Ts>
struct just_sender {
    using sig                     = Tag(Ts...);
    static constexpr bool nothrow = (std::is_nothrow_move_constructible_v<Ts> && ...);
    static constexpr bool inline_completion = true;
    std::tuple<Ts...>     vals;

    constexpr just_sender affine() && noexcept(nothrow) { return std::move(*this); }

    template <class Env>
    static consteval auto get_completion_signatures() {
        return concat_t<completion_signatures<sig>, eptr_unless<nothrow>>();
    }

    template <class R>
    struct op {
        [[no_unique_address]] receiver_member_t<R, op> rcvr;
        std::tuple<Ts...> vals;

        TH_INLINE auto start(TH_DRIVER) & noexcept {
            return std::apply(
                [&](Ts&... vs) TH_BRANCH_ATTR {
                    return try_complete_with<sig>(rcvr TH_AND_PASS, std::move(vs)...);
                },
                vals);
        }
    };

    template <class R>
    constexpr op<R> connect(R rcvr) && noexcept(nothrow) {
        return {std::move(rcvr), std::move(vals)};
    }
};
template <class... Ts>
constexpr just_sender<set_value_t, std::decay_t<Ts>...> just(Ts&&... ts) {
    return {{std::forward<Ts>(ts)...}};
}
template <class E>
constexpr just_sender<set_error_t, std::decay_t<E>> just_error(E&& e) {
    return {{std::forward<E>(e)}};
}
inline just_sender<set_stopped_t> just_stopped() { return {}; }

// ---- just_unless_stopped ------------------------------------------------
// A leaf that asks its receiver's stop token: stopped if stop has been
// requested, else values. Against a token that can't be stopped it is just,
// and doesn't declare set_stopped_t().
template <class... Ts>
struct just_unless_stopped_sender {
    using sig                     = set_value_t(Ts...);
    static constexpr bool nothrow = (std::is_nothrow_move_constructible_v<Ts> && ...);
    std::tuple<Ts...>     vals;

    template <class Env>
    static consteval auto get_completion_signatures() {
        using stopped = std::conditional_t<
            unstoppable<decltype(get_stop_token(std::declval<const Env&>()))>,
            completion_signatures<>,
            completion_signatures<set_stopped_t()>>;
        return concat_t<completion_signatures<sig>, eptr_unless<nothrow>, stopped>();
    }

    template <class R>
    struct op {
        [[no_unique_address]] receiver_member_t<R, op> rcvr;
        std::tuple<Ts...> vals;

        TH_INLINE auto values(TH_DRIVER) noexcept {
            return std::apply(
                [&](Ts&... vs) TH_BRANCH_ATTR {
                    return try_complete_with<sig>(rcvr TH_AND_PASS, std::move(vs)...);
                },
                vals);
        }

        TH_INLINE auto start(TH_DRIVER) & noexcept {
            if constexpr (unstoppable<stop_token_of_t<R>>) {
                return values(TH_PASS);
            } else {
                return either(
                    get_stop_token(th::get_env(rcvr)).stop_requested(),
                    [&] TH_BRANCH { return th::set_stopped(rcvr TH_AND_PASS); },
                    [&] TH_BRANCH { return values(TH_PASS); });
            }
        }
    };

    template <class R>
    op<R> connect(R rcvr) && noexcept(nothrow) {
        return {std::move(rcvr), std::move(vals)};
    }
};
template <class... Ts>
just_unless_stopped_sender<std::decay_t<Ts>...> just_unless_stopped(Ts&&... ts) {
    return {{std::forward<Ts>(ts)...}};
}

// ---- then, upon_error, upon_stopped ---------------------------------------
// F applied to every completion of one channel (Tag); the rest pass through.
template <class F, class... As>
consteval auto then_result_sigs() {
    using U = std::invoke_result_t<F, As...>;
    return concat_t<completion_signatures<result_sig_t<set_value_t, U>>,
                    eptr_unless<std::is_nothrow_invocable_v<F, As...>>>();
}

template <class Tag, class Child, class F, class R>
struct then_op {
    using child_sigs = completions_of_t<Child, env_of_t<R>>;
    using filtered   = select_t<Tag, child_sigs>; // the completions F handles

    struct rcvr_t : operation_handle<rcvr_t, then_op> {
        using base_t = operation_handle<rcvr_t, then_op>;
        using base_t::base_t;

      private:
        friend base_t;

        // Inlinable: the child is at a fixed place in then_op.
        template <class C>
        TH_RUNTIME_INLINE static then_op* parent_of(C* c) noexcept {
            return container_of<then_op>(c, [](then_op* p) { return &p->child; });
        }

        template <class Sig>
        constexpr static void* destination_for(then_op& self) noexcept {
            if constexpr (same_as<tag_of_t<Sig>, Tag>) {
                return self.held.template destination<Sig>(); // filtered: F needs it
            } else {
                return destination_of<R, Sig>(self.rcvr); // passed through
            }
        }

        TH_INLINE static env_of_t<R> env_for(then_op& self) noexcept {
            return th::get_env(self.rcvr);
        }

        template <class Sig>
        TH_INLINE static auto resume(then_op& self TH_AND_DRIVER) noexcept {
            if constexpr (same_as<tag_of_t<Sig>, Tag>) {
                return self.template invoke<Sig>(TH_PASS);
            } else {
                return later<Sig>(self.rcvr TH_AND_PASS);
            }
        }
#if TH_MODE != TH_SLOT // only TH_SET_VALUE_CPO uses it
        // The completions F handles, taken as arguments: F is applied to
        // them where they are, and nothing is constructed in `held`.
        template <class Sig, class... Xs>
            requires same_as<tag_of_t<Sig>, Tag>
        TH_INLINE static auto accept_for(then_op& self, Xs&&... xs) noexcept {
            return self.template invoke_with<Sig>(std::forward<Xs>(xs)...);
        }
#endif
    };

    F                               f;
    [[no_unique_address]] receiver_member_t<R, then_op> rcvr;
    storage_for_t<filtered>         held; // the child's payload, whichever it is
    connect_result_t<Child, rcvr_t> child;

    constexpr then_op(Child&& c, F fn, R r) noexcept(std::is_nothrow_move_constructible_v<F> &&
                                           noexcept(th::connect(std::declval<Child>(),
                                                                std::declval<rcvr_t>())))
        : f(std::move(fn)),
          rcvr(std::move(r)),
          child(th::connect(std::move(c), rcvr_t{this})) {}
    then_op(then_op&&) = delete;

    TH_INLINE auto start(TH_DRIVER) & noexcept { return th::start(child TH_AND_PASS); }

#if TH_MODE != TH_SLOT
    template <class Sig, class... Xs>
    TH_INLINE auto invoke_with(Xs&&... xs) noexcept {
        using U   = apply_result_t<F, Sig>;
        using Out = result_sig_t<set_value_t, U>;
        if constexpr (nothrow_apply<F, Sig>) {
            if constexpr (std::is_void_v<U>) {
                std::move(f)(std::forward<Xs>(xs)...);
                return try_complete_with<Out>(rcvr);
            } else {
                return try_complete_with<Out>(rcvr, std::move(f)(std::forward<Xs>(xs)...));
            }
        } else {
            using eptr_sig = set_error_t(exception_ptr);
            bool ok        = true;
            if constexpr (std::is_void_v<U>) {
                TH_TRY {
                    std::move(f)(std::forward<Xs>(xs)...);
                } TH_CATCH_ALL {
                    ::new (destination_of<R, eptr_sig>(rcvr))
                        exception_ptr(std::current_exception());
                    ok = false;
                }
                return either(
                    ok,
                    [&] { return try_complete_with<Out>(rcvr); },
                    [&] { return later<eptr_sig>(rcvr); });
            } else {
                uninit<U> result;
                TH_TRY {
                    ::new (&result.value) U(std::move(f)(std::forward<Xs>(xs)...));
                } TH_CATCH_ALL {
                    ::new (destination_of<R, eptr_sig>(rcvr))
                        exception_ptr(std::current_exception());
                    ok = false;
                }
                return either(
                    ok,
                    [&] {
                        auto h = try_complete_with<Out>(rcvr, std::move(result.value));
                        std::destroy_at(&result.value);
                        return h;
                    },
                    [&] { return later<eptr_sig>(rcvr); });
            }
        }
    }
#endif

    template <class Sig>
    TH_INLINE auto invoke(TH_DRIVER) noexcept {
        using U    = apply_result_t<F, Sig>;
        using Out  = result_sig_t<set_value_t, U>;
        void* p    = held.template address<Sig>();
        auto  call = [&]() -> decltype(auto) {
            return apply_payload<Sig>(p, std::move(f));
        };
        auto dest = [&]() noexcept -> void* {
            if constexpr (has_payload<Out>) {
                return destination_of<R, Out>(rcvr);
            } else {
                return nullptr;
            }
        };
        if constexpr (nothrow_apply<F, Sig>) {
            return complete_after<Out>(rcvr TH_AND_PASS, [&] TH_LAMBDA_INLINE {
                construct_payload_from<Out>(dest(), call);
                destroy_payload<Sig>(
                    p); // before completing: the parent may destroy *this
            });
        } else {
            bool ok = true;
            TH_TRY {
                construct_payload_from<Out>(dest(), call);
            } TH_CATCH_ALL {
                ::new (destination_of<R, set_error_t(exception_ptr)>(rcvr))
                    exception_ptr(std::current_exception());
                ok = false;
            }
            destroy_payload<Sig>(p);
            return either(
                ok,
                [&] TH_BRANCH { return later<Out>(rcvr TH_AND_PASS); },
                [&] TH_BRANCH {
                    return later<set_error_t(exception_ptr)>(rcvr TH_AND_PASS);
                });
        }
    }
};

template <class Tag, class Child, class F>
struct then_sender {
    static constexpr bool inline_completion = completes_inline_v<Child>;
    Child                 child;
    F                     f;

    // then completes where its child does.
    constexpr auto affine() &&
        requires requires(Child&& c) { std::move(c).affine(); }
    {
        using C = std::decay_t<decltype(std::move(child).affine())>;
        return then_sender<Tag, C, F>{std::move(child).affine(), std::move(f)};
    }

    template <class Env>
    static consteval auto get_completion_signatures() {
        return transform_channel<Tag>(completions_of_t<Child, Env>(), []<class... As>() {
            return then_result_sigs<F, As...>();
        });
    }

    template <class R>
    constexpr then_op<Tag, Child, F, R> connect(R rcvr) && noexcept(
        std::is_nothrow_constructible_v<then_op<Tag, Child, F, R>, Child, F, R>) {
        return {std::move(child), std::move(f), std::move(rcvr)};
    }
};
template <class Child, class F>
constexpr then_sender<set_value_t, std::decay_t<Child>, std::decay_t<F>> then(Child&& c, F&& f) {
    return {std::forward<Child>(c), std::forward<F>(f)};
}
template <class Child, class F>
constexpr then_sender<set_error_t, std::decay_t<Child>, std::decay_t<F>> upon_error(Child&& c,
                                                                          F&&     f) {
    return {std::forward<Child>(c), std::forward<F>(f)};
}
template <class Child, class F>
then_sender<set_stopped_t, std::decay_t<Child>, std::decay_t<F>> upon_stopped(Child&& c,
                                                                              F&&     f) {
    return {std::forward<Child>(c), std::forward<F>(f)};
}

// ---- let_value, let_error, let_stopped ------------------------------------
// For each completion of one channel (Tag), F is called with lvalues of the
// completion's decayed arguments, which live until this operation state is
// destroyed, and the sender it returns is connected and started.
template <class F, class Env, class Sig>
struct let_step {
    using decayed                      = typename sig_traits<Sig>::decayed;
    using second                       = typename lvalue_apply<F&, decayed>::type;
    static constexpr bool nothrow_call = lvalue_apply<F&, decayed>::nothrow;
    // Copying the arguments (if they are references), calling F, connecting.
    static constexpr bool nothrow_copy = [] {
        if constexpr (!sig_traits<Sig>::has_references) {
            return true;
        } else {
            return []<std::size_t... I>(std::index_sequence<I...>) {
                return (std::is_nothrow_constructible_v<std::decay_t<arg_t<Sig, I>>,
                                                        arg_t<Sig, I>> &&
                        ...);
            }(std::make_index_sequence<sig_traits<Sig>::size>{});
        }
    }();
};

template <class F, class Env, class... As>
consteval auto let_result_sigs() {
    using step   = let_step<F, Env, set_value_t(As...)>; // the tag doesn't matter
    using second = typename step::second;
    constexpr bool nothrow =
        step::nothrow_copy && step::nothrow_call && nothrow_connect<second, Env>;
    return concat_t<completions_of_t<second, Env>, eptr_unless<nothrow>>();
}

template <class Tag, class Child, class F, class R>
struct let_op {
    using child_sigs               = completions_of_t<Child, env_of_t<R>>;
    using filtered                 = select_t<Tag, child_sigs>;
    static constexpr std::size_t n = size_of<filtered>;
    template <std::size_t I>
    using sig_at = nth_t<I, filtered>;
    template <std::size_t I>
    using step_at = let_step<F, env_of_t<R>, sig_at<I>>;

    struct rcvr1_t : operation_handle<rcvr1_t, let_op> { // the first child's
        using base_t = operation_handle<rcvr1_t, let_op>;
        using base_t::base_t;

      private:
        friend base_t;

        // Inlinable: the child is at a fixed place in let_op.
        template <class C>
        TH_RUNTIME_INLINE static let_op* parent_of(C* c) noexcept {
            return container_of<let_op>(c, [](let_op* p) { return &*p->first; });
        }

        template <class Sig>
        constexpr static void* destination_for(let_op& self) noexcept {
            if constexpr (!same_as<tag_of_t<Sig>, Tag>) {
                return destination_of<R, Sig>(self.rcvr);
            } else if constexpr (sig_traits<Sig>::has_references) {
                return self.scratch.template destination<Sig>(); // addresses, copied in next()
            } else { // kept: F's sender may borrow it
                using D = typename step_at<index_in<Sig, filtered>>::decayed;
                return self.kept.template destination<D>();
            }
        }

        TH_INLINE static env_of_t<R> env_for(let_op& self) noexcept {
            return th::get_env(self.rcvr);
        }

        template <class Sig>
        TH_INLINE static auto resume(let_op& self TH_AND_DRIVER) noexcept {
            if constexpr (same_as<tag_of_t<Sig>, Tag>) {
                return self.template next<index_in<Sig, filtered>>(TH_PASS);
            } else {
                return later<Sig>(self.rcvr TH_AND_PASS);
            }
        }
    };

    struct rcvr2_t : operation_handle<rcvr2_t, let_op> { // the second child's: everything
                                                         // passes through
        using base_t = operation_handle<rcvr2_t, let_op>;
        using base_t::base_t;

      private:
        friend base_t;

        // Inlinable: the child is at a fixed place in let_op.
        template <class C>
        TH_RUNTIME_INLINE static let_op* parent_of(C* c) noexcept {
            return container_of<let_op>(c, [](let_op* p) { return &p->second; });
        }

        template <class Sig>
        constexpr static void* destination_for(let_op& self) noexcept {
            return destination_of<R, Sig>(self.rcvr);
        }
        TH_INLINE static env_of_t<R> env_for(let_op& self) noexcept {
            return th::get_env(self.rcvr);
        }

        template <class Sig>
        TH_INLINE static auto resume(let_op& self TH_AND_DRIVER) noexcept {
            return later<Sig>(self.rcvr TH_AND_PASS);
        }
    };

    template <std::size_t I>
    using op2_t = connect_result_t<typename step_at<I>::second, rcvr2_t>;
    template <std::size_t I>
    static constexpr bool nothrow_next =
        step_at<I>::nothrow_copy && step_at<I>::nothrow_call &&
        noexcept(th::connect(std::declval<typename step_at<I>::second>(),
                             std::declval<rcvr2_t>()));

    template <class>
    struct sizes;
    template <std::size_t... I>
    struct sizes<std::index_sequence<I...>> {
        using kept_t    = payload_storage<typename step_at<I>::decayed...>;
        using scratch_t = payload_storage<sig_at<I>...>;
        using second_t  = union_members<op2_t<I>...>;
    };
    using sz = sizes<std::make_index_sequence<n>>;

    F                                      f;
    [[no_unique_address]] receiver_member_t<R, let_op> rcvr;
    slot<connect_result_t<Child, rcvr1_t>> first;
    typename sz::kept_t    kept; // the decayed arguments, while the second runs
    typename sz::scratch_t scratch;
    typename sz::second_t  second; // the second child, whichever it is
    int live = -1; // which completion's arguments and second are in place

    constexpr let_op(Child&& c, F fn, R r) : f(std::move(fn)), rcvr(std::move(r)) {
        first.emplace_from([&] { return th::connect(std::move(c), rcvr1_t{this}); });
    }
    let_op(let_op&&) = delete;
    constexpr ~let_op() {
        // The destructor runs outside any completion, so here, and only here,
        // which arguments are in place has to be remembered.
        for_each_index<n>([&]<std::size_t I>() {
            if (live == int(I)) {
                std::destroy_at(static_cast<op2_t<I>*>(second.template address<I>()));
                using D = typename step_at<I>::decayed;
                destroy_payload<D>(kept.template address<D>());
            }
        });
    }

    TH_INLINE auto start(TH_DRIVER) & noexcept { return th::start(*first TH_AND_PASS); }

    template <std::size_t I>
    TH_INLINE auto next(TH_DRIVER) noexcept {
        using Sig = sig_at<I>;
        using D   = typename step_at<I>::decayed;
        using Op2 = op2_t<I>;
        auto make = [&] {
            if constexpr (sig_traits<Sig>::has_references) { // copy before the
                apply_payload<Sig>(scratch.template address<Sig>(), [&](auto&&... as) { // child goes
                    construct_payload<D>(kept.template destination<D>(), as...);
                });
            }
            first.reset(); // the first child has completed
            live = int(I);
            return ::new (second.template destination<I>())
                Op2(th::connect(apply_lvalues<D>(kept.template address<D>(), f), rcvr2_t{this}));
        };
        if constexpr (nothrow_next<I>) {
            return start_later(*make() TH_AND_PASS);
        } else {
            Op2* s = nullptr;
            TH_TRY {
                s = make();
            } TH_CATCH_ALL {
                ::new (destination_of<R, set_error_t(exception_ptr)>(rcvr))
                    exception_ptr(std::current_exception());
            }
            if (!s && live == int(I)) { // F or connect threw: drop the arguments
                destroy_payload<D>(kept.template address<D>());
                live = -1;
            }
            return either(
                s != nullptr,
                [&] { return start_later(*s TH_AND_PASS); },
                [&] TH_BRANCH {
                    return later<set_error_t(exception_ptr)>(rcvr TH_AND_PASS);
                });
        }
    }
};

template <class Tag, class Child, class F>
struct let_sender {
    Child child;
    F     f;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return transform_channel<Tag>(completions_of_t<Child, Env>(), []<class... As>() {
            return let_result_sigs<F, Env, As...>();
        });
    }

    template <class R>
    constexpr let_op<Tag, Child, F, R> connect(R rcvr) && {
        return {std::move(child), std::move(f), std::move(rcvr)};
    }
};
template <class Child, class F>
constexpr let_sender<set_value_t, std::decay_t<Child>, std::decay_t<F>> let_value(Child&& c,
                                                                        F&&     f) {
    return {std::forward<Child>(c), std::forward<F>(f)};
}
template <class Child, class F>
let_sender<set_error_t, std::decay_t<Child>, std::decay_t<F>> let_error(Child&& c,
                                                                        F&&     f) {
    return {std::forward<Child>(c), std::forward<F>(f)};
}
template <class Child, class F>
let_sender<set_stopped_t, std::decay_t<Child>, std::decay_t<F>> let_stopped(Child&& c,
                                                                            F&&     f) {
    return {std::forward<Child>(c), std::forward<F>(f)};
}

// ---- when_all -------------------------------------------------------------
// Each child may have at most one value completion. If every child has one,
// the result is one value completion with every child's decayed values, in
// order; if any has none, when_all has no value completion. A child whose value
// completion is a single non-reference value constructs it straight into
// the parent's storage; any other is staged and moved in (or copied, for
// references) when all have succeeded.
template <class... Lists>
struct flatten_values;
template <class... As>
struct flatten_values<set_value_t(As...)> {
    using type = set_value_t(As...);
};
template <class... As, class... Bs, class... Rest>
struct flatten_values<set_value_t(As...), set_value_t(Bs...), Rest...>
    : flatten_values<set_value_t(As..., Bs...), Rest...> {};

using when_all_env_prop = prop<get_stop_token_t, inplace_stop_token>;
template <class Env>
using when_all_env_t = env<when_all_env_prop, Env>;

// constructed straight into the result
template <class Sig>
inline constexpr bool direct_value =
    sig_traits<Sig>::size == 1 && !sig_traits<Sig>::has_references;

template <class Env, class... Ss>
struct when_all_types {
    using env_t = when_all_env_t<Env>;
    template <class S>
    using sigs = completions_of_t<S, env_t>;
    template <class S>
    using value_list = select_t<set_value_t, sigs<S>>;
    static_assert(((size_of<value_list<Ss>> <= 1) && ...),
                  "when_all's children may have at most one value completion");
    static constexpr bool has_values = ((size_of<value_list<Ss>> == 1) && ...);
    // set_value_t() for a child with none: never used
    template <class S>
    using value_sig =
        typename std::conditional_t<size_of<value_list<S>> == 1,
                                    nth<0, value_list<S>>,
                                    std::type_identity<set_value_t()>>::type;
    using result_sig =
        typename flatten_values<typename sig_traits<value_sig<Ss>>::decayed...>::type;
    // Staged values are moved in, references copied: either may throw.
    static constexpr bool nothrow_values = [] {
        return ([]<class S>(S*) {
            using V = value_sig<S>;
            if constexpr (direct_value<V>) {
                return true;
            } else {
                return []<std::size_t... I>(std::index_sequence<I...>) {
                    return (std::is_nothrow_constructible_v<std::decay_t<arg_t<V, I>>,
                                                            arg_t<V, I>> &&
                            ...);
                }(std::make_index_sequence<sig_traits<V>::size>{});
            }
        }(static_cast<Ss*>(nullptr)) &&
                ...);
    }();
    template <class E>
    using decayed_error_sig = completion_signatures<set_error_t(std::decay_t<E>)>;
    template <class S>
    static consteval auto errors_of() {
        return exec::transform_completion_signatures(
            sigs<S>(),
            exec::ignore_completion(),
            []<class E>() { return decayed_error_sig<E>(); },
            exec::ignore_completion());
    }
    using completions = concat_t<std::conditional_t<has_values,
                                                    completion_signatures<result_sig>,
                                                    completion_signatures<>>,
                                 decltype(errors_of<Ss>())...,
                                 completion_signatures<set_stopped_t()>,
                                 eptr_unless<nothrow_values>>;
};

template <class R, class... Ss>
struct when_all_op {
    using types                    = when_all_types<env_of_t<R>, Ss...>;
    static constexpr std::size_t n = sizeof...(Ss);
    template <std::size_t I>
    using child_t = std::tuple_element_t<I, std::tuple<Ss...>>;
    template <std::size_t I>
    using value_sig = typename types::template value_sig<child_t<I>>;
    template <std::size_t I>
    using error_list = select_t<set_error_t, typename types::template sigs<child_t<I>>>;
    using result_sig = typename types::result_sig;
    enum : int { none, error, stopped };
    // Straight into our parent's storage, if there will be a result.
    template <class Sig>
    static constexpr bool direct = types::has_values && direct_value<Sig>;

    // Where child I's first value goes in the result.
    template <std::size_t I>
    static constexpr std::size_t offset = [] {
        return []<std::size_t... J>(std::index_sequence<J...>) {
            return (std::size_t(0) + ... + sig_traits<value_sig<J>>::size);
        }(std::make_index_sequence<I>{});
    }();

    template <std::size_t I>
    struct rcvr_t : operation_handle<rcvr_t<I>, when_all_op> {
        using base_t = operation_handle<rcvr_t, when_all_op>;
        using base_t::base_t;

      private:
        friend base_t;

        // Inlinable: the child is at a fixed place in when_all_op.
        template <class C>
        TH_RUNTIME_INLINE static when_all_op* parent_of(C* c) noexcept {
            return container_of<when_all_op>(
                c, [](when_all_op* p) { return &p->template part<I>().op; });
        }

        template <class Sig>
        static void* destination_for(when_all_op& self) noexcept {
            if constexpr (same_as<tag_of_t<Sig>, set_error_t>) {
                // staged: several may fail
                return self.template part<I>().errors.template destination<Sig>();
            } else if constexpr (direct<Sig>) {
                return self.template element<offset<I>>(); // into our parent's storage
            } else if constexpr (has_payload<Sig>) {
                return self.template part<I>().values.template destination<Sig>();
            } else {
                return nullptr; // nothing to stage
            }
        }

        // The children's stop token is when_all's own; the rest is the parent's.
        // (Named, not deduced: a child asks for it while when_all_op is still
        // being defined.)
        TH_INLINE static when_all_env_t<env_of_t<R>> env_for(when_all_op& self) noexcept {
            return {when_all_env_prop{self.stop_source.get_token()},
                    th::get_env(self.rcvr)};
        }

        template <class Sig>
        TH_INLINE static auto resume(when_all_op& self TH_AND_DRIVER) noexcept {
            if constexpr (same_as<tag_of_t<Sig>, set_error_t>) {
                self.template part<I>().error_index = int(index_in<Sig, error_list<I>>);
                self.fail(int(I));
                return self.stop_others(TH_PASS);
            } else if constexpr (same_as<Sig, set_stopped_t()>) {
                self.stop();
                return self.stop_others(TH_PASS);
            } else {
                self.template part<I>().has_value = true;
                return self.arrive(TH_PASS);
            }
        }
    };

    // Per child: its operation state and what it stages.
    template <std::size_t I>
    struct part_t {
        connect_result_t<child_t<I>, rcvr_t<I>> op;
        storage_for_t<error_list<I>>            errors;
        payload_storage<value_sig<I>>           values; // unused for a direct value
        int                                     error_index = -1;
        bool                                    has_value   = false;

        part_t(child_t<I>&& s, when_all_op* self)
            : op(th::connect(std::move(s), rcvr_t<I>{self})) {}
    };
    template <class>
    struct parts_t;
    template <std::size_t... I>
    struct parts_t<std::index_sequence<I...>> : part_t<I>... {
        parts_t(std::tuple<Ss...>&& ss, when_all_op* self)
            : part_t<I>(std::get<I>(std::move(ss)), self)... {}
    };

    // Stop requested of the parent is forwarded to the children, unless the
    // parent's token can't be stopped.
    using parent_token = stop_token_of_t<R>;
    static_assert(unstoppable<parent_token> || same_as<parent_token, inplace_stop_token>,
                  "only inplace_stop_token is forwarded");
    struct forward_stop {
        when_all_op* op;
#if TH_HAS_DEFERRER
        // On the requester's driver: our children's handles join its list.
        void operator()(deferrer& d) noexcept { op->stop_source.request_stop(d); }
#else
        void operator()() noexcept { op->stop_source.request_stop(); }
#endif
    };
    using on_stop_t = inplace_stop_callback<forward_stop>;
    struct no_callback {
        void reset() noexcept {}
    };

    [[no_unique_address]] receiver_member_t<R, when_all_op> rcvr;
    inplace_stop_source stop_source;
    [[no_unique_address]] std::
        conditional_t<unstoppable<parent_token>, no_callback, slot<on_stop_t>> on_stop;
    void*            result = nullptr; // our parent's storage for result_sig
    int              failed = -1;
    std::atomic<int> state{none};
    std::atomic<int> count{int(n)};
    parts_t<std::make_index_sequence<n>> parts;
#if TH_HAS_DEFERRER
    par<placement::back, when_all_op, n> launch;
#endif

    constexpr when_all_op(std::tuple<Ss...>&& ss, R r)
        : rcvr(std::move(r)), parts(std::move(ss), this) {}
    when_all_op(when_all_op&&) = delete;
    TH_CHECKS_NODES(when_all_op)

    template <std::size_t I>
    part_t<I>& part() noexcept {
        return parts;
    }
    // Child I's start, for the launch.
    template <std::size_t I>
    TH_INLINE auto child() noexcept {
        return operation_handle<connect_result_t<child_t<I>, rcvr_t<I>>>(&part<I>().op);
    }
    template <std::size_t K>
    void* element() noexcept {
        if constexpr (sig_traits<result_sig>::size == 1) {
            return result;
        } else {
            return static_cast<payload_t<result_sig>*>(result)->template address<K>();
        }
    }

    TH_INLINE auto start(TH_DRIVER) & noexcept {
        if constexpr (!unstoppable<parent_token>) {
            on_stop.emplace_from([&] {
                return on_stop_t(get_stop_token(th::get_env(rcvr)), forward_stop{this});
            });
        }
        if constexpr (types::has_values && has_payload<result_sig>) {
            result = destination_of<R, result_sig>(rcvr);
            if constexpr (sig_traits<result_sig>::size > 1) {
                ::new (result) payload_t<result_sig>; // constructs no element
            }
        }
#if TH_MODE == TH_DEFER
        // Start every child; erased leftovers go to the back of the driver's
        // list, and the last child is started in tail position.
        return launch(this);
#elif TH_MODE == TH_SLOT
        return launch(this, th_deferrer_); // the same, with what each leaves in `next`
#else
        // A fork: run what each child but the last hands back, each in a
        // nested driver.
        for_each_index<n - 1>([&]<std::size_t I>() { th::run(th::start(part<I>().op)); });
        return th::start(part<n - 1>().op);
#endif
    }

    void fail(int i) noexcept {
        if (state.exchange(error) != error) {
            failed = i;
        }
    }
    void stop() noexcept {
        int expected = none;
        state.compare_exchange_strong(expected, stopped);
    }

    // Ask the other children to stop, then arrive. Under DEFER a step: the
    // request runs on our driver, and the children it completes go to the
    // back of its list.
#if TH_MODE == TH_DEFER
    TH_INLINE deferring_handle<when_all_op> stop_others() noexcept {
        return deferring_handle<when_all_op>(this);
    }
    TH_INLINE auto defer(deferrer& d) noexcept {
        stop_source.request_stop(d);
        return arrive();
    }
#elif TH_MODE == TH_SLOT
    TH_INLINE auto stop_others(TH_DRIVER) noexcept {
        stop_source.request_stop(th_deferrer_.erased());
        return arrive(th_deferrer_);
    }
#else
    TH_INLINE auto stop_others() noexcept {
        stop_source.request_stop();
        return arrive();
    }
#endif

    // Move or copy child I's staged values into the result.
    template <std::size_t I>
    void move_in() {
        using V = value_sig<I>;
        if constexpr (!direct<V>) {
            void* staged = part<I>().values.template address<V>();
            [&]<std::size_t... J>(std::index_sequence<J...>) {
                apply_payload<V>(staged, [&](auto&&... as) {
                    (::new (element<offset<I> + J>())
                         std::decay_t<arg_t<V, J>>(static_cast<decltype(as)&&>(as)),
                     ...);
                });
            }(std::make_index_sequence<sig_traits<V>::size>{});
            destroy_payload<V>(staged);
            part<I>().has_value = false;
        }
    }

    // Abandon whatever values arrived.
    void abandon() noexcept {
        for_each_index<n>([&]<std::size_t I>() {
            using V = value_sig<I>;
            if (!part<I>().has_value) {
                return;
            }
            if constexpr (direct<V>) {
                std::destroy_at(
                    static_cast<std::decay_t<arg_t<V, 0>>*>(element<offset<I>>()));
            } else {
                destroy_payload<V>(part<I>().values.template address<V>());
            }
        });
    }

#if TH_MODE == TH_SLOT
    // Named: what a completion returns is what the parent's work returns, and
    // the parent isn't complete where this class is instantiated.
    using arrive_t = passed_on;
#else
    template <class E>
    using error_handle_t = later_t<set_error_t(std::decay_t<E>), R>;
    template <std::size_t I, class List>
    struct error_handles;
    template <std::size_t I, class... Es>
    struct error_handles<I, type_list<set_error_t(Es)...>> {
        using type = type_list<error_handle_t<Es>...>;
    };
    template <class... Lists>
    struct arrive_type;
    template <class... Hs>
    struct arrive_type<type_list<Hs...>> {
        using value_t =
            typename std::conditional_t<types::has_values,
                                        std::type_identity<later_t<result_sig, R>>,
                                        std::type_identity<no_operation>>::type;
        using eptr_t = typename std::conditional_t<
            types::nothrow_values,
            std::type_identity<no_operation>,
            std::type_identity<later_t<set_error_t(exception_ptr), R>>>::type;
        using type = common_handle_t<no_operation,
                                     value_t,
                                     later_t<set_stopped_t(), R>,
                                     eptr_t,
                                     Hs...>;
    };
    using arrive_t = typename arrive_type<decltype((
        type_list<>() + ... +
        typename error_handles<
            0,
            select_t<set_error_t, typename types::template sigs<Ss>>>::type()))>::type;
#endif

    // Hand on child I's error J, decayed.
    template <std::size_t I, std::size_t J = 0>
    TH_INLINE arrive_t pass_error(TH_DRIVER) noexcept {
        using List = error_list<I>;
        if constexpr (J == size_of<List>) {
            __builtin_unreachable();
        } else {
            if (part<I>().error_index != int(J)) {
                return pass_error<I, J + 1>(TH_PASS);
            }
            using Sig    = nth_t<J, List>;
            using E      = std::decay_t<arg_t<Sig, 0>>;
            void* staged = part<I>().errors.template address<Sig>();
            apply_payload<Sig>(staged, [&](auto&& e) {
                ::new (destination_of<R, set_error_t(E)>(rcvr))
                    E(static_cast<decltype(e)&&>(e));
            });
            destroy_payload<Sig>(staged);
            return later<set_error_t(E)>(rcvr TH_AND_PASS);
        }
    }
    // Destroy the errors staged by children other than the one handed on.
    void drop_errors(int kept) noexcept {
        for_each_index<n>([&]<std::size_t I>() {
            using List = error_list<I>;
            if (int(I) == kept || part<I>().error_index < 0) {
                return;
            }
            for_each_index<size_of<List>>([&]<std::size_t J>() {
                if (part<I>().error_index == int(J)) {
                    using Sig = nth_t<J, List>;
                    destroy_payload<Sig>(part<I>().errors.template address<Sig>());
                }
            });
        });
    }

    template <std::size_t I = 0>
    TH_INLINE arrive_t error_from(int i TH_AND_DRIVER) noexcept {
        if constexpr (I + 1 == n) {
            return pass_error<I>(TH_PASS);
        } else {
            return i == int(I) ? pass_error<I>(TH_PASS)
                               : error_from<I + 1>(i TH_AND_PASS);
        }
    }

    TH_INLINE arrive_t arrive(TH_DRIVER) noexcept {
        if (count.fetch_sub(1, std::memory_order_acq_rel) != 1) {
            return no_operation{};
        }
        return arrived(TH_PASS);
    }
    TH_JOIN arrive_t arrived(TH_DRIVER) noexcept {
        on_stop.reset(); // before completing: the parent may destroy *this
        if constexpr (!types::has_values) {
            // state can't be none: some child can't complete with a value
        } else if (state.load() == none) {
            if constexpr (types::nothrow_values) {
                for_each_index<n>([&]<std::size_t I>() { move_in<I>(); });
                return later<result_sig>(rcvr TH_AND_PASS);
            } else {
                TH_TRY {
                    for_each_index<n>([&]<std::size_t I>() { move_in<I>(); });
                    return later<result_sig>(rcvr TH_AND_PASS);
                } TH_CATCH_ALL {
                    abandon();
                    ::new (destination_of<R, set_error_t(exception_ptr)>(rcvr))
                        exception_ptr(std::current_exception());
                    return later<set_error_t(exception_ptr)>(rcvr TH_AND_PASS);
                }
            }
        }
        abandon();
        if (state.load() == stopped) {
            return later<set_stopped_t()>(rcvr TH_AND_PASS);
        }
        drop_errors(failed);
        return error_from(failed TH_AND_PASS);
    }
};

template <class... Ss>
struct when_all_sender {
    std::tuple<Ss...> children;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return typename when_all_types<Env, Ss...>::completions();
    }

    template <class R>
    constexpr when_all_op<R, Ss...> connect(R rcvr) && {
        return {std::move(children), std::move(rcvr)};
    }
};
template <class... Ss>
constexpr when_all_sender<std::decay_t<Ss>...> when_all(Ss&&... ss) {
    return {{std::forward<Ss>(ss)...}};
}

// ---- when_any ---------------------------------------------------------------
// Completes as its first child to complete with a value or an error does,
// asks the others to stop, and waits for all of them; if every child stops,
// it completes with set_stopped. Each child stages its own payload, since two
// may complete at once; the winner's is moved to the parent's destination
// when the last child arrives. Payloads must move without throwing.
//
// The launch is par_until: a child that wins inline spares later children
// their starts. The launch counts in the join (count starts at n + 1), so
// the parent can't complete while the launch is still reading the operation.
// Outside DEFER the launch runs each child in a nested driver, as when_all
// does.
template <class Env, class... Ss>
struct when_any_types {
    using env_t = when_all_env_t<Env>;
    template <class S>
    using sigs        = completions_of_t<S, env_t>;
    using completions = concat_t<sigs<Ss>..., completion_signatures<set_stopped_t()>>;
};

template <class R, class... Ss>
struct when_any_op {
    using types                    = when_any_types<env_of_t<R>, Ss...>;
    static constexpr std::size_t n = sizeof...(Ss);
    template <std::size_t I>
    using child_t = std::tuple_element_t<I, std::tuple<Ss...>>;
    template <std::size_t I>
    using list_of = as_list_t<typename types::template sigs<child_t<I>>>;

    template <std::size_t I>
    struct rcvr_t : operation_handle<rcvr_t<I>, when_any_op> {
        using base_t = operation_handle<rcvr_t, when_any_op>;
        using base_t::base_t;

      private:
        friend base_t;

        template <class C>
        TH_RUNTIME_INLINE static when_any_op* parent_of(C* c) noexcept {
            return container_of<when_any_op>(
                c, [](when_any_op* p) { return &p->template part<I>().op; });
        }

        template <class Sig>
        constexpr static void* destination_for(when_any_op& self) noexcept {
            return self.template part<I>().staged.template destination<Sig>();
        }

        TH_INLINE static when_all_env_t<env_of_t<R>> env_for(when_any_op& self) noexcept {
            return {when_all_env_prop{self.stop_source.get_token()},
                    th::get_env(self.rcvr)};
        }

        template <class Sig>
        TH_INLINE static auto resume(when_any_op& self TH_AND_DRIVER) noexcept {
            if constexpr (!same_as<Sig, set_stopped_t()>) {
                bool first = !self.won.exchange(true, std::memory_order_acq_rel);
                if (first) {
                    self.winner                   = int(I);
                    self.template part<I>().which = int(index_in<Sig, list_of<I>>);
                } else {
                    destroy_payload<Sig>(self.template part<I>().staged.template address<Sig>());
                }
                return either(
                    first,
                    [&] TH_BRANCH { return self.stop_others(TH_PASS); },
                    [&] TH_BRANCH { return self.arrive(1 TH_AND_PASS); });
            } else {
                return self.arrive(1 TH_AND_PASS);
            }
        }
    };

    template <std::size_t I>
    struct part_t {
        connect_result_t<child_t<I>, rcvr_t<I>> op;
        storage_for_t<list_of<I>>               staged;
        int                                     which = -1; // the winner's signature

        part_t(child_t<I>&& s, when_any_op* self)
            : op(th::connect(std::move(s), rcvr_t<I>{self})) {}
    };
    template <class>
    struct parts_t;
    template <std::size_t... I>
    struct parts_t<std::index_sequence<I...>> : part_t<I>... {
        parts_t(std::tuple<Ss...>&& ss, when_any_op* self)
            : part_t<I>(std::get<I>(std::move(ss)), self)... {}
    };

    using parent_token = stop_token_of_t<R>;
    static_assert(unstoppable<parent_token> || same_as<parent_token, inplace_stop_token>,
                  "only inplace_stop_token is forwarded");
    struct forward_stop {
        when_any_op* op;
#if TH_HAS_DEFERRER
        // On the requester's driver: our children's handles join its list.
        void operator()(deferrer& d) noexcept { op->stop_source.request_stop(d); }
#else
        void operator()() noexcept { op->stop_source.request_stop(); }
#endif
    };
    using on_stop_t = inplace_stop_callback<forward_stop>;
    struct no_callback {
        void reset() noexcept {}
    };

#if TH_MODE == TH_SLOT
    using arrive_t = passed_on; // as when_all's
#else
    // What arrive can hand back: nothing yet, or any completion of ours.
    template <class List>
    struct arrive_type;
    template <class... Sigs>
    struct arrive_type<type_list<Sigs...>> {
        using type = common_handle_t<no_operation, later_t<Sigs, R>...>;
    };
    using arrive_t = typename arrive_type<as_list_t<typename types::completions>>::type;
#endif

    [[no_unique_address]] receiver_member_t<R, when_any_op> rcvr;
    inplace_stop_source stop_source;
    [[no_unique_address]] std::
        conditional_t<unstoppable<parent_token>, no_callback, slot<on_stop_t>> on_stop;
    std::atomic<bool> won{false};
    int               winner = -1;
    std::atomic<int>  count{int(n) + 1}; // the children, and the launch
    parts_t<std::make_index_sequence<n>> parts;
#if TH_HAS_DEFERRER
    par_until<placement::back, when_any_op, n> launch;
#endif

    when_any_op(std::tuple<Ss...>&& ss, R r) : rcvr(std::move(r)), parts(std::move(ss), this) {}
    when_any_op(when_any_op&&) = delete;
    TH_CHECKS_NODES(when_any_op)

    template <std::size_t I>
    part_t<I>& part() noexcept {
        return parts;
    }
    // Child I's start, for the launch.
    template <std::size_t I>
    TH_INLINE auto child() noexcept {
        return operation_handle<connect_result_t<child_t<I>, rcvr_t<I>>>(&part<I>().op);
    }

    TH_INLINE auto start(TH_DRIVER) & noexcept {
        if constexpr (!unstoppable<parent_token>) {
            on_stop.emplace_from([&] {
                return on_stop_t(get_stop_token(th::get_env(rcvr)), forward_stop{this});
            });
        }
#if TH_MODE == TH_DEFER
        return launch(this);
#elif TH_MODE == TH_SLOT
        return launch(this, th_deferrer_);
#else
        int skipped = 0;
        for_each_index<n>([&]<std::size_t I>() {
            if (decided()) {
                ++skipped;
            } else {
                th::run(th::start(part<I>().op));
            }
        });
        return launched(skipped + 1);
#endif
    }

    // par_until's questions: has a child won, and the launch is done.
    TH_INLINE bool     decided() const noexcept { return won.load(std::memory_order_acquire); }
    TH_INLINE arrive_t launched(int k TH_AND_DRIVER) noexcept {
        return arrive(k TH_AND_PASS);
    }

    // Child I's payload, of its J'th signature, moved to our parent.
    template <std::size_t I, std::size_t J = 0>
    TH_INLINE arrive_t deliver(TH_DRIVER) noexcept {
        using List = list_of<I>;
        if constexpr (J == size_of<List>) {
            __builtin_unreachable();
        } else {
            if (part<I>().which != int(J)) {
                return deliver<I, J + 1>(TH_PASS);
            }
            using Sig = nth_t<J, List>;
            if constexpr (has_payload<Sig>) {
                void* staged = part<I>().staged.template address<Sig>();
                apply_payload<Sig>(staged, [&](auto&&... as) noexcept {
                    construct_payload<Sig>(destination_of<R, Sig>(rcvr),
                                           static_cast<decltype(as)&&>(as)...);
                });
                destroy_payload<Sig>(staged);
            }
            return later<Sig>(rcvr TH_AND_PASS);
        }
    }
    template <std::size_t I = 0>
    TH_INLINE arrive_t deliver_from(int i TH_AND_DRIVER) noexcept {
        if constexpr (I + 1 == n) {
            return deliver<I>(TH_PASS);
        } else {
            return i == int(I) ? deliver<I>(TH_PASS) : deliver_from<I + 1>(i TH_AND_PASS);
        }
    }

    // The winner asks the others to stop, then arrives: under DEFER a step,
    // as for when_all.
#if TH_MODE == TH_DEFER
    TH_INLINE deferring_handle<when_any_op> stop_others() noexcept {
        return deferring_handle<when_any_op>(this);
    }
    TH_INLINE arrive_t defer(deferrer& d) noexcept {
        stop_source.request_stop(d);
        return arrive(1);
    }
#elif TH_MODE == TH_SLOT
    TH_INLINE arrive_t stop_others(TH_DRIVER) noexcept {
        stop_source.request_stop(th_deferrer_.erased());
        return arrive(1, th_deferrer_);
    }
#else
    TH_INLINE arrive_t stop_others() noexcept {
        stop_source.request_stop();
        return arrive(1);
    }
#endif

    TH_INLINE arrive_t arrive(int k TH_AND_DRIVER) noexcept {
        if (count.fetch_sub(k, std::memory_order_acq_rel) != k) {
            return no_operation{};
        }
        return arrived(TH_PASS);
    }
    TH_JOIN arrive_t arrived(TH_DRIVER) noexcept {
        on_stop.reset(); // before completing: the parent may destroy *this
        if (winner < 0) {
            return later<set_stopped_t()>(rcvr TH_AND_PASS);
        }
        return deliver_from(winner TH_AND_PASS);
    }
};

template <class... Ss>
struct when_any_sender {
    std::tuple<Ss...> children;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return typename when_any_types<Env, Ss...>::completions();
    }

    template <class R>
    when_any_op<R, Ss...> connect(R rcvr) && {
        return {std::move(children), std::move(rcvr)};
    }
};
template <class... Ss>
when_any_sender<std::decay_t<Ss>...> when_any(Ss&&... ss) {
    return {{std::forward<Ss>(ss)...}};
}

// ---- repeat_until ---------------------------------------------------------
// Restarts its child until the child's value, converted to bool, is true,
// then completes with set_value_t(). The restart is a deferred start
// delivered to the child's new operation state: no scheduler, no added
// completion, no stack growth unless the mode is EAGER.
template <class Child, class R>
struct repeat_until_op {
    struct rcvr_t;
    using child_sigs = completions_of_t<Child, env_of_t<R>>;
    using value_list = select_t<set_value_t, child_sigs>;

    struct rcvr_t : operation_handle<rcvr_t, repeat_until_op> {
        using base_t = operation_handle<rcvr_t, repeat_until_op>;
        using base_t::base_t;

      private:
        friend base_t;

        // Inlinable: the child is at a fixed place in repeat_until_op.
        template <class C>
        TH_RUNTIME_INLINE static repeat_until_op* parent_of(C* c) noexcept {
            return container_of<repeat_until_op>(
                c, [](repeat_until_op* p) { return &*p->child_op; });
        }

        template <class Sig>
        constexpr static void* destination_for(repeat_until_op& self) noexcept {
            if constexpr (same_as<tag_of_t<Sig>, set_value_t>) {
                return self.flag.template destination<Sig>();
            } else {
                return destination_of<R, Sig>(self.rcvr);
            }
        }

        TH_INLINE static env_of_t<R> env_for(repeat_until_op& self) noexcept {
            return th::get_env(self.rcvr);
        }

        template <class Sig>
        TH_INLINE static auto resume(repeat_until_op& self TH_AND_DRIVER) noexcept {
            if constexpr (same_as<tag_of_t<Sig>, set_value_t>) {
                bool done =
                    apply_payload<Sig>(self.flag.template address<Sig>(), [](auto&& b) noexcept {
                        return static_cast<bool>(b);
                    });
                destroy_payload<Sig>(self.flag.template address<Sig>());
                return self.again(done TH_AND_PASS);
            } else {
                self.child_op.reset();
                return later<Sig>(self.rcvr TH_AND_PASS);
            }
        }
    };

    using child_op_t = connect_result_t<Child&&, rcvr_t>;
    static constexpr bool nothrow_connect =
        std::is_nothrow_copy_constructible_v<Child> &&
        noexcept(th::connect(std::declval<Child>(), std::declval<rcvr_t>()));

    Child                     child;
    [[no_unique_address]] receiver_member_t<R, repeat_until_op> rcvr;
    storage_for_t<value_list> flag;
    slot<child_op_t>          child_op;

    constexpr repeat_until_op(Child&& c, R r) : child(std::move(c)), rcvr(std::move(r)) {}
    repeat_until_op(repeat_until_op&&) = delete;

    // Connect a fresh child, then hand back what starting it should be: a
    // plain start from start(), a deferred one from a completion.
    template <class Start>
    TH_INLINE auto connect_then(Start how TH_AND_DRIVER) noexcept {
        auto make = [&] { return th::connect(Child(child), rcvr_t{this}); };
        if constexpr (nothrow_connect) {
            return how(child_op.emplace_from(make));
        } else {
            child_op_t* c = nullptr;
            TH_TRY {
                c = &child_op.emplace_from(make);
            } TH_CATCH_ALL {
                ::new (destination_of<R, set_error_t(exception_ptr)>(rcvr))
                    exception_ptr(std::current_exception());
            }
            return either(
                c != nullptr,
                [&] TH_BRANCH { return how(*c); },
                [&] TH_BRANCH {
                    return later<set_error_t(exception_ptr)>(rcvr TH_AND_PASS);
                });
        }
    }

#if TH_MODE == TH_SLOT
    #if !TH_SLOT_PLAIN
    // Run laps from a fresh child, until one ends without asking for another
    // from inside its start. *this may be gone by then, so a lap asks here.
    template <class D>
    TH_INLINE static passed_on run_laps(void* c, D d) noexcept {
        for (;;) {
            void*     asked  = nullptr;
            passed_on passed = static_cast<child_op_t*>(c)->start(
                d.template within<repeat_until_op>(asked));
            if (asked == nullptr) {
                return passed;
            }
            c = asked;
        }
    }

    TH_INLINE passed_on start(auto d) & noexcept {
        return connect_then([&](child_op_t& c) TH_BRANCH_ATTR { return run_laps(&c, d); },
                            d);
    }

    // If the child completed inside its start, starting another here would
    // go a level deeper each lap, so ask run_laps for it. If not, it came
    // from the driver, and this is the bottom: start it.
    template <class D>
    TH_INLINE auto again(bool done, D d) noexcept {
        child_op.reset(); // the child has completed
        return either(
            done,
            [&] TH_BRANCH { return later<set_value_t()>(rcvr, d); },
            [&] TH_BRANCH {
                return connect_then(
                    [&](child_op_t& c) TH_BRANCH_ATTR {
                        if constexpr (D::template inside<repeat_until_op>) {
                            return d.template ask<repeat_until_op>(&c);
                        } else {
                            return run_laps(&c, d);
                        }
                    },
                    d);
            });
    }
    #else
    static passed_on lap(void* c, deferrer& d) noexcept {
        return static_cast<child_op_t*>(c)->start(driver_ref<>(d));
    }
    TH_INLINE auto start(driver_ref<> d) & noexcept {
        return connect_then([&](child_op_t& c) TH_BRANCH_ATTR { return c.start(d); }, d);
    }
    // The child may have completed inside its start, and nothing says, so
    // always start the next one from the driver.
    TH_INLINE passed_on again(bool done, driver_ref<> d) noexcept {
        child_op.reset(); // the child has completed
        return either(
            done,
            [&] TH_BRANCH { return later<set_value_t()>(rcvr, d); },
            [&] TH_BRANCH {
                return connect_then([&](child_op_t& c)
                                        TH_BRANCH_ATTR { return d.set_next({&lap, &c}); },
                                    d);
            });
    }
    #endif
#else
    TH_INLINE auto start() & noexcept {
        return connect_then([](child_op_t& c) { return th::start(c); });
    }

    // again()'s type has to be named: in EAGER mode the restart nests a call
    // that ends in again() itself, so it can't be deduced. A restart returns
    // what ending does there.
    using done_t = later_t<set_value_t(), R>;
    #if TH_MODE == TH_EAGER
    using restart_t = done_t;
    #else
    using restart_t = decltype(start_later(std::declval<child_op_t&>()));
    #endif
    using again_t = std::conditional_t<
        nothrow_connect,
        common_handle_t<done_t, restart_t>,
        common_handle_t<done_t, restart_t, later_t<set_error_t(exception_ptr), R>>>;

    // One brace after both headers, so that tools that don't evaluate the
    // condition still see one function body.
    #ifdef TH_DEDUCE_AGAIN // see CMakeLists.txt
    TH_INLINE auto again(bool done) noexcept
    #else
    TH_INLINE again_t again(bool done) noexcept
    #endif
    {
        child_op.reset(); // the child has completed
        return either(
            done,
            [&] TH_BRANCH { return later<set_value_t()>(rcvr TH_AND_PASS); },
            [&] { return connect_then([](child_op_t& c) { return start_later(c); }); });
    }
#endif
};

template <class Child>
struct repeat_until_sender {
    Child child;

    template <class Env>
    static consteval auto get_completion_signatures() {
        constexpr bool nothrow =
            std::is_nothrow_copy_constructible_v<Child> && nothrow_connect<Child, Env>;
        return concat_t<completion_signatures<set_value_t()>,
                        decltype(exec::transform_completion_signatures(
                            completions_of_t<Child, Env>(), exec::ignore_completion())),
                        eptr_unless<nothrow>>();
    }

    template <class R>
    constexpr repeat_until_op<Child, R> connect(R rcvr) && {
        return {std::move(child), std::move(rcvr)};
    }
};
template <class Child>
constexpr repeat_until_sender<std::decay_t<Child>> repeat_until(Child&& c) {
    return {std::forward<Child>(c)};
}

// ---- an erased boundary ----------------------------------------------------
// The caller's continuation record: one pointer to a static table with one
// resume function and one destination function per completion signature
// (in the order the child declares them: the index is local to this
// boundary), and the one query forwarded, the stop token. The child sees
// only erased_receiver, whose completions return {table->resume[i], record}.
struct table_base {
    inplace_stop_token (*stop_token)(void*) noexcept;
};
struct record {
    const table_base* table;
#if TH_PUSH
    deferral node{}; // the completion's, in the driver's list
#endif
};
template <std::size_t N>
struct boundary_table : table_base {
    erased_handle::fn_t resume[N];
    void* (*destination[N])(void*) noexcept; // null for no payload
};

struct erased_env {
    record*                      k;
    TH_INLINE inplace_stop_token query(get_stop_token_t) const noexcept {
        return k->table->stop_token(k);
    }
};

// An optimization barrier: the record's address, as if from another TU.
// (Constant evaluation has nothing to optimize.)
template <class P>
TH_INLINE P opaque(P p) noexcept {
#if defined(__GNUC__)
    if !consteval {
        asm volatile("" : "+r"(p));
    }
#endif
    return p;
}

// A boundary's table, made once its class is complete.
template <class Op>
inline constexpr auto table_of = Op::make_table();

template <class Sigs>
struct erased_receiver {
    record* k;
    using list                     = as_list_t<Sigs>;
    static constexpr std::size_t n = size_of<list>;

    TH_INLINE erased_env get_env() const noexcept { return {k}; }
#if TH_PUSH
    TH_INLINE deferral& node() const noexcept { return k->node; }
#endif

    template <class Sig>
    constexpr void* destination() noexcept {
        return static_cast<const boundary_table<n>*>(k->table)
            ->destination[index_in<Sig, list>](k);
    }
    template <class Sig>
    TH_INLINE erased_handle complete() const noexcept {
        // returned, not called
        return {
            static_cast<const boundary_table<n>*>(k->table)->resume[index_in<Sig, list>],
            k};
    }
};

// The caller's side of a boundary: the record, its table, and the receiver.
// Whatever is on the other side sees only the record.
template <class Sigs, class R>
struct boundary_base : record {
    using list                     = as_list_t<Sigs>;
    static constexpr std::size_t n = size_of<list>;

    constexpr static boundary_base* self_of(void* k) noexcept {
        return static_cast<boundary_base*>(static_cast<record*>(k));
    }
    template <class Sig>
    static constexpr erased_result resume(TH_ERASED_PARAMS(k)) noexcept {
#if TH_MODE == TH_SLOT
        TH_FINISH_STEP(later<Sig>(self_of(k)->rcvr, TH_BOTTOM));
#else
        TH_FINISH(self_of(k)->rcvr.template complete<Sig>());
#endif
    }
    template <class Sig>
    constexpr static void* dest(void* k) noexcept {
        return destination_of<R, Sig>(self_of(k)->rcvr);
    }
    static constexpr inplace_stop_token stop_token_of(void* k) noexcept {
        if constexpr (unstoppable<stop_token_of_t<R>>) {
            return {};
        } else {
            return get_stop_token(th::get_env(self_of(k)->rcvr));
        }
    }
    static constexpr boundary_table<n> make_table() {
        boundary_table<n> t{};
        t.stop_token = &stop_token_of;
        for_each_index<n>([&]<std::size_t I>() {
            using Sig   = nth_t<I, list>;
            t.resume[I] = &resume<Sig>;
            if constexpr (has_payload<Sig>) {
                t.destination[I] = &dest<Sig>;
            }
        });
        return t;
    }

    R rcvr; // stored: a base of the operation, so not where a parent would look

    constexpr explicit boundary_base(R r) : record{&table_of<boundary_base>}, rcvr(std::move(r)) {}
    boundary_base(boundary_base&&) = delete;
};

// A boundary whose callee is in the same translation unit, behind an
// optimization barrier.
template <class Child, class R>
struct boundary_op : boundary_base<completions_of_t<Child, erased_env>, R> {
    using sigs       = completions_of_t<Child, erased_env>;
    using child_op_t = connect_result_t<Child, erased_receiver<sigs>>;

    child_op_t child;

    constexpr boundary_op(Child&& c, R r)
        : boundary_base<sigs, R>(std::move(r)),
          child(th::connect(
              std::move(c),
              erased_receiver<sigs>{opaque<record*>(static_cast<record*>(this))})) {}

    // The callee's start, as if called through an entry in another TU.
#if TH_MODE == TH_SLOT
    [[gnu::noinline]] static passed_on start_child(child_op_t* c, deferrer& d) noexcept {
        return th::start(*c, driver_ref<>(d));
    }
    TH_INLINE passed_on start(auto d) & noexcept {
        return start_child(opaque(&child), d.erased());
    }
#else
    [[gnu::noinline]] constexpr static erased_handle start_child(child_op_t* c) noexcept {
        return settle(th::start(*c));
    }
    TH_INLINE erased_handle start() & noexcept { return start_child(opaque(&child)); }
#endif
};

// A boundary whose callee is compiled separately. Callee declares its
// completion signatures, the size and alignment of its operation, and
// three entry points, defined in another translation unit:
//
//   static void          connect(void* frame, record* k, Args...) noexcept;
//   static erased_handle start(void* frame) noexcept;
//   static void          destroy(void* frame) noexcept;
//
// The caller provides the frame; the callee constructs its operation there,
// connected to an erased_receiver over the caller's record.
template <class Callee, class R>
struct remote_op : boundary_base<typename Callee::sigs, R> {
    alignas(Callee::align) std::byte frame[Callee::size];

    template <class... Args>
    remote_op(R r, Args... args) : boundary_base<typename Callee::sigs, R>(std::move(r)) {
        Callee::connect(frame, this, args...);
    }
    ~remote_op() { Callee::destroy(frame); }

    TH_INLINE erased_handle start() & noexcept { return Callee::start(frame); }
};

template <class Callee, class... Args>
struct remote_sender {
    std::tuple<Args...> args;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return typename Callee::sigs();
    }

    template <class R>
    remote_op<Callee, R> connect(R rcvr) && {
        return std::apply(
            [&](Args... as) { return remote_op<Callee, R>(std::move(rcvr), as...); },
            args);
    }
};
template <class Callee, class... Args>
remote_sender<Callee, std::decay_t<Args>...> remote(Args&&... args) {
    return {{std::forward<Args>(args)...}};
}

template <class Child>
struct boundary_sender {
    Child child;

    // What the child declares against the erased environment, whatever ours.
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completions_of_t<Child, erased_env>();
    }

    template <class R>
    constexpr boundary_op<Child, R> connect(R rcvr) && {
        return {std::move(child), std::move(rcvr)};
    }
};
template <class Child>
constexpr boundary_sender<std::decay_t<Child>> erase_boundary(Child&& c) {
    return {std::forward<Child>(c)};
}

// ---- a root: where the asynchronous world ends --------------------------
template <class Sigs, class Token = never_stop_token>
struct root_state {
    using list = as_list_t<Sigs>;
    storage_for_t<list> storage;
    int                 which = -1; // which completion arrived
    Token               token;      // here, where the root's completions run

    root_state()             = default;
    root_state(root_state&&) = delete;
    constexpr ~root_state() {
        for_each_index<size_of<list>>([&]<std::size_t I>() {
            if (which == int(I)) {
                using Sig = nth_t<I, list>;
                destroy_payload<Sig>(storage.template address<Sig>());
            }
        });
    }

    template <class Sig>
    constexpr bool has() const noexcept {
        if constexpr ((index_in<Sig, list>) < size_of<list>) {
            return which == int(index_in<Sig, list>);
        } else {
            return false;
        }
    }
    template <class Sig>
    constexpr payload_t<Sig>& get() noexcept {
        return *static_cast<payload_t<Sig>*>(storage.template address<Sig>());
    }
    bool stopped() const noexcept { return has<set_stopped_t()>(); }
    bool failed() const noexcept {
        bool f = false;
        for_each_index<size_of<list>>([&]<std::size_t I>() {
            f = f || (which == int(I) && same_as<tag_of_t<nth_t<I, list>>, set_error_t>);
        });
        return f;
    }
};

// Move-only, as the standard allows, so that nothing here can copy a
// receiver.
template <class Sigs, class Token = never_stop_token>
struct root_rcvr : operation_handle<root_rcvr<Sigs, Token>, root_state<Sigs, Token>> {
    using state_t = root_state<Sigs, Token>;
    using base_t  = operation_handle<root_rcvr, state_t>;

    constexpr explicit root_rcvr(state_t* s) noexcept : base_t(s) {}
    root_rcvr(root_rcvr&&) noexcept = default;
    root_rcvr(const root_rcvr&)     = delete;

  private:
    friend base_t;

    TH_INLINE static auto env_for(root_state<Sigs, Token>& self) noexcept {
        if constexpr (unstoppable<Token>) {
            return empty_env{};
        } else {
            return prop<get_stop_token_t, Token>{self.token};
        }
    }

    template <class Sig>
    constexpr static void* destination_for(root_state<Sigs, Token>& self) noexcept {
        return self.storage.template destination<Sig>();
    }

    template <class Sig>
    TH_INLINE static no_operation resume(state_t& self TH_AND_DRIVER) noexcept {
        self.which = int(index_in<Sig, typename state_t::list>);
        return {};
    }
};

template <class Token>
using root_env_t =
    std::conditional_t<unstoppable<Token>, empty_env, prop<get_stop_token_t, Token>>;

// Connect s to a root, run it to completion on this thread, then call
// use(state). Everything here completes inline; nothing waits. The root's
// environment has a stop token if one is given.
template <class S, class Use, class Token = never_stop_token>
constexpr void run_root(S&& s, Use use, Token token = {}) {
    using Sigs = completions_of_t<S, root_env_t<Token>>;
    root_state<Sigs, Token> st;
    st.token = token;
    auto op  = th::connect(std::forward<S>(s), root_rcvr<Sigs, Token>{&st});
    th::run_start(op);
    use(st);
}

// ---- bulk -----------------------------------------------------------------
// For a value completion, calls f(i, args...) for each i in [0, shape), with
// lvalues of the values, then completes with them. The values are where the
// receiver wants them from the start: the child constructs them at the
// receiver's destination, f works on them there, and nothing is moved. The
// execution policy is accepted and ignored: the calls are made in order, on
// the completing thread.
// Whether f(i, args...) can't throw, with lvalues of a value completion's
// arguments.
template <class F, class Shape, class Sig>
inline constexpr bool bulk_nothrow = false;
template <class F, class Shape, class... As>
inline constexpr bool bulk_nothrow<F, Shape, set_value_t(As...)> =
    std::is_nothrow_invocable_v<F&, Shape, std::remove_reference_t<As>&...>;

template <class Child, class Shape, class F, class R>
struct bulk_op {
    using child_sigs = completions_of_t<Child, env_of_t<R>>;

    struct rcvr_t : operation_handle<rcvr_t, bulk_op> {
        using base_t = operation_handle<rcvr_t, bulk_op>;
        using base_t::base_t;

      private:
        friend base_t;

        // Inlinable: the child is at a fixed place in bulk_op.
        template <class C>
        TH_RUNTIME_INLINE static bulk_op* parent_of(C* c) noexcept {
            return container_of<bulk_op>(c, [](bulk_op* p) { return &p->child; });
        }

        template <class Sig>
        static void* destination_for(bulk_op& self) noexcept {
            return destination_of<R, Sig>(self.rcvr);
        }
        TH_INLINE static env_of_t<R> env_for(bulk_op& self) noexcept {
            return th::get_env(self.rcvr);
        }

        template <class Sig>
        TH_INLINE static auto resume(bulk_op& self) noexcept {
            if constexpr (same_as<tag_of_t<Sig>, set_value_t>) {
                return self.template run<Sig>();
            } else {
                return later<Sig>(self.rcvr);
            }
        }
    };

    Shape                           shape;
    F                               f;
    [[no_unique_address]] receiver_member_t<R, bulk_op> rcvr;
    connect_result_t<Child, rcvr_t> child;

    bulk_op(Child&& c, Shape s, F fn, R r)
        : shape(s),
          f(std::move(fn)),
          rcvr(std::move(r)),
          child(th::connect(std::move(c), rcvr_t(this))) {}
    bulk_op(bulk_op&&) = delete;

    TH_INLINE auto start() & noexcept { return th::start(child); }

    template <class Sig>
    TH_INLINE auto run() noexcept {
        void* p     = destination_of<R, Sig>(rcvr);
        auto  calls = [&] {
            apply_payload<Sig>(p, [&](auto&&... as) {
                for (Shape i = 0; i < shape; ++i) {
                    f(i, as...);
                }
            });
        };
        if constexpr (bulk_nothrow<F, Shape, Sig>) {
            calls();
            return later<Sig>(rcvr);
        } else {
            bool ok = true;
            TH_TRY {
                calls();
            } TH_CATCH_ALL {
                destroy_payload<Sig>(p); // before the error takes its place
                ::new (destination_of<R, set_error_t(exception_ptr)>(rcvr))
                    exception_ptr(std::current_exception());
                ok = false;
            }
            return either(
                ok,
                [&] { return later<Sig>(rcvr); },
                [&] { return later<set_error_t(exception_ptr)>(rcvr); });
        }
    }
};

template <class Child, class Shape, class F>
struct bulk_sender {
    Child child;
    Shape shape;
    F     f;

    template <class Env>
    static consteval auto get_completion_signatures() {
        using sigs             = completions_of_t<Child, Env>;
        constexpr bool nothrow = []<class... S>(type_list<S...>) {
            return (bulk_nothrow<F, Shape, S> && ...);
        }(select_t<set_value_t, sigs>());
        return concat_t<sigs, eptr_unless<nothrow>>();
    }

    template <class R>
    bulk_op<Child, Shape, F, R> connect(R rcvr) && {
        return {std::move(child), shape, std::move(f), std::move(rcvr)};
    }
};
template <class Child, class Policy, class Shape, class F>
bulk_sender<std::decay_t<Child>, Shape, std::decay_t<F>>
bulk(Child&& c, Policy&&, Shape shape, F&& f) {
    return {std::forward<Child>(c), shape, std::forward<F>(f)};
}

// ---- into_variant ---------------------------------------------------------
// Turns the child's value completions into one, set_value_t(V), where V is a
// variant with a tuple of decayed values per value completion. The child's
// values are staged here, then the variant is constructed in place at the
// receiver's destination.
template <class Sig>
struct values_tuple;
template <class... As>
struct values_tuple<set_value_t(As...)> {
    using type                    = std::tuple<std::decay_t<As>...>;
    static constexpr bool nothrow = std::is_nothrow_constructible_v<type, As...>;
};

template <class List>
struct variant_of;
template <class... S>
struct variant_of<type_list<S...>> {
    using type                    = std::variant<typename values_tuple<S>::type...>;
    static constexpr bool nothrow = (values_tuple<S>::nothrow && ...);
};

template <class Child, class R>
struct into_variant_op {
    using child_sigs = completions_of_t<Child, env_of_t<R>>;
    using value_list = select_t<set_value_t, child_sigs>;
    using variant_t  = typename variant_of<value_list>::type;
    using out_sig    = set_value_t(variant_t);

    struct rcvr_t : operation_handle<rcvr_t, into_variant_op> {
        using base_t = operation_handle<rcvr_t, into_variant_op>;
        using base_t::base_t;

      private:
        friend base_t;

        // Inlinable: the child is at a fixed place in into_variant_op.
        template <class C>
        TH_RUNTIME_INLINE static into_variant_op* parent_of(C* c) noexcept {
            return container_of<into_variant_op>(
                c, [](into_variant_op* p) { return &p->child; });
        }

        template <class Sig>
        static void* destination_for(into_variant_op& self) noexcept {
            if constexpr (same_as<tag_of_t<Sig>, set_value_t>) {
                return self.staged.template destination<Sig>();
            } else {
                return destination_of<R, Sig>(self.rcvr);
            }
        }
        TH_INLINE static env_of_t<R> env_for(into_variant_op& self) noexcept {
            return th::get_env(self.rcvr);
        }

        template <class Sig>
        TH_INLINE static auto resume(into_variant_op& self) noexcept {
            if constexpr (same_as<tag_of_t<Sig>, set_value_t>) {
                return self.template wrap<Sig>();
            } else {
                return later<Sig>(self.rcvr);
            }
        }
    };

    [[no_unique_address]] receiver_member_t<R, into_variant_op> rcvr;
    storage_for_t<value_list>       staged;
    connect_result_t<Child, rcvr_t> child;

    into_variant_op(Child&& c, R r)
        : rcvr(std::move(r)), child(th::connect(std::move(c), rcvr_t(this))) {}
    into_variant_op(into_variant_op&&) = delete;

    TH_INLINE auto start() & noexcept { return th::start(child); }

    template <class Sig>
    TH_INLINE auto wrap() noexcept {
        constexpr std::size_t I    = index_in<Sig, value_list>;
        void*                 p    = staged.template address<Sig>();
        auto                  make = [&] {
            apply_payload<Sig>(p, [&](auto&&... as) {
                ::new (destination_of<R, out_sig>(rcvr))
                    variant_t(std::in_place_index<I>, static_cast<decltype(as)&&>(as)...);
            });
        };
        if constexpr (values_tuple<Sig>::nothrow) {
            make();
            destroy_payload<Sig>(p);
            return later<out_sig>(rcvr);
        } else {
            bool ok = true;
            TH_TRY {
                make();
            } TH_CATCH_ALL {
                ::new (destination_of<R, set_error_t(exception_ptr)>(rcvr))
                    exception_ptr(std::current_exception());
                ok = false;
            }
            destroy_payload<Sig>(p);
            return either(
                ok,
                [&] { return later<out_sig>(rcvr); },
                [&] { return later<set_error_t(exception_ptr)>(rcvr); });
        }
    }
};

template <class Child>
struct into_variant_sender {
    Child child;

    template <class Env>
    static consteval auto get_completion_signatures() {
        using sigs   = completions_of_t<Child, Env>;
        using values = select_t<set_value_t, sigs>;
        static_assert(size_of<values> > 0, "into_variant needs a value completion");
        using V = variant_of<values>;
        return concat_t<completion_signatures<set_value_t(typename V::type)>,
                        to_sigs_t<select_t<set_error_t, sigs>>,
                        to_sigs_t<select_t<set_stopped_t, sigs>>,
                        eptr_unless<V::nothrow>>();
    }

    template <class R>
    into_variant_op<Child, R> connect(R rcvr) && {
        return {std::move(child), std::move(rcvr)};
    }
};
template <class Child>
into_variant_sender<std::decay_t<Child>> into_variant(Child&& c) {
    return {std::forward<Child>(c)};
}

} // namespace th
