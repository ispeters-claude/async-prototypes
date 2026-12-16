// What a completion carries, and where it is constructed.
//
// A completion Tag(As...) is delivered in two steps: its payload is
// constructed at the receiver's destination for that signature, then the
// completion is delivered (handle.hpp). The payload is:
//
//   no arguments          nothing (no destination)
//   one argument A        an A, or for a reference A, the address of what it
//                         refers to
//   several arguments     values<...>, one aggregate per signature, its
//                         elements as above (D4471's unnamed aggregate)
//
// The consumer gets the arguments back in their declared value categories:
// an A as A&&, a T& as T&, a T&& as T&&.
//
// Signatures are stdexec::completion_signatures lists; senders compute them
// with get_completion_signatures<Env>().
#pragma once
#include "handle.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <new>
#include <tuple>
#include <type_traits>
#include <utility>

namespace th {

// ---- Signatures -----------------------------------------------------------
template <class Sig>
struct sig_traits;
template <class Tag, class... As>
struct sig_traits<Tag(As...)> {
    using tag                                   = Tag;
    using args                                  = std::tuple<As...>;
    static constexpr std::size_t size           = sizeof...(As);
    static constexpr bool        has_references = (std::is_reference_v<As> || ...);
    using decayed                               = Tag(std::decay_t<As>...);
};
template <class Sig>
using tag_of_t = typename sig_traits<Sig>::tag;
template <class Sig, std::size_t I>
using arg_t = std::tuple_element_t<I, typename sig_traits<Sig>::args>;

// Tag() for void, else Tag(U).
template <class Tag, class U>
struct result_sig {
    using type = Tag(U);
};
template <class Tag>
struct result_sig<Tag, void> {
    using type = Tag();
};
template <class Tag, class U>
using result_sig_t = typename result_sig<Tag, U>::type;

template <class S, class Env>
using completions_of_t =
    decltype(std::remove_cvref_t<S>::template get_completion_signatures<Env>());

using eptr_sigs = completion_signatures<set_error_t(std::exception_ptr)>;
template <bool Nothrow>
using eptr_unless = std::conditional_t<Nothrow, completion_signatures<>, eptr_sigs>;

template <class... Lists>
using concat_t = decltype(exec::concat_completion_signatures(Lists()...));

template <class Sig>
using decayed_t = typename sig_traits<Sig>::decayed;

// Lists of signatures as type_lists, and what's in them.
template <class Sigs>
struct as_list;
template <class... S>
struct as_list<completion_signatures<S...>> {
    using type = type_list<S...>;
};
template <class Sigs>
using as_list_t = typename as_list<Sigs>::type;

template <class... A, class... B>
type_list<A..., B...> operator+(type_list<A...>, type_list<B...>);

template <class Tag, class List>
struct select_tag;
template <class Tag, class... S>
struct select_tag<Tag, type_list<S...>> {
    using type = decltype((
        type_list<>() + ... +
        std::conditional_t<std::same_as<tag_of_t<S>, Tag>, type_list<S>, type_list<>>()));
};
// The signatures in a completion_signatures list that have this tag.
template <class Tag, class Sigs>
using select_t = typename select_tag<Tag, as_list_t<Sigs>>::type;

// A type_list of signatures as a completion_signatures list.
template <class List>
struct to_sigs;
template <class... S>
struct to_sigs<type_list<S...>> {
    using type = completion_signatures<S...>;
};
template <class List>
using to_sigs_t = typename to_sigs<List>::type;

template <class Sig, class List>
inline constexpr std::size_t index_in = 0;
template <class Sig, class First, class... Rest>
inline constexpr std::size_t index_in<Sig, type_list<First, Rest...>> =
    std::same_as<Sig, First> ? 0 : 1 + index_in<Sig, type_list<Rest...>>;

template <class List>
inline constexpr std::size_t size_of = 0;
template <class... S>
inline constexpr std::size_t size_of<type_list<S...>> = sizeof...(S);

template <std::size_t I, class List>
struct nth;
template <std::size_t I, class... S>
struct nth<I, type_list<S...>> {
    using type = std::tuple_element_t<I, std::tuple<S...>>;
};
template <std::size_t I, class List>
using nth_t = typename nth<I, List>::type;

// Call f.template operator()<I>() for each I < N; the results are ignored.
template <std::size_t N, class F>
constexpr void for_each_index(F&& f) {
    [&]<std::size_t... I>(std::index_sequence<I...>) {
        (f.template operator()<I>(), ...);
    }(std::make_index_sequence<N>{});
}

// ---- Payloads -------------------------------------------------------------
template <class A>
using stored_t =
    std::conditional_t<std::is_reference_v<A>, std::remove_reference_t<A>*, A>;

template <class T>
union uninit {
    constexpr uninit() noexcept {}
    constexpr ~uninit() {}
    T value;
};

// The aggregate of several values: each element is constructed in place, on
// its own; the whole is destroyed together.
template <class... Ts>
class values {
  public:
    constexpr values() noexcept {} // constructs no element
    values(values&&) = delete;
    constexpr ~values() { destroy(std::index_sequence_for<Ts...>{}); }

    template <std::size_t I>
    constexpr auto& get() noexcept {
        return std::get<I>(elems_).value;
    }
    template <std::size_t I>
    constexpr void* address() noexcept {
        return std::addressof(std::get<I>(elems_).value);
    }

  private:
    template <std::size_t... I>
    constexpr void destroy(std::index_sequence<I...>) noexcept {
        (std::destroy_at(std::addressof(get<I>())), ...);
    }
    std::tuple<uninit<Ts>...> elems_;
};

template <class Sig>
struct payload;
template <class Tag>
struct payload<Tag()> {
    using type = void;
};
template <class Tag, class A>
struct payload<Tag(A)> {
    using type = stored_t<A>;
};
template <class Tag, class A, class B, class... Cs>
struct payload<Tag(A, B, Cs...)> {
    using type = values<stored_t<A>, stored_t<B>, stored_t<Cs>...>;
};
template <class Sig>
using payload_t = typename payload<Sig>::type;
template <class Sig>
inline constexpr bool has_payload = !std::is_void_v<payload_t<Sig>>;

template <class T>
struct size_align {
    static constexpr std::size_t size = sizeof(T), align = alignof(T);
};
template <>
struct size_align<void> {
    static constexpr std::size_t size = 1, align = 1;
};
template <class Sig>
inline constexpr std::size_t payload_size = size_align<payload_t<Sig>>::size;
template <class Sig>
inline constexpr std::size_t payload_align = size_align<payload_t<Sig>>::align;

// What a payload_storage holds for a signature that carries nothing.
struct no_payload {};
template <class Sig>
using member_t = std::conditional_t<has_payload<Sig>, payload_t<Sig>, no_payload>;

// Storage for one object at a time, of any of these types: one union member
// per type, nested. Each member is a real object of its type, so
// constructing there through a void* is allowed in a constant expression,
// as it isn't into bytes. Payload storage is one; an operation that connects
// one of several children in place is another.
template <class... Ts>
union union_members;
template <>
union union_members<> {
    constexpr union_members() noexcept {}
};
template <class T, class... Ts>
union union_members<T, Ts...> {
    constexpr union_members() noexcept {}
    constexpr ~union_members() {}

    // The I-th member's address, to construct there. A constant expression
    // can't reach into a nested union that has no active member, so there
    // the nested unions on the way are activated first. Nothing may be alive
    // in the storage then: a destination is asked for before its payload is
    // constructed, and after any earlier payload has been destroyed.
    template <std::size_t I>
    TH_INLINE void* destination() noexcept {
        if constexpr (I == 0) {
            return &head;
        } else {
            if consteval {
                std::construct_at(&tail);
            }
            return tail.template destination<I - 1>();
        }
    }
    // The I-th member's address, where a payload is alive.
    template <std::size_t I>
    TH_INLINE void* address() noexcept {
        if constexpr (I == 0) {
            return &head;
        } else {
            return tail.template address<I - 1>();
        }
    }

    T                     head;
    union_members<Ts...> tail;
};

// Storage for one payload at a time, of any of these signatures. Which one
// is there is the business of whoever uses it: usually the completion that
// arrives says so. Each signature has its own address, as a union member of
// its payload's type; they all start where the storage does.
template <class... Sigs>
class payload_storage {
  public:
    // Where Sig's payload is to be constructed.
    template <class Sig>
    TH_INLINE void* destination() noexcept {
        return members_.template destination<index_of<Sig>()>();
    }
    // Where Sig's payload is, once it's been constructed.
    template <class Sig>
    TH_INLINE void* address() noexcept {
        return members_.template address<index_of<Sig>()>();
    }

  private:
    template <class Sig>
    static consteval std::size_t index_of() noexcept {
        constexpr std::size_t i = pack_index<Sig, Sigs...>();
        static_assert(i < sizeof...(Sigs), "no storage for this signature");
        return i;
    }

    union_members<member_t<Sigs>...> members_;
};
template <class List>
struct storage_for;
template <class... S>
struct storage_for<type_list<S...>> {
    using type = payload_storage<S...>;
};
template <class List>
using storage_for_t = typename storage_for<List>::type;

// Store one argument of declared type A at p.
template <class A, class X>
TH_INLINE void store_at(void* p, X&& x) {
    if constexpr (std::is_reference_v<A>) {
        ::new (p) stored_t<A>(std::addressof(x));
    } else {
        ::new (p) A(std::forward<X>(x));
    }
}

template <class Sig, class X>
inline constexpr bool nothrow_store =
    std::is_reference_v<Sig> || std::is_nothrow_constructible_v<Sig, X>;

template <class Sig, class... Xs>
inline constexpr bool nothrow_payload = [] {
    if constexpr (sig_traits<Sig>::size != sizeof...(Xs)) {
        return false;
    } else {
        return []<std::size_t... I>(std::index_sequence<I...>) {
            return (nothrow_store<arg_t<Sig, I>, Xs> && ...);
        }(std::index_sequence_for<Xs...>{});
    }
}();

// Destroy the first `built` elements of an aggregate of several values, last
// first: what was constructed before an element's construction threw.
template <class V, std::size_t... I>
TH_INLINE void
destroy_first(V& v, std::size_t built, std::index_sequence<I...>) noexcept {
    constexpr std::size_t n = sizeof...(I);
    ((n - 1 - I < built ? std::destroy_at(std::addressof(v.template get<n - 1 - I>()))
                        : void()),
     ...);
}

// Construct Sig's payload at p from one expression per argument. If an
// element's construction throws, the elements already constructed are
// destroyed before the exception propagates, and nothing is left at p.
template <class Sig, class... Xs>
TH_INLINE void construct_payload(void* p, Xs&&... xs) {
    constexpr std::size_t n = sig_traits<Sig>::size;
    static_assert(n == sizeof...(Xs));
    if constexpr (n == 1) {
        (store_at<arg_t<Sig, 0>>(p, std::forward<Xs>(xs)), ...);
    } else if constexpr (n > 1) {
        auto*       v     = ::new (p) payload_t<Sig>;
        auto        refs  = std::forward_as_tuple(std::forward<Xs>(xs)...);
        std::size_t built = 0;
        TH_TRY {
            [&]<std::size_t... I>(std::index_sequence<I...>) {
                ((store_at<arg_t<Sig, I>>(v->template address<I>(),
                                          std::get<I>(std::move(refs))),
                  ++built),
                 ...);
            }(std::make_index_sequence<n>{});
        } TH_CATCH_ALL {
            destroy_first(*v, built, std::make_index_sequence<n>{});
            TH_RETHROW;
        }
    }
}

// Construct the payload of a signature with at most one argument from g()'s
// result, so that an immovable result is constructed in place. With no
// argument, just call g.
template <class Sig, class G>
TH_INLINE void construct_payload_from(void* p, G&& g) {
    if constexpr (sig_traits<Sig>::size == 0) {
        std::forward<G>(g)();
    } else {
        static_assert(sig_traits<Sig>::size == 1);
        using A = arg_t<Sig, 0>;
        if constexpr (std::is_reference_v<A>) {
            A r = std::forward<G>(g)();
            ::new (p) stored_t<A>(std::addressof(r));
        } else {
            ::new (p) A(std::forward<G>(g)());
        }
    }
}

template <class A, class S>
TH_INLINE decltype(auto) unstore(S& s) noexcept {
    if constexpr (std::is_reference_v<A>) {
        return static_cast<A>(*s);
    } else {
        return static_cast<A&&>(s);
    }
}

// Call f with Sig's arguments, from its payload at p, in their declared
// value categories.
template <class Sig, class F>
TH_INLINE decltype(auto) apply_payload(void* p, F&& f) {
    constexpr std::size_t n = sig_traits<Sig>::size;
    if constexpr (n == 0) {
        return std::invoke(std::forward<F>(f));
    } else if constexpr (n == 1) {
        return std::invoke(std::forward<F>(f),
                           unstore<arg_t<Sig, 0>>(*static_cast<payload_t<Sig>*>(p)));
    } else {
        auto& v = *static_cast<payload_t<Sig>*>(p);
        return [&]<std::size_t... I>(std::index_sequence<I...>) -> decltype(auto) {
            return std::invoke(std::forward<F>(f),
                               unstore<arg_t<Sig, I>>(v.template get<I>())...);
        }(std::make_index_sequence<n>{});
    }
}

// Call f with lvalues of a payload's elements (no references in Sig).
template <class Sig, class F>
TH_INLINE decltype(auto) apply_lvalues(void* p, F&& f) {
    static_assert(!sig_traits<Sig>::has_references);
    constexpr std::size_t n = sig_traits<Sig>::size;
    if constexpr (n == 0) {
        return std::invoke(std::forward<F>(f));
    } else if constexpr (n == 1) {
        return std::invoke(std::forward<F>(f), *static_cast<payload_t<Sig>*>(p));
    } else {
        auto& v = *static_cast<payload_t<Sig>*>(p);
        return [&]<std::size_t... I>(std::index_sequence<I...>) -> decltype(auto) {
            return std::invoke(std::forward<F>(f), v.template get<I>()...);
        }(std::make_index_sequence<n>{});
    }
}

template <class Sig>
TH_INLINE void destroy_payload(void* p) noexcept {
    if constexpr (has_payload<Sig>) {
        std::destroy_at(static_cast<payload_t<Sig>*>(p));
    }
}

template <class F, class Sig>
struct apply_result;
template <class F, class Tag, class... As>
struct apply_result<F, Tag(As...)> {
    using type                    = std::invoke_result_t<F, As...>;
    static constexpr bool nothrow = std::is_nothrow_invocable_v<F, As...>;
};
template <class F, class Sig>
using apply_result_t = typename apply_result<F, Sig>::type;

// The same with lvalues of the arguments (as apply_lvalues calls F).
template <class F, class Sig>
struct lvalue_apply;
template <class F, class Tag, class... As>
struct lvalue_apply<F, Tag(As...)> {
    using type                    = std::invoke_result_t<F, As&...>;
    static constexpr bool nothrow = std::is_nothrow_invocable_v<F, As&...>;
};
template <class F, class Sig>
inline constexpr bool nothrow_apply = apply_result<F, Sig>::nothrow;

// ---- Originating completions ----------------------------------------------
template <class R, class Sig>
TH_INLINE void* destination_of(R& r) noexcept {
    return r.template destination<Sig>();
}
// An operation's inlined receiver, named by the R it stands for.
template <class R, class Sig, class Self>
TH_INLINE void* destination_of(inlined_receiver<R, Self>& r) noexcept {
    return r.template destination<Sig>();
}

// Construct the payload, if there is one, then deliver. Forwarding a
// completion whose payload a child already constructed is later<Sig>(rcvr)
// alone.
//
// TH_SET_VALUE_CPO: this is the defaulted completion function. A receiver
// that would rather be handed the values takes them (accept<Sig>(xs...)),
// and for any other the payload is constructed where the receiver says and
// the completion delivered. Without the switch every receiver gets the
// default.
#ifndef TH_SET_VALUE_CPO
    #define TH_SET_VALUE_CPO 0
#endif
#if TH_SET_VALUE_CPO && TH_MODE == TH_SLOT
    #error "TH_SET_VALUE_CPO isn't written for SLOT"
#endif
template <class Sig, class R, class... Xs>
TH_INLINE auto complete_with(R& rcvr TH_AND_DRIVER, Xs&&... xs) noexcept {
    static_assert(nothrow_payload<Sig, Xs...>);
#if TH_SET_VALUE_CPO
    if constexpr (requires { rcvr.template accept<Sig>(std::forward<Xs>(xs)...); }) {
        return rcvr.template accept<Sig>(std::forward<Xs>(xs)...);
    } else
#endif
    {
#if TH_MODE == TH_SLOT
        // `next` runs when we've returned, so it can be named before there's
        // anything for it to find, and then nothing has to keep the deferrer
        // across the call for the destination.
        if constexpr (has_payload<Sig> && completes_through_next<R, Sig>) {
            later<Sig>(rcvr, th_deferrer_);
            construct_payload<Sig>(destination_of<R, Sig>(rcvr), std::forward<Xs>(xs)...);
            return;
        }
#endif
        if constexpr (has_payload<Sig>) {
            construct_payload<Sig>(destination_of<R, Sig>(rcvr), std::forward<Xs>(xs)...);
        }
        return later<Sig>(rcvr TH_AND_PASS);
    }
}

// As complete_with, but if constructing the payload may throw, an exception
// becomes set_error_t(exception_ptr).
template <class Sig, class R, class... Xs>
TH_INLINE auto try_complete_with(R& rcvr TH_AND_DRIVER, Xs&&... xs) noexcept {
    if constexpr (nothrow_payload<Sig, Xs...>) {
        return complete_with<Sig>(rcvr TH_AND_PASS, std::forward<Xs>(xs)...);
    } else {
        bool ok = true;
        TH_TRY {
            construct_payload<Sig>(destination_of<R, Sig>(rcvr), std::forward<Xs>(xs)...);
        } TH_CATCH_ALL {
            ::new (destination_of<R, set_error_t(std::exception_ptr)>(rcvr))
                std::exception_ptr(std::current_exception());
            ok = false;
        }
        return either(
            ok,
            [&] TH_BRANCH { return later<Sig>(rcvr TH_AND_PASS); },
            [&] TH_BRANCH {
                return later<set_error_t(std::exception_ptr)>(rcvr TH_AND_PASS);
            });
    }
}

template <class R, class... Xs>
TH_INLINE auto set_value(R& rcvr TH_AND_DRIVER, Xs&&... xs) noexcept {
    return try_complete_with<set_value_t(std::decay_t<Xs>...)>(rcvr TH_AND_PASS,
                                                               std::forward<Xs>(xs)...);
}
template <class R, class E>
TH_INLINE auto set_error(R& rcvr TH_AND_DRIVER, E&& e) noexcept {
    return try_complete_with<set_error_t(std::decay_t<E>)>(rcvr TH_AND_PASS,
                                                           std::forward<E>(e));
}
template <class R>
TH_INLINE auto set_stopped(R& rcvr TH_AND_DRIVER) noexcept {
    return complete_with<set_stopped_t()>(rcvr TH_AND_PASS);
}

} // namespace th
