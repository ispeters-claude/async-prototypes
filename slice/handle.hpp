// Typed and erased operation handles.
//
// Every transfer of control in the protocol starts an operation or completes
// a receiver. A handle is such a transfer, deferred:
//
//   operation_handle<Op>              typed: start Op
//   operation_handle<R, Tag(Args...)> typed: complete a receiver of type R
//                                     with Tag(Args...)
//   operation_handle<>                erased: two words, {function, data}
//   no_operation                      typed: there is nothing to run
//   choice<Hs...>                     typed (VARIANT mode only): one of
//                                     several typed handles, with an index
//                                     saying which
//
// A typed handle's type names the code it runs, so a chain of typed handles
// can be followed, and inlined, at compile time. Its data is one pointer to
// the operation state that code runs against, and operation states are
// immovable: the operation being started, or the operation that contains
// the receiver being completed. The receiver itself is never copied: a
// receiver needn't be copyable, and it lives in the child, which may be gone
// by the time the handle runs.
//
// A receiver of type R derives from operation_handle<R, Op>, where Op is the
// operation that contains it. That base holds the Op*, and it alone: R
// writes only private static functions of Op&. The base's complete<Sig>()
// makes the handle for Sig without running anything; the handle, when run,
// calls R's resume<Sig>(Op&), which does the work. A receiver writes
// resume, destination_for<Sig>(Op&) and env_for(Op&), but never complete,
// so it can't do its operation's work before the child has returned.
// Completions carry no values: a value is constructed at the receiver's
// destination before the completion is delivered. Where a child's place in
// Op is fixed, R can also be made again from the child's address
// (parent_of), and the child needn't store it (TH_INLINE_RECEIVERS).
//
// Where two different typed handles meet (a branch that may complete either
// way), the common type is the erased handle, or in VARIANT mode a choice of
// every typed handle that can come back. Following a chain stops at an
// erased handle, at no_operation, or at a type already seen (a cycle). A
// typed handle whose own chain can come back to it heads a loop of known
// types, which runs as a loop. run() loops over erased handles until there
// is nothing left.
#pragma once

#include <algorithm>
#include <cassert>
#include <concepts>
#include <exception>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <tuple>
#include <type_traits>
#include <utility>
#ifdef TH_CHECK_NODES
    #include <cstdio>
    #include <cstdlib>
    #include <mutex>
    #include <set>
#endif

// With TH_CONSTEXPR_ALL, constexpr too, so that everything here can run in a
// constant expression; since C++23 a constexpr function needn't always be
// able to. Off by default: Clang instantiates a constexpr function's body as
// soon as it's named, so following a chain from inside a start whose type is
// being deduced instantiates the whole chain at once, and some compositions
// then reach into an operation that is still being defined (repeat_until over
// then(when_all), for one). GCC builds them either way. The constant-
// evaluation checks turn it on.
#ifdef TH_CONSTEXPR_ALL
    #define TH_CONSTEXPR constexpr
#else
    #define TH_CONSTEXPR
#endif
#if defined(__GNUC__)
    #define TH_INLINE TH_CONSTEXPR inline __attribute__((always_inline))
    #define TH_RUNTIME_INLINE inline __attribute__((always_inline))
    // Before a lambda's parameters (C++23, P2173): Clang won't otherwise
    // always inline a visitor that captures the deferrer.
    #define TH_LAMBDA_INLINE [[gnu::always_inline]]
#else
    #define TH_LAMBDA_INLINE
    #define TH_INLINE TH_CONSTEXPR inline
    #define TH_RUNTIME_INLINE inline
#endif
// TH_RUNTIME_INLINE: the same, but never constant-evaluated, for code that
// finds an object by address arithmetic (container_of, below). Clang
// instantiates a constexpr function's body as soon as it's named, and these
// are named while the class they find is still incomplete.

// Storage that is constructed into before it is read, such as the bytes an
// async stack is carved from. C++26 makes reading an uninitialized automatic
// variable erroneous rather than undefined, and GCC implements that by
// filling such variables when they're declared; [[indeterminate]] opts out.
// Without it, GCC 16 zeroes a root's 4 KB stack on every call.
#if defined(__has_cpp_attribute)
    #if __has_cpp_attribute(indeterminate)
        #define TH_INDETERMINATE [[indeterminate]]
    #endif
#endif
#ifndef TH_INDETERMINATE
    #define TH_INDETERMINATE
#endif

// Exceptions, where there are any. With -fno-exceptions every function here
// is in effect noexcept: a try block runs as a plain block and its handler
// is unreachable.
#if defined(__cpp_exceptions)
    #define TH_TRY try
    #define TH_CATCH_ALL catch (...)
    #define TH_RETHROW throw
    #define TH_THROW(...) throw __VA_ARGS__
#else
    #define TH_TRY if (true)
    #define TH_CATCH_ALL else
    #define TH_RETHROW std::terminate()
    #define TH_THROW(...) std::terminate()
#endif

// How deferred deliveries are made (see later() below). Each program is
// built with one mode.
#define TH_EAGER 0   // deliver at once, nesting calls, as C++26 does
#define TH_ERASED 1  // defer every delivery as an erased handle
#define TH_TYPED 2   // defer every delivery as a typed handle
#define TH_VARIANT 3 // as TYPED, but a branch is a choice of typed handles
#define TH_DEFER 4   // as VARIANT, and running an erased handle takes the
                     // driver's deferrer: a step can leave work for later
#define TH_SLOT \
    5 // no handle is returned: every start and completion takes
      // the deferrer. A step calls a successor whose type it
      // knows, as C++26 does, and leaves any other in the
      // deferrer's one `next` entry. What it returns is an empty
      // token, passed_on, only so that forgetting to say what
      // follows doesn't compile cleanly
#ifndef TH_MODE
    #define TH_MODE TH_TYPED
#endif

// Modes whose drivers keep a deferral list.
#define TH_HAS_DEFERRER (TH_MODE == TH_DEFER || TH_MODE == TH_SLOT)

// SLOT's extra parameter, for code written once for every mode: empty in the
// others, so that their code is what it was. TH_DRIVER and TH_PASS are a
// function's only parameter and argument; the TH_AND_ forms follow others.
// TH_CAPTURE names it in a lambda that doesn't capture by default. It's a
// driver_ref, whose type also says which loops' starts we're inside.
//
// TH_BRANCH follows a lambda's introducer, and TH_BRANCH_ATTR its
// parameters, where the lambda is a branch of either(). SLOT does its work in
// there, where the others choose a handle, and Clang may then leave the
// lambda out of line: a closure in memory and a call, for an `if`.
//
// TH_AND_DEFERRER and TH_AND_PASS_DEFERRER are for a function whose type is
// fixed, such as a function's entry: the deferrer alone.
//
// TH_SLOT_PLAIN: starts and completions aren't templates. What they're passed
// says nothing of loops, so a loop always restarts through the driver.
#ifndef TH_SLOT_PLAIN
    #define TH_SLOT_PLAIN 0
#endif
// TH_PUSH (with SLOT): PUSH, the other way to leave a successor with the driver.
// There is no `next`: a completion through an erased receiver goes to the front
// of the list, in a node in the record it completes. A measurement only.
#ifndef TH_PUSH
    #define TH_PUSH 0
#endif
#if TH_MODE == TH_SLOT
    #if TH_SLOT_PLAIN
        #define TH_DRIVER_TYPE ::th::driver_ref<>
    #else
        #define TH_DRIVER_TYPE auto
    #endif
    #define TH_DRIVER [[maybe_unused]] TH_DRIVER_TYPE th_deferrer_
    #define TH_AND_DRIVER , [[maybe_unused]] TH_DRIVER_TYPE th_deferrer_
    #define TH_DRIVER_AND [[maybe_unused]] TH_DRIVER_TYPE th_deferrer_,
    #define TH_PASS_AND th_deferrer_,
    #define TH_AND_DEFERRER , [[maybe_unused]] ::th::deferrer& th_deferrer_
    #define TH_AND_PASS_DEFERRER , th_deferrer_.erased()
    #define TH_PASS th_deferrer_
    #define TH_AND_PASS , th_deferrer_
    #define TH_CAPTURE &th_deferrer_
    #define TH_AND_CAPTURE , &th_deferrer_
    #define TH_BRANCH_ATTR __attribute__((always_inline))
    // A join's completion, which each child's may turn out to be. In the other
    // modes it returns a handle; here it runs everything that follows, so
    // inlined it would be copied into every child, and nested joins would
    // multiply.
    #ifndef TH_JOIN_INLINE
        #define TH_JOIN_INLINE 0 // 1: as it was, for measuring
    #endif
    #if TH_JOIN_INLINE
        #define TH_JOIN TH_INLINE
    #else
        #define TH_JOIN [[gnu::noinline]]
    #endif
    #define TH_BRANCH () TH_BRANCH_ATTR
#else
    #define TH_DRIVER
    #define TH_AND_DRIVER
    #define TH_DRIVER_AND
    #define TH_PASS_AND
    #define TH_AND_DEFERRER
    #define TH_AND_PASS_DEFERRER
    #define TH_PASS
    #define TH_AND_PASS
    #define TH_CAPTURE
    #define TH_AND_CAPTURE
    #define TH_BRANCH_ATTR
    #define TH_JOIN TH_INLINE
    #define TH_BRANCH
#endif

namespace th {
// TH_COUNT_LIST (a measurement): how many nodes all lists hold, the most
// they have held, and how many steps (handles run) every driver has run.
// Single-threaded use only. Any mode: the ambient release uses it too.
#ifdef TH_COUNT_LIST
namespace list_count {
inline long queued = 0, high_water = 0, steps = 0;
inline void reset() noexcept { queued = high_water = steps = 0; }
} // namespace list_count
    #define TH_COUNT_PUSH()                                                            \
        do {                                                                           \
            if !consteval {                                                            \
                if (++::th::list_count::queued > ::th::list_count::high_water) {       \
                    ::th::list_count::high_water = ::th::list_count::queued;           \
                }                                                                      \
            }                                                                          \
        } while (false)
    #define TH_COUNT_POP()                                                             \
        do {                                                                           \
            if !consteval {                                                            \
                --::th::list_count::queued;                                            \
            }                                                                          \
        } while (false)
    #define TH_COUNT_STEP() (++::th::list_count::steps)
#else
    #define TH_COUNT_PUSH() ((void)0)
    #define TH_COUNT_POP() ((void)0)
    #define TH_COUNT_STEP() ((void)0)
#endif
} // namespace th

// In an operation that owns deferral nodes: with TH_CHECK_NODES in DEFER, a
// destructor that checks none of them is queued (see deferral, below).
#if TH_HAS_DEFERRER && defined(TH_CHECK_NODES)
    #define TH_CHECKS_NODES(T)                                                         \
        constexpr ~T() {                                                               \
            if !consteval {                                                            \
                ::th::node_check::none_in(this, sizeof(*this), #T);                    \
            }                                                                          \
        }
#else
    #define TH_CHECKS_NODES(T)
#endif

// DEFER or SLOT with guaranteed tail calls between erased handles (TH_TAIL=1):
// an erased handle's function jumps to the next erased handle instead of
// returning it to the trampoline, or leaving it in `next`. Trusted where the red team found it
// working: x86-64, i386 and AArch64. The stack is bounded either way; the
// tail call only saves the trip back to the loop.
#if TH_HAS_DEFERRER && defined(TH_TAIL) && TH_TAIL
    // (A CUDA device compile sees the host's macros too: not there.)
    #if (defined(__x86_64__) || defined(__i386__) || defined(__aarch64__)) && \
        !defined(__NVPTX__) && !defined(__CUDA_ARCH__)
        #if defined(__clang__)
            #define TH_MUSTTAIL [[clang::musttail]]
        #elif defined(__GNUC__) && __GNUC__ >= 15
            #define TH_MUSTTAIL [[gnu::musttail]]
        #endif
    #endif
    #ifndef TH_MUSTTAIL
        #error "TH_TAIL: no guaranteed tail calls on this compiler and target"
    #endif
#endif

#include <exec/completion_signatures.hpp>

namespace th {

// The completion tags and lists of signatures are stdexec's.
using stdexec::set_error_t;
using stdexec::set_stopped_t;
using stdexec::set_value_t;
template <class... Sigs>
using completion_signatures = stdexec::completion_signatures<Sigs...>;

template <class... Ts>
class operation_handle;
class deferrer;
struct no_operation;

#if TH_MODE == TH_SLOT
// What a start or a completion returns in SLOT: that its successor has been
// run, or named, or that it has none yet. It's empty, so returning it costs
// nothing. Only naming a successor in `next` makes one, or saying that there
// is none (no_operation); so a step that forgets its successor has nothing to
// return, and one that names two drops a token, and the compiler warns of
// both.
//
// The two types also say whether `next` should have been written. Nothing may
// rely on that for more than speed.
class [[nodiscard]] passed_on {
  public:
    constexpr passed_on(no_operation) noexcept;

  private:
    friend class deferrer;
    constexpr passed_on() noexcept = default;
};
#endif

// What following code has of its driver: the deferrer itself (only in
// DEFER), or nothing. Code that runs inside a start, such as a function's
// entry, follows without one; a step that needs the deferrer is then handed
// back erased, and the driver runs it next, with its list.
struct no_deferrer {};

// The erased handle: returned in two registers on x86-64 and AArch64. In
// DEFER its function takes the driver's deferrer too.
template <>
class [[nodiscard]] operation_handle<> {
  public:
#if TH_MODE == TH_DEFER
    using fn_t = operation_handle (*)(void*, deferrer&) noexcept;
#elif TH_MODE == TH_SLOT
    using fn_t = passed_on (*)(void*, deferrer&) noexcept;
#else
    using fn_t = operation_handle (*)(void*) noexcept;
#endif

    constexpr operation_handle() noexcept = default;
    constexpr operation_handle(fn_t fn, void* data) noexcept : fn_(fn), data_(data) {}

    constexpr explicit operator bool() const noexcept { return fn_ != nullptr; }
#if TH_MODE == TH_DEFER && defined(TH_RETURNED)
    constexpr operation_handle operator()(deferrer& d) const noexcept; // see accumulator
#elif TH_MODE == TH_DEFER
    constexpr operation_handle operator()(deferrer& d) const noexcept { return fn_(data_, d); }
#elif TH_MODE == TH_SLOT
    constexpr passed_on operator()(deferrer& d) const noexcept { return fn_(data_, d); }
#else
    constexpr operation_handle operator()() const noexcept { return fn_(data_); }
#endif

    constexpr fn_t  fn() const noexcept { return fn_; }
    constexpr void* data() const noexcept { return data_; }

    friend bool operator==(operation_handle, operation_handle) = default;

  private:
    fn_t  fn_   = nullptr;
    void* data_ = nullptr;
};

using erased_handle = operation_handle<>;

// An erased handle's function, written once for every mode:
//
//   static erased_handle f(TH_ERASED_PARAMS(data)) noexcept {
//       erased_handle e = TH_SETTLE(some typed handle);
//       TH_CONTINUE(e);
//   }
//
// In DEFER it takes the driver's deferrer and follows with it, and with
// TH_TAIL it ends in a guaranteed tail call to e, whose function has the
// same prototype. A macro because a guaranteed tail call has to be written
// in the function whose frame it replaces.
//
// Where the two lines are all there is, they're TH_FINISH(some typed
// handle), and the function returns erased_result. SLOT has only that form:
// it runs the handle and returns the token.
#if TH_MODE == TH_SLOT
    #define TH_ERASED_PARAMS(data) void *data, ::th::deferrer &th_deferrer_
// TH_FINISH_STEP is the same, for a step that takes a driver_ref: where the
// argument says TH_BOTTOM, it gets one that names no loops.
    #define TH_FINISH(...) TH_FINISH_STEP(::th::settle((__VA_ARGS__), TH_BOTTOM))
    #define TH_BOTTOM ::th::driver_ref<>(th_deferrer_)
    #ifdef TH_MUSTTAIL
        #define TH_FINISH_STEP(...)                                                    \
            do {                                                                       \
                if constexpr (::th::is_none<decltype(__VA_ARGS__)>) {                  \
                    return __VA_ARGS__; /* never writes `next` */                      \
                } else {                                                               \
                    (void)(__VA_ARGS__);                                               \
                    ::th::erased_handle e = th_deferrer_.take_next();                  \
                    if (!e) {                                                          \
                        return ::th::no_operation{};                                   \
                    }                                                                  \
                    TH_MUSTTAIL return e.fn()(e.data(), th_deferrer_);                 \
                }                                                                      \
            } while (false)
    #else
        #define TH_FINISH_STEP(...) return (__VA_ARGS__)
    #endif
using erased_result = passed_on;
#else
using erased_result = erased_handle;
    #define TH_FINISH(...)                        \
        erased_handle e = TH_SETTLE(__VA_ARGS__); \
        TH_CONTINUE(e)
#endif
#if TH_MODE == TH_DEFER
    #define TH_ERASED_PARAMS(data) void* data, ::th::deferrer& th_deferrer_
    #define TH_SETTLE(...) ::th::settle((__VA_ARGS__), th_deferrer_)
    #ifdef TH_MUSTTAIL
        #define TH_CONTINUE(e)                                                         \
            do {                                                                       \
                if (!(e)) {                                                            \
                    return ::th::erased_handle{};                                      \
                }                                                                      \
                TH_MUSTTAIL return (e).fn()((e).data(), th_deferrer_);                 \
            } while (false)
    #else
        #define TH_CONTINUE(e) return (e)
    #endif
#elif TH_MODE != TH_SLOT
    #define TH_ERASED_PARAMS(data) void* data
    #define TH_SETTLE(...) ::th::settle(__VA_ARGS__)
    #define TH_CONTINUE(e) return (e)
#endif

#if TH_MODE == TH_SLOT // a token there: dropping one may mean completing twice
struct [[nodiscard]] no_operation {
#else
struct no_operation {
#endif
    constexpr operator erased_handle() const noexcept { return {}; }
};

#if TH_MODE == TH_SLOT
constexpr passed_on::passed_on(no_operation) noexcept {}
#endif

template <class H>
inline constexpr bool is_erased = std::same_as<H, erased_handle>;
template <class H>
inline constexpr bool is_none = std::same_as<H, no_operation>;

// A step that uses its driver's deferrer (DEFER only).
template <class H>
inline constexpr bool is_deferring = false;

#if TH_HAS_DEFERRER
// ---- Deferral ---------------------------------------------------------------
// One entry in a driver's list: a continuation to run once the current chain
// runs out. It lives in an operation state, which stays alive until the
// continuation has run. Untemplated: nothing typed ever reads it.
struct deferral {
    deferral*     next = nullptr;
    erased_handle then;
};

// TH_CHECK_NODES (a debug check): every node in any driver's list is
// registered, and an operation that owns nodes checks, as it's destroyed,
// that none of its bytes is a queued node. A node may hold only work of the
// operation it lives in, which can't end before that work has run; an
// operation destroyed with a queued node breaks that.
    #ifdef TH_CHECK_NODES
namespace node_check {
inline std::mutex& mu() {
    static std::mutex m;
    return m;
}
inline std::set<const void*>& queued() {
    static std::set<const void*> s;
    return s;
}
inline void link(const deferral* n) noexcept {
    std::lock_guard l(mu());
    queued().insert(n);
}
inline void unlink(const deferral* n) noexcept {
    std::lock_guard l(mu());
    queued().erase(n);
}
// Fails if a queued node lies in [p, p + size).
inline void none_in(const void* p, std::size_t size, const char* what) noexcept {
    std::lock_guard l(mu());
    auto it = queued().lower_bound(p);
    if (it != queued().end() &&
        static_cast<const std::byte*>(*it) < static_cast<const std::byte*>(p) + size) {
        std::fprintf(stderr, "TH_CHECK_NODES: %s destroyed with a queued node\n", what);
        std::abort();
    }
}
} // namespace node_check
        #define TH_NODE_LINK(n)                                                        \
            do {                                                                       \
                if !consteval {                                                        \
                    ::th::node_check::link(n);                                         \
                }                                                                      \
            } while (false)
        #define TH_NODE_UNLINK(n)                                                      \
            do {                                                                       \
                if !consteval {                                                        \
                    ::th::node_check::unlink(n);                                       \
                }                                                                      \
            } while (false)
    #else
        #define TH_NODE_LINK(n) ((void)0)
        #define TH_NODE_UNLINK(n) ((void)0)
    #endif


// Deferrals in order, first to last, with constant-time verbs at both ends.
// A node is a list of one; splicing is the general verb.
class deferral_list {
  public:
    constexpr deferral_list() noexcept = default;
    deferral_list(const deferral_list&) = delete; // tail_ may point into it

    constexpr bool empty() const noexcept { return head_ == nullptr; }

    constexpr void push_back(deferral& n) noexcept {
        TH_NODE_LINK(&n);
        TH_COUNT_PUSH();
        n.next = nullptr;
        *tail_ = &n;
        tail_  = &n.next;
    }
    constexpr void push_front(deferral& n) noexcept {
        TH_NODE_LINK(&n);
        TH_COUNT_PUSH();
        n.next = head_;
        if (head_ == nullptr) {
            tail_ = &n.next;
        }
        head_ = &n;
    }
    // Move all of o's nodes here, after ours or before them; o is left empty.
    constexpr void splice_back(deferral_list& o) noexcept {
        if (o.empty()) {
            return;
        }
        *tail_ = o.head_;
        tail_  = o.tail_;
        o.clear();
    }
    constexpr void splice_front(deferral_list& o) noexcept {
        if (o.empty()) {
            return;
        }
        *o.tail_ = head_;
        if (head_ == nullptr) {
            tail_ = o.tail_;
        }
        head_ = o.head_;
        o.clear();
    }
    constexpr deferral* pop_front() noexcept {
        deferral* n = head_;
        if (n != nullptr) {
            TH_NODE_UNLINK(n);
            TH_COUNT_POP();
            head_ = n->next;
            if (head_ == nullptr) {
                tail_ = &head_;
            }
        }
        return n;
    }

  private:
    constexpr void clear() noexcept {
        head_ = nullptr;
        tail_ = &head_;
    }

    deferral*  head_ = nullptr;
    deferral** tail_ = &head_;
};

// What running a handle sees of its driver: its list, to add to at either
// end, and nothing else. In particular it can't run a nested driver, the one
// thing that would let the stack grow.
//
//   front: work that holds something others wait on (a gate it now owns, a
//          frame on a shared LIFO allocator), so it isn't idle behind
//          unrelated work
//   back:  fairness, and yields
//
// TH_RETURNED: the returned form of the store (Ganz, Friedman and Wand's §4,
// each step returning its new threads to the trampoline), for measuring
// against this one. An erased call gives its callee a fresh accumulator, in
// the caller's frame as a large return value would be, and splices what the
// callee left there into the driver's list once it returns: its front list
// before ours, its back list after. The list is then two lists, front and
// back, so that splicing keeps placement exact. The callee can't see the
// driver's context token (nothing is passed down), so an accumulator's is
// null.
class deferrer {
  public:
    deferrer(const deferrer&)            = delete;
    deferrer& operator=(const deferrer&) = delete;

#ifdef TH_RETURNED
    TH_INLINE void push_back(deferral& n) noexcept { back_.push_back(n); }
    TH_INLINE void push_front(deferral& n) noexcept { front_.push_front(n); }
    TH_INLINE void splice_back(deferral_list& l) noexcept { back_.splice_back(l); }
    TH_INLINE void splice_front(deferral_list& l) noexcept { front_.splice_front(l); }
#else
    TH_INLINE void push_back(deferral& n) noexcept { list_.push_back(n); }
    TH_INLINE void push_front(deferral& n) noexcept { list_.push_front(n); }
    TH_INLINE void splice_back(deferral_list& l) noexcept { list_.splice_back(l); }
    TH_INLINE void splice_front(deferral_list& l) noexcept { list_.splice_front(l); }
#endif

    #if TH_MODE == TH_SLOT
    // What runs as soon as this step returns, before anything in the list.
    // A chain has one immediate successor, so there is one entry, and a step
    // that finds it full has named a second (checked with TH_CHECK_NODES).
    #if TH_PUSH
    TH_INLINE passed_on set_next(erased_handle h, deferral& n) noexcept {
        n.then = h;
        push_front(n);
        return passed_on();
    }
    TH_INLINE erased_handle take_next() noexcept { return {}; }
    #else
    TH_INLINE passed_on set_next(erased_handle h) noexcept {
        #ifdef TH_CHECK_NODES
        if !consteval {
            if (next_fn_ != nullptr) {
                std::fprintf(stderr, "TH_CHECK_NODES: `next` written while full\n");
                std::abort();
            }
        }
        #endif
        next_fn_   = h.fn();
        next_data_ = h.data();
        return passed_on();
    }
    // What's in `next`, emptied; or an empty handle. For the driver, and for a
    // launcher, which runs several chains in one step: it must take what each
    // start but the last leaves, or the next start would write over it.
    TH_INLINE erased_handle take_next() noexcept {
        if (next_fn_ == nullptr) {
            return {};
        }
        erased_handle e(next_fn_, next_data_);
        next_fn_ = nullptr;
        return e;
    }
    #endif
    #endif

    // The execution resource the driver runs: an opaque token, or null for
    // unknown. Equal tokens mean the same resource; a finer token only costs
    // reschedules, a coarser one would be unsound.
    TH_INLINE const void* context() const noexcept { return context_; }

  protected:
    constexpr explicit deferrer(const void* context = nullptr) noexcept : context_(context) {}
    ~deferrer() = default;

    #ifdef TH_RETURNED
    TH_INLINE deferral* pop_front() noexcept {
        deferral* n = front_.pop_front();
        return n != nullptr ? n : back_.pop_front();
    }
    // Take what a callee returned: its front before ours, its back after.
    TH_INLINE void absorb(deferrer& o) noexcept {
        front_.splice_front(o.front_);
        back_.splice_back(o.back_);
    }
    friend class operation_handle<>;

    deferral_list front_, back_;
    #else
    TH_INLINE deferral* pop_front() noexcept { return list_.pop_front(); }

    deferral_list list_;
    #endif
    // Whether nothing is left to run, if the compiler can tell. A driver asks
    // alone, before its loop, so that where a start has completed inside
    // itself the driver itself is dropped.
    TH_INLINE bool known_idle() const noexcept {
    #ifdef TH_RETURNED
        return false;
    #else
        bool idle = list_.empty();
        #if TH_MODE == TH_SLOT && !TH_PUSH
        idle = idle && next_fn_ == nullptr;
        #endif
        return __builtin_constant_p(idle) && idle;
    #endif
    }

    #if TH_MODE == TH_SLOT && !TH_PUSH
    erased_handle::fn_t next_fn_ = nullptr;
    void*               next_data_; // only if next_fn_ isn't null
    #endif
    const void* context_;
};

    #ifdef TH_RETURNED
// What a callee returns its deferrals in.
class accumulator : public deferrer {
  public:
    constexpr accumulator() noexcept : deferrer(nullptr) {}
};

constexpr erased_handle erased_handle::operator()(deferrer& d) const noexcept {
    accumulator   acc;
    erased_handle next = fn_(data_, acc);
    d.absorb(acc);
    return next;
}
    #endif

    #if TH_MODE == TH_DEFER
template <class H>
TH_INLINE erased_handle settle(H h, deferrer& d) noexcept;
    #endif

    #if TH_MODE == TH_SLOT
// What a start or a completion is passed: the driver's deferrer, and the
// loops whose child's start we're inside of. A loop adds itself when it starts
// a child (within), with somewhere on its own frame to ask for another lap;
// everything typed passes that along. So when the child completes, the type
// says whether it did so inside its start: if it did, the loop asks its own
// frame for a lap (ask), and if not, the driver ran the completion, and this
// is the bottom of the stack. The driver starts again with no loops.
//
// With everything inlined, the places to ask are locals, and cost nothing.
//
// Dropping a loop from the type would let the stack grow, so it can't be done
// by accident: only erased(), for a function whose type is fixed and whose
// completions come back through the driver, gives up the type.
template <class... Loops>
class driver_ref {
  public:
    TH_INLINE void push_back(deferral& n) const noexcept { d_->push_back(n); }
    TH_INLINE void push_front(deferral& n) const noexcept { d_->push_front(n); }
    template <class... Node>
    TH_INLINE passed_on set_next(erased_handle h, Node&... n) const noexcept {
        return d_->set_next(h, n...);
    }

    template <class Loop>
    static constexpr bool inside = (std::same_as<Loop, Loops> || ...);

    // This, inside a start by Loop, which looks in `asked` when it returns. If
    // an operation of the same type is already here, it has ended: only
    // its successor can be starting this one.
    template <class Loop>
    TH_INLINE constexpr auto within(void*& asked) const noexcept {
        if constexpr (inside<Loop>) {
            driver_ref r               = *this;
            r.asked_[index_of<Loop>()] = &asked;
            return r;
        } else {
            return driver_ref<Loops..., Loop>(*this, &asked);
        }
    }
    // Ask Loop for another lap, of the child at c.
    template <class Loop>
    TH_INLINE no_operation ask(void* c) const noexcept {
        *asked_[index_of<Loop>()] = c;
        return {};
    }

    TH_INLINE const void* context() const noexcept { return d_->context(); }

    TH_INLINE constexpr deferrer& erased() const noexcept { return *d_; }

  private:
    template <class...>
    friend class driver_ref;

    template <class... Outer>
    TH_INLINE constexpr driver_ref(const driver_ref<Outer...>& o, void** asked) noexcept
        : d_(o.d_) {
        if constexpr (sizeof...(Outer) != 0) {
            for (std::size_t i = 0; i < sizeof...(Outer); ++i) {
                asked_[i] = o.asked_[i];
            }
        }
        asked_[sizeof...(Outer)] = asked;
    }
    template <class Loop>
    static consteval std::size_t index_of() {
        std::size_t i = 0;
        (void)((std::same_as<Loop, Loops> || (++i, false)) || ...);
        return i;
    }

    deferrer* d_;
    void**    asked_[sizeof...(Loops)];
};
template <>
class driver_ref<> {
  public:
    TH_INLINE constexpr explicit driver_ref(deferrer& d) noexcept : d_(&d) {}

    TH_INLINE void push_back(deferral& n) const noexcept { d_->push_back(n); }
    TH_INLINE void push_front(deferral& n) const noexcept { d_->push_front(n); }
    template <class... Node>
    TH_INLINE passed_on set_next(erased_handle h, Node&... n) const noexcept {
        return d_->set_next(h, n...);
    }

    template <class Loop>
    static constexpr bool inside = false;

    template <class Loop>
    TH_INLINE constexpr auto within(void*& asked) const noexcept {
        return driver_ref<Loop>(*this, &asked);
    }
    TH_INLINE const void* context() const noexcept { return d_->context(); }

    TH_INLINE constexpr deferrer& erased() const noexcept { return *d_; }

  private:
    template <class...>
    friend class driver_ref;

    deferrer* d_;
};

template <class H, class... Loops>
TH_INLINE auto settle(H h, driver_ref<Loops...> d) noexcept;

// SLOT's driver: runs h, then `next` for as long as a step leaves one, then
// the list from the front, until both are empty.
class trampoline : deferrer {
  public:
    constexpr explicit trampoline(const void* context = nullptr) noexcept
        : deferrer(context) {}

    template <class H>
    TH_INLINE void run(H h) noexcept {
        deferrer& d = *this;
        if constexpr (std::same_as<H, erased_handle>) {
            if (h) {
                TH_COUNT_STEP();
                (void)h(d);
            }
        } else {
            (void)h(driver_ref<>(d));
        }
        if (known_idle()) {
            return;
        }
        for (;;) {
            while (erased_handle e = take_next()) {
                TH_COUNT_STEP();
                (void)e(d);
            }
            deferral* n = pop_front();
            if (n == nullptr) {
                return;
            }
            TH_COUNT_STEP();
            (void)n->then(d); // a queued node always has work
        }
    }
};
    #endif
#endif // TH_HAS_DEFERRER

#if TH_MODE == TH_DEFER
// Runs handles: the chain it's given, then its list from the front, until
// both are empty. Every place that runs handles owns one. Code holding only
// a deferrer& can add to the list but can't run a driver.
class trampoline : deferrer {
  public:
    // context: the token of the resource this driver runs, or null.
    constexpr explicit trampoline(const void* context = nullptr) noexcept
        : deferrer(context) {}

    template <class H>
    TH_INLINE void run(H h) noexcept {
        deferrer&     d = *this;
        erased_handle e = settle(h, d);
        if (bool none = !e; __builtin_constant_p(none) && none && known_idle()) {
            return;
        }
        for (;;) {
            while (e) {
                TH_COUNT_STEP();
                e = e(d);
            }
            deferral* n = pop_front();
            if (n == nullptr) {
                return;
            }
            TH_COUNT_STEP();
            e = n->then(d); // a queued node always has work
        }
    }
};

// A step that uses the deferrer: running it calls f->defer(d), which adds to
// the driver's list and returns whatever runs next, typed or not. One handle
// for every such step: a fork, a yield, a launch, a gate's release.
template <class F>
class [[nodiscard]] deferring_handle {
  public:
    TH_INLINE explicit deferring_handle(F* f) noexcept : f_(f) {}

    TH_INLINE decltype(auto) operator()(deferrer& d) const noexcept { return f_->defer(d); }

    constexpr operator erased_handle() const noexcept {
        return {&thunk, static_cast<void*>(f_)};
    }

  private:
    static constexpr erased_handle thunk(TH_ERASED_PARAMS(data)) noexcept {
        erased_handle e = TH_SETTLE(deferring_handle(static_cast<F*>(data)));
        TH_CONTINUE(e);
    }

    F* f_;
};
template <class F>
inline constexpr bool is_deferring<deferring_handle<F>> = true;
#endif

#if TH_HAS_DEFERRER
// ---- The vocabulary ---------------------------------------------------------
enum class placement { front, back };

template <placement P>
TH_INLINE void defer_at(deferrer& d, deferral& n) noexcept {
    if constexpr (P == placement::back) {
        d.push_back(n);
    } else {
        d.push_front(n);
    }
}
#endif

#if TH_MODE == TH_DEFER

// seq<P>: run first now, and later once the chain first starts has run out,
// deferred at P. The step's storage, in the operation state of whoever
// sequences: its node, and first, which may be typed so that it's followed
// inline. It pushes later before running first, so nested sequences keep
// their laters in the order they were reached.
template <placement P, class First = erased_handle>
class seq {
  public:
    constexpr seq() noexcept {}

    TH_INLINE deferring_handle<seq> operator()(First first, erased_handle later) noexcept {
        std::construct_at(&first_, first);
        node_.then = later;
        return deferring_handle<seq>(this);
    }

    TH_INLINE First defer(deferrer& d) noexcept {
        if constexpr (P == placement::back) {
            d.push_back(node_);
        } else {
            d.push_front(node_);
        }
        return first_;
    }

  private:
    deferral node_;
    union {
        First first_;
    };
};

// seq_deferred<PFirst, PLater>: as seq, for a first that is another
// operation's work, such as a gate's next waiter. Following an operation's
// handles may return only that operation's own work, because whoever follows
// it (a launch, say) keeps what's returned in a node of its own, and a node
// may hold only work of the operation it lives in. So first isn't returned:
// it's deferred at PFirst in its own node, which lives in the operation
// whose work it is, and later at PLater in ours. The step returns nothing.
// Where both placements allow it, first runs before later; with first at
// the back and later at the front, later runs first.
template <placement PFirst = placement::front, placement PLater = placement::back>
class seq_deferred {
  public:
    constexpr seq_deferred() noexcept : pending_{} {}

    // first: a node holding the other operation's work, already set.
    TH_INLINE deferring_handle<seq_deferred> operator()(deferral& first,
                                                        erased_handle later) noexcept {
        pending_ = {&first, later};
        return deferring_handle<seq_deferred>(this);
    }

    TH_INLINE no_operation defer(deferrer& d) noexcept {
        auto [first, later]             = pending_; // from here on there's only the node
        std::construct_at(&node_)->then = later;
        if constexpr (PLater == placement::front) {
            d.push_front(node_);
            defer_at<PFirst>(d, *first);
        } else {
            defer_at<PFirst>(d, *first);
            d.push_back(node_);
        }
        return {};
    }

  private:
    struct pending {
        deferral*     first;
        erased_handle later;
    };
    union {
        pending  pending_; // until the step runs
        deferral node_;    // from then on, in the driver's list
    };
};

// defer_and<P>: defer other, a node holding another operation's work, at P,
// and carry on with then, our own work (a gate's competitive succession:
// wake the heir for later, continue now). Storage: the node's address and
// then.
template <placement P = placement::back>
class defer_and {
  public:
    constexpr defer_and() noexcept {}

    TH_INLINE deferring_handle<defer_and> operator()(deferral& other, erased_handle then) noexcept {
        other_ = &other;
        then_  = then;
        return deferring_handle<defer_and>(this);
    }

    TH_INLINE erased_handle defer(deferrer& d) noexcept {
        erased_handle then = then_; // nothing reads *this once other is queued
        defer_at<P>(d, *other_);
        return then;
    }

  private:
    deferral*     other_ = nullptr;
    erased_handle then_;
};

// par<P>: start every child now; whatever a child leaves erased runs later,
// deferred at P. Each child but the last is followed inline, here; the last
// is started in tail position, and nothing touches *this after it, so the
// step is a fold with each child's index in the instruction pointer. The
// storage: a node per child but the last, and the owner, which makes child
// I's start handle when asked (owner->template child<I>()): it's at a fixed
// place in the owner, so storing it would only copy what the owner knows.
template <placement P, class Owner, std::size_t N>
class par {
    static_assert(N >= 1);

  public:
    constexpr par() noexcept {}

    TH_INLINE deferring_handle<par> operator()(Owner* owner) noexcept {
        owner_ = owner;
        return deferring_handle<par>(this);
    }

    TH_INLINE auto defer(deferrer& d) noexcept {
        Owner* owner = owner_;
        [&]<std::size_t... I>(std::index_sequence<I...>) {
            (launch<I>(owner, d), ...);
        }(std::make_index_sequence<N - 1>{});
        return owner->template child<N - 1>();
    }

  private:
    template <std::size_t I>
    TH_INLINE void launch(Owner* owner, deferrer& d) noexcept {
        erased_handle e = settle(owner->template child<I>(), d);
        if (e) {
            nodes_[I].then = e;
            defer_at<P>(d, nodes_[I]);
        }
    }

    deferral nodes_[N > 1 ? N - 1 : 1];
    Owner*   owner_ = nullptr;
};

// par_until<P>: as par, but a child is started only while owner->decided()
// is false, so that an earlier child that settles the result inline (as in
// when_any) spares the rest their starts. The launch counts in the owner's
// join: when it's done, it calls owner->launched(k), with k one for itself
// plus one for each child it didn't start, and carries on with what that
// returns. Without that, the owner could complete in the middle of the
// launch, while it's still reading *this. So every child is followed inline
// here, the last too.
template <placement P, class Owner, std::size_t N>
class par_until {
  public:
    constexpr par_until() noexcept {}

    TH_INLINE deferring_handle<par_until> operator()(Owner* owner) noexcept {
        owner_ = owner;
        return deferring_handle<par_until>(this);
    }

    TH_INLINE auto defer(deferrer& d) noexcept {
        Owner* owner   = owner_;
        int    skipped = 0;
        [&]<std::size_t... I>(std::index_sequence<I...>) {
            ((owner->decided() ? void(++skipped) : launch<I>(owner, d)), ...);
        }(std::make_index_sequence<N>{});
        return owner->launched(skipped + 1);
    }

  private:
    template <std::size_t I>
    TH_INLINE void launch(Owner* owner, deferrer& d) noexcept {
        erased_handle e = settle(owner->template child<I>(), d);
        if (e) {
            nodes_[I].then = e;
            defer_at<P>(d, nodes_[I]);
        }
    }

    Owner*   owner_ = nullptr;
    deferral nodes_[N];
};
#endif

#if TH_MODE == TH_SLOT
// DEFER's deferring step, for code that runs or defers one by hand, such as a
// stop request: running it calls f->defer(d), and then what that returns.
template <class F>
class [[nodiscard]] deferring_handle {
  public:
    TH_INLINE explicit deferring_handle(F* f) noexcept : f_(f) {}

    template <class D>
    TH_INLINE auto operator()(D d) const noexcept {
        auto h = f_->defer(d.erased());
        if constexpr (is_none<decltype(h)>) {
            return h;
        } else if constexpr (is_erased<decltype(h)>) {
            return d.set_next(h);
        } else {
            return h(d);
        }
    }

    constexpr operator erased_handle() const noexcept {
        return {&thunk, static_cast<void*>(f_)};
    }

  private:
    static constexpr erased_result thunk(TH_ERASED_PARAMS(data)) noexcept {
        TH_FINISH(deferring_handle(static_cast<F*>(data)));
    }

    F* f_;
};

// Start one child of several: run its typed chain now, and defer what it
// leaves in `next` at P, in a node of that child's. What it leaves comes back
// through the driver, so it can't find itself inside the loops d names.
template <placement P, class H, class D>
TH_INLINE void launch_child(D d, deferral& node, H start) noexcept {
    // Whatever its type says: a step that names its successor and then returns
    // no_operation would lose it here, and nowhere else.
    (void)start(d);
    if (erased_handle e = d.erased().take_next()) {
        node.then = e;
        defer_at<P>(d.erased(), node);
    }
}

// par<P>, as DEFER's: start every child now; whatever a child leaves in `next`
// runs later, deferred at P, but the last is started in tail position, and
// what it leaves stays in `next`. Nothing here is returned to be run later,
// so the owner isn't stored.
template <placement P, class Owner, std::size_t N>
class par {
    static_assert(N >= 1);

  public:
    constexpr par() noexcept {}

    TH_INLINE auto operator()(Owner* owner, auto d) noexcept {
        [&]<std::size_t... I>(std::index_sequence<I...>) TH_BRANCH_ATTR {
            (launch_child<P>(d, nodes_[I], owner->template child<I>()), ...);
        }(std::make_index_sequence<N - 1>{});
        return owner->template child<N - 1>()(d);
    }

  private:
    deferral nodes_[N > 1 ? N - 1 : 1];
};

// par_until<P>, as DEFER's: a child is started only while owner->decided() is
// false, and the launch counts in the owner's join, so every child is
// launched, the last too, and then the owner is told.
template <placement P, class Owner, std::size_t N>
class par_until {
  public:
    constexpr par_until() noexcept {}

    TH_INLINE auto operator()(Owner* owner, auto d) noexcept {
        int skipped = 0;
        [&]<std::size_t... I>(std::index_sequence<I...>) TH_BRANCH_ATTR {
            ((owner->decided()
                  ? void(++skipped)
                  : launch_child<P>(d, nodes_[I], owner->template child<I>())),
             ...);
        }(std::make_index_sequence<N>{});
        return owner->launched(skipped + 1, d);
    }

  private:
    deferral nodes_[N];
};
#endif

template <class O>
#if TH_MODE == TH_SLOT
concept operation_state =
    std::is_object_v<O> && requires(O& o, driver_ref<> d) { o.start(d); };
#else
concept operation_state = std::is_object_v<O> && requires(O& o) { o.start(); };
#endif

// Follow h's chain as far as types allow, and return where it leaves off.
// (SLOT's, below, runs h if its type is known, else leaves it in `next`.)
#if TH_MODE != TH_SLOT
template <class H>
TH_INLINE erased_handle settle(H h) noexcept;
#endif
#if TH_MODE == TH_DEFER
template <class H>
TH_INLINE erased_handle settle(H h, deferrer& d) noexcept;
#endif

// Start Op.
template <operation_state Op>
class [[nodiscard]] operation_handle<Op> {
  public:
    TH_INLINE explicit operation_handle(Op* op) noexcept : op_(op) {}

    TH_INLINE decltype(auto) operator()(TH_DRIVER) const noexcept {
        return op_->start(TH_PASS);
    }

    // Erasure: {a function for this Op, the operation as data}.
    constexpr operator erased_handle() const noexcept { return {&thunk, static_cast<void*>(op_)}; }

  private:
    static constexpr erased_result thunk(TH_ERASED_PARAMS(data)) noexcept {
        TH_FINISH(operation_handle(static_cast<Op*>(data)));
    }

    Op* op_;
};

// The base of a receiver of type R, contained in an operation of type Op: a
// handle with no completion chosen yet. It can't be run; complete<Sig>()
// chooses one. Op may be incomplete where R derives from this, as it is for
// a receiver defined inside its operation, so nothing here may constrain it.
//
// R writes its hooks as private static functions of Op&, and befriends this
// base, which provides the receiver's members:
//
//   static auto  resume<Sig>(Op&)            the work Sig's completion does
//   static void* destination_for<Sig>(Op&)   where Sig's payload goes
//   static Env   env_for(Op&)                optional
//   static Op*   parent_of(Child*)       optional: Op, from the address of
//                                        the child operation R is
//                                        connected to
//
// So the receiver is the Op* and nothing else, and resume, which runs after
// the child may have ended, can't use anything else. The hooks' names differ
// from the members' because a static destination<Sig> in R would hide the
// base's member destination<Sig>.
template <class R, class Op>
class operation_handle<R, Op> {
  public:
    TH_INLINE explicit operation_handle(Op* op) noexcept : op_(op) {}

    // Makes the handle for Sig; runs nothing.
    template <class Sig>
    TH_INLINE operation_handle<R, Sig> complete() const noexcept {
#if defined(TH_CHECK_NODES) && TH_MODE == TH_SLOT
        // In SLOT whoever asks for a completion runs it, so twice is a mistake.
        // (An inlined receiver is made afresh each time, and can't tell.)
        if !consteval {
            if (completed_) {
                std::fprintf(stderr, "TH_CHECK_NODES: a receiver completed twice\n");
                std::abort();
            }
            completed_ = true;
        }
#endif
        return operation_handle<R, Sig>(static_cast<void*>(op_));
    }

    template <class Sig>
    TH_INLINE void* destination() noexcept {
        return R::template destination_for<Sig>(*op_);
    }

    // The type is env_for's, named rather than deduced from this body: Op
    // may still be incomplete, and deducing would make Clang instantiate a
    // constexpr env_for's body, which reaches into Op, at once.
    // (Through the template's own parameters, so that nothing is looked up
    // until it's called: R is incomplete here too.)
    template <class O = Op, class RR = R>
    TH_INLINE auto get_env() const noexcept -> decltype(RR::env_for(std::declval<O&>()))
        requires requires(O& op) { RR::env_for(op); }
    {
        return RR::env_for(*op_);
    }

    // A coroutine's completion straight to an awaiting coroutine (coro.hpp's
    // S2): R::transfer_for(op, record) gives the coroutine to transfer to,
    // where R offers it.
    template <class Rec>
    TH_INLINE auto transfer_to(Rec* rec) const noexcept
        requires requires(Op& op) { R::transfer_for(op, rec); }
    {
        return R::transfer_for(*op_, rec);
    }

    // P3986R1's inlinable_receiver: a child needn't store R when R can be
    // made again from the child's address.
    template <class Child>
    TH_RUNTIME_INLINE static R make_receiver_for(Child* child) noexcept
        requires requires { R::parent_of(child); }
    {
        return R(R::parent_of(child));
    }

    // TH_SET_VALUE_CPO: a completion handed over as arguments, for a
    // receiver that would rather take them than have the payload
    // constructed at its destination (R::accept_for<Sig>(op, xs...)).
    template <class Sig, class... Xs>
    TH_INLINE auto accept(Xs&&... xs) const noexcept
        requires requires(Op& op) { R::template accept_for<Sig>(op, std::forward<Xs>(xs)...); }
    {
        return R::template accept_for<Sig>(*op_, std::forward<Xs>(xs)...);
    }

    // The slice's abandon (function.hpp): unwind this receiver's operation
    // and carry on to its caller's. R::abandon_for(op) does it; a receiver
    // without one can't be abandoned, and ends the program.
    TH_INLINE erased_handle abandon() const noexcept {
        return {&abandon_thunk, static_cast<void*>(op_)};
    }

    friend bool operator==(const operation_handle&, const operation_handle&) = default;

  private:
    template <class...>
    friend class operation_handle;

    static constexpr erased_result abandon_thunk(TH_ERASED_PARAMS(op)) noexcept {
        if constexpr (requires(Op& o) { R::abandon_for(o); }) {
            TH_FINISH(R::abandon_for(*static_cast<Op*>(op)));
        } else {
            std::terminate();
        }
    }

    // The one place the pointer goes back to Op*.
    template <class Sig>
    TH_INLINE static auto run(void* op TH_AND_DRIVER) noexcept {
        return R::template resume<Sig>(*static_cast<Op*>(op) TH_AND_PASS);
    }

    Op* op_;
#if defined(TH_CHECK_NODES) && TH_MODE == TH_SLOT
    mutable bool completed_ = false;
#endif
};

// Complete a receiver of type R with Tag(Args...). The pointer is to R's
// operation; only R's base makes these, and only it turns the pointer back.
template <class R, class Tag, class... Args>
class [[nodiscard]] operation_handle<R, Tag(Args...)> {
  public:
    TH_INLINE decltype(auto) operator()(TH_DRIVER) const noexcept {
        return R::template run<Tag(Args...)>(op_ TH_AND_PASS);
    }

    // Erasure: {a function for this R and signature, the operation as data}.
    constexpr operator erased_handle() const noexcept { return {&thunk, op_}; }

  private:
    template <class...>
    friend class operation_handle;

    TH_INLINE explicit operation_handle(void* op) noexcept : op_(op) {}

    static constexpr erased_result thunk(TH_ERASED_PARAMS(data)) noexcept {
        TH_FINISH(operation_handle(data));
    }

    void* op_;
};

// Lookups over a pack go through an array rather than a fold expression or a
// recursion, so a long pack meets neither Clang's limit on the operands of a
// fold (256 by default) nor the limit on the depth of instantiation.
template <bool... Bs>
consteval bool all_of() noexcept {
    constexpr bool b[] = {Bs..., true};
    for (bool x : b) {
        if (!x) {
            return false;
        }
    }
    return true;
}
template <bool... Bs>
consteval bool any_of() noexcept {
    constexpr bool b[] = {Bs..., false};
    for (bool x : b) {
        if (x) {
            return true;
        }
    }
    return false;
}
// Where H is in Hs, or sizeof...(Hs) if it isn't there.
template <class H, class... Hs>
consteval std::size_t pack_index() noexcept {
    constexpr bool same[] = {std::same_as<H, Hs>..., true};
    std::size_t    i      = 0;
    while (!same[i]) {
        ++i;
    }
    return i;
}
template <class H, class... Hs>
inline constexpr bool in_pack = pack_index<H, Hs...>() < sizeof...(Hs);

template <class... Hs>
class choice;
template <class H>
inline constexpr bool is_choice = false;
template <class... Hs>
inline constexpr bool is_choice<choice<Hs...>> = true;

template <class... Seen, class H>
TH_INLINE erased_handle settle_(H h) noexcept;

// A choice's alternatives as a balanced tree of unions: the node for [Lo, Hi)
// holds the nodes for its two halves, and a leaf holds one alternative. Each
// alternative is a member, not bytes reinterpreted, so a choice is a literal
// type; and reaching an alternative halves the range at each step, as
// visiting does, so the depth of instantiation grows with the logarithm of
// the number of alternatives.
template <std::size_t I>
using choice_at = std::integral_constant<std::size_t, I>;

template <std::size_t Lo, std::size_t Hi, class... Hs>
union choice_storage {
    static constexpr std::size_t mid = Lo + (Hi - Lo) / 2;
    using low_t                      = choice_storage<Lo, mid, Hs...>;
    using high_t                     = choice_storage<mid, Hi, Hs...>;

    template <std::size_t I, class H>
        requires(I < mid)
    TH_INLINE choice_storage(choice_at<I> i, H h) noexcept : low(i, h) {}
    template <std::size_t I, class H>
        requires(I >= mid)
    TH_INLINE choice_storage(choice_at<I> i, H h) noexcept : high(i, h) {}

    low_t  low;
    high_t high;
};
template <std::size_t Lo, class... Hs>
    requires(Lo + 1 <= sizeof...(Hs))
union choice_storage<Lo, Lo + 1, Hs...> {
    using type = std::tuple_element_t<Lo, std::tuple<Hs...>>;

    TH_INLINE choice_storage(choice_at<Lo>, type h) noexcept : value(h) {}

    type value;
};

// The smallest unsigned type that can index N alternatives.
template <std::size_t N>
using choice_index_t = std::conditional_t<
    (N <= std::size_t(std::numeric_limits<unsigned char>::max()) + 1),
    unsigned char,
    std::conditional_t<(N <= std::size_t(std::numeric_limits<unsigned short>::max()) + 1),
                       unsigned short,
                       std::size_t>>;

// One of several typed handles (or no_operation, or in DEFER the erased one). Following
// it branches on the index, and each branch carries on along its own chain at compile
// time. There is no limit on the number of alternatives beyond the compiler's own.
template <class... Hs>
class [[nodiscard]] choice {
    static_assert(sizeof...(Hs) >= 2);
    static_assert(all_of<std::is_trivially_copyable_v<Hs>...>());

  public:
    template <class H>
        requires in_pack<H, Hs...>
    TH_INLINE choice(H h) noexcept
        : storage_(choice_at<pack_index<H, Hs...>()>{}, h), index_(index_of<H>) {}

    template <class... Gs> // from a choice of fewer alternatives
    TH_INLINE choice(choice<Gs...> c) noexcept
        : choice(c.visit([](auto h) noexcept { return choice(h); })) {}

    template <class F>
    TH_INLINE decltype(auto) visit(F f) const noexcept {
        return visit_<0, sizeof...(Hs)>(f, storage_);
    }

    constexpr operator erased_handle() const noexcept {
        return visit([](auto h) noexcept -> erased_handle { return h; });
    }

  private:
    using index_t = choice_index_t<sizeof...(Hs)>;

    template <class H>
    static constexpr index_t index_of = index_t(pack_index<H, Hs...>());

    // Calls f with the alternative whose index is in [Lo, Hi), which node
    // holds, halving the range at each step along with the tree.
    template <std::size_t Lo, std::size_t Hi, class F>
    TH_INLINE decltype(auto) visit_(F& f,
                                              const choice_storage<Lo, Hi, Hs...>& node) const
        noexcept {
        if constexpr (Hi - Lo == 1) {
            return f(node.value);
        } else {
            constexpr std::size_t mid = Lo + (Hi - Lo) / 2;
            if (index_ < mid) {
                return visit_<Lo, mid>(f, node.low);
            }
            return visit_<mid, Hi>(f, node.high);
        }
    }

    // A tagged union by hand: GCC 13 optimizes std::variant less well here.
    choice_storage<0, sizeof...(Hs), Hs...> storage_;
    index_t                                 index_;
};

// ---- Cycles of known types ------------------------------------------------
// What running a handle can hand back, as types.
template <class... Hs>
struct hlist {};
template <class H>
struct successors {
    using type = hlist<decltype(std::declval<const H&>()())>;
};
template <>
struct successors<erased_handle> {
    using type = hlist<>;
};
template <>
struct successors<no_operation> {
    using type = hlist<>;
};
template <class... Hs>
struct successors<choice<Hs...>> {
    using type = hlist<Hs...>;
};
#if TH_MODE == TH_DEFER
template <class F>
struct successors<deferring_handle<F>> {
    using type = hlist<decltype(std::declval<F&>().defer(std::declval<deferrer&>()))>;
};
#endif

// Whether following from H can come back to Target without passing through
// a type in Visited.
template <class Target, class Visited, class H>
struct reaches;
template <class Target, class... Visited, class H>
struct reaches<Target, hlist<Visited...>, H> {
    template <class S>
    static constexpr bool via() noexcept {
        if constexpr (std::same_as<S, Target>) {
            return true;
        } else if constexpr (std::same_as<S, H> || (std::same_as<S, Visited> || ...)) {
            return false;
        } else {
            return reaches<Target, hlist<Visited..., H>, S>::value;
        }
    }
    template <class... Ss>
    static constexpr bool any(hlist<Ss...>) noexcept {
        return any_of<via<Ss>()...>();
    }
    static constexpr bool value = any(typename successors<H>::type{});
};

// A loop's head: a typed handle whose own chain can come back to it.
template <class H>
inline constexpr bool is_loop_head = false;
template <operation_state Op>
inline constexpr bool is_loop_head<operation_handle<Op>> =
    reaches<operation_handle<Op>, hlist<>, operation_handle<Op>>::value;
template <class R, class Tag, class... Args>
inline constexpr bool is_loop_head<operation_handle<R, Tag(Args...)>> =
    reaches<operation_handle<R, Tag(Args...)>,
            hlist<>,
            operation_handle<R, Tag(Args...)>>::value;
#if TH_MODE == TH_DEFER
template <class F>
inline constexpr bool is_loop_head<deferring_handle<F>> =
    reaches<deferring_handle<F>, hlist<>, deferring_handle<F>>::value;
#endif

// One trip round a loop: back at the head, or out of the loop.
template <class Head>
struct loop_step {
    TH_INLINE explicit loop_step(Head h) noexcept : again(true), next(h) {}
    TH_INLINE explicit loop_step(erased_handle e) noexcept : again(false), exit(e) {}
    bool again;
    union {
        Head          next;
        erased_handle exit;
    };
};

// Running one typed handle. A step that uses the deferrer gets it; without
// one (D is no_deferrer), following stops before such a step (below).
template <class H, class D>
TH_INLINE decltype(auto) step_once(const H& h, [[maybe_unused]] D d) noexcept {
    if constexpr (is_deferring<H>) {
        return h(*d);
    } else {
        return h();
    }
}
template <class H, class D>
inline constexpr bool stops_here = is_deferring<H> && std::same_as<D, no_deferrer>;

template <class Head, class D, class... Seen, class X>
TH_INLINE loop_step<Head> step_(X x, D d) noexcept {
    if constexpr (std::same_as<X, Head>) {
        return loop_step<Head>(x);
    } else if constexpr (is_erased<X>) {
        return loop_step<Head>(x);
    } else if constexpr (is_none<X>) {
        return loop_step<Head>(erased_handle{});
    } else if constexpr ((std::same_as<X, Seen> || ...) || stops_here<X, D>) {
        return loop_step<Head>(erased_handle(x)); // another cycle, or no deferrer: leave
    } else if constexpr (is_choice<X>) {
        return x.visit([d] TH_LAMBDA_INLINE (auto alt) noexcept -> loop_step<Head> {
            return step_<Head, D, Seen..., X>(alt, d);
        });
    } else {
        return step_<Head, D, Seen..., X>(step_once(x, d), d);
    }
}

// Run a loop of known types as a loop: each trip follows the chain from the
// head at compile time, and only leaving the loop is erased.
template <class D, class... Seen, class Head>
TH_INLINE erased_handle loop_(Head h, D d) noexcept {
    for (;;) {
        loop_step<Head> s = step_<Head, D, Seen..., Head>(step_once(h, d), d);
        if (!s.again) {
            return s.exit;
        }
        h = s.next;
    }
}

// Follow a chain of typed handles at compile time until it reaches an erased
// handle, nothing, a loop's head, or a type already seen. The depth of this
// recursion is bounded by the number of distinct handle types, not by how
// often the chain runs, and it is inlined. Without a deferrer it also stops
// at a step that needs one, which it hands back erased.
template <class D, class... Seen, class H>
TH_INLINE erased_handle follow_(H h, D d) noexcept {
    if constexpr (is_erased<H>) {
        return h;
    } else if constexpr (is_none<H>) {
        return {};
    } else if constexpr ((std::same_as<H, Seen> || ...) || stops_here<H, D>) {
        return h; // a cycle not entered at its head, or no deferrer: hand it on, erased
    } else if constexpr (is_loop_head<H>) {
        return loop_<D, Seen...>(h, d);
    } else if constexpr (is_choice<H>) {
        return h.visit(
            [d] TH_LAMBDA_INLINE (auto alt) noexcept -> erased_handle {
                return follow_<D, Seen..., H>(alt, d);
            });
    } else {
        return follow_<D, Seen..., H>(step_once(h, d), d);
    }
}

#if TH_MODE == TH_SLOT
// Nothing to follow: a typed handle's successors run inside it. An erased
// one goes to the driver, exactly where DEFER returns it.
template <class H, class... Loops>
TH_INLINE auto settle(H h, driver_ref<Loops...> d) noexcept {
    if constexpr (is_erased<H>) {
        return d.set_next(h);
    } else {
        return h(d);
    }
}
#else
template <class H>
TH_INLINE erased_handle settle(H h) noexcept {
    return follow_<no_deferrer>(h, no_deferrer{});
}
#endif
#if TH_MODE == TH_DEFER
template <class H>
TH_INLINE erased_handle settle(H h, deferrer& d) noexcept {
    return follow_<deferrer*>(h, &d);
}
#endif

#if TH_HAS_DEFERRER
// The driver: whoever is at the bottom of the machine stack. It follows h,
// runs erased handles until the chain runs out, then runs what was
// deferred, from the front of the list, until nothing is left.
template <class H>
TH_INLINE void run(H h) noexcept {
    trampoline t;
    t.run(h);
}
// The same, for a driver that runs a known resource.
template <class H>
TH_INLINE void run_in(const void* context, H h) noexcept {
    trampoline t(context);
    t.run(h);
}
#else
// The driver: whoever is at the bottom of the machine stack.
template <class H>
TH_INLINE void run(H h) noexcept {
    erased_handle e = settle(h);
    while (e) {
        e = e();
    }
}
template <class H>
TH_INLINE void run_in(const void*, H h) noexcept {
    run(h);
}
#endif

// DEFER: whether a choice may hold an erased handle (see merge).
#ifndef TH_CHOICE_ERASED
    #define TH_CHOICE_ERASED 1
#endif

// The common type of handles: the same handle; or, for two different ones,
// the erased handle, or in VARIANT mode a choice of all their alternatives
// unless one is erased, or in DEFER a choice of all of them.
template <class... Hs>
struct type_list {};

template <class H>
struct alternatives {
    using type = type_list<H>;
};
template <class... Hs>
struct alternatives<choice<Hs...>> {
    using type = type_list<Hs...>;
};

template <class List, class H>
struct add_unique;
template <class... Hs, class H>
struct add_unique<type_list<Hs...>, H> {
    using type =
        std::conditional_t<in_pack<H, Hs...>, type_list<Hs...>, type_list<Hs..., H>>;
};

template <class List, class Alts>
struct union_of;
template <class List>
struct union_of<List, type_list<>> {
    using type = List;
};
template <class List, class H, class... Rest>
struct union_of<List, type_list<H, Rest...>>
    : union_of<typename add_unique<List, H>::type, type_list<Rest...>> {};

template <class List>
struct choice_of;
template <class H>
struct choice_of<type_list<H>> {
    using type = H;
};
template <class... Hs>
struct choice_of<type_list<Hs...>> {
    using type = choice<Hs...>;
};

template <class A, class B>
struct merge {
#if TH_MODE == TH_SLOT
    // Tokens: `next` can have been written if either side can write it.
    using type = std::conditional_t<std::same_as<A, B>, A, passed_on>;
#elif TH_MODE == TH_DEFER
    // TH_CHOICE_ERASED: an erased handle is an alternative like any other, so that one
    // erased branch doesn't send the typed ones through the driver too. But with no typed
    // ones there's nothing to follow, and an empty erased handle already says
    // no_operation.
    static constexpr bool nothing_typed = (is_erased<A> || is_none<A>) &&
                                          (is_erased<B> || is_none<B>) &&
                                          !std::same_as<A, B>;
    static constexpr bool erase =
        TH_CHOICE_ERASED ? nothing_typed : is_erased<A> || is_erased<B>;
    using type = std::conditional_t<erase,
                                    erased_handle,
                                    typename choice_of<typename union_of<
                                        typename alternatives<A>::type,
                                        typename alternatives<B>::type>::type>::type>;
#elif TH_MODE == TH_VARIANT
    using type = std::conditional_t<is_erased<A> || is_erased<B>,
                                    erased_handle,
                                    typename choice_of<typename union_of<
                                        typename alternatives<A>::type,
                                        typename alternatives<B>::type>::type>::type>;
#else
    using type = std::conditional_t<std::same_as<A, B>, A, erased_handle>;
#endif
};

template <class... Hs>
struct common_handle;
template <class H>
struct common_handle<H> {
    using type = H;
};
template <class A, class B, class... Rest>
struct common_handle<A, B, Rest...> : common_handle<typename merge<A, B>::type, Rest...> {
};
template <class... Hs>
using common_handle_t = typename common_handle<Hs...>::type;

// A branch between two handles. (In SLOT each side has done its work, and what
// it returns is the token.)
template <class F, class G>
TH_INLINE auto either(bool first, F f, G g) noexcept
    -> common_handle_t<std::invoke_result_t<F>, std::invoke_result_t<G>> {
    if (first) {
        return f();
    }
    return g();
}

// A branch among N handles: f.template operator()<I>() for the I equal to i,
// which must be less than N.
template <class H, std::size_t I, std::size_t N, class F>
TH_INLINE H by_index_(int i, F& f) noexcept {
    if constexpr (I + 1 == N) {
        return f.template operator()<I>();
    } else {
        if (i == int(I)) {
            return f.template operator()<I>();
        }
        return by_index_<H, I + 1, N>(i, f);
    }
}
template <std::size_t N, class F>
TH_INLINE auto by_index(int i, F f) noexcept {
    using H = typename decltype([]<std::size_t... I>(std::index_sequence<I...>) {
        return std::type_identity<
            common_handle_t<decltype(std::declval<F&>().template operator()<I>())...>> {};
    }(std::make_index_sequence<N>{}))::type;
    return by_index_<H, 0, N>(i, f);
}

// A receiver r of type R provides
//
//   r.complete<Sig>()      a handle for delivering Sig; runs nothing
//   r.destination<Sig>()   where Sig's payload goes
//   r.get_env()
//
// A receiver deriving from operation_handle<R, Op> gets all three from
// there. The erased boundary's receiver writes its own, returning an erased
// handle.

// ---- Inlined receivers ------------------------------------------------------
// Each build either stores every receiver or inlines every receiver that can
// be (TH_INLINE_RECEIVERS), so that the two can be measured against each
// other.
#ifndef TH_INLINE_RECEIVERS
    #define TH_INLINE_RECEIVERS 0
#endif

// The object of type Parent containing *c, where at(p) is the address c
// would have in a Parent at p. The offset is computed against a stand-in
// address that is suitably aligned and never dereferenced, as offsetof was
// classically implemented: formally undefined, and folded to a constant by
// the compilers measured here. offsetof itself can't name a child that is a
// base class or sits in a slot, and standard library support would be
// needed to do this portably.
template <class Parent, class Child, class At>
TH_RUNTIME_INLINE Parent* container_of(Child* c, At at) noexcept {
    Parent* stand_in = reinterpret_cast<Parent*>(std::uintptr_t(alignof(Parent)) << 12);
    std::ptrdiff_t offset =
        reinterpret_cast<char*>(at(stand_in)) - reinterpret_cast<char*>(stand_in);
    return reinterpret_cast<Parent*>(reinterpret_cast<char*>(c) - offset);
}

template <class R>
concept inlinable_receiver = TH_INLINE_RECEIVERS != 0 && requires(struct any_child* c) {
    { R::make_receiver_for(c) } noexcept -> std::same_as<R>;
};

// How an operation of type Self holds its receiver: as the member `rcvr`,
// of type receiver_member_t<R, Self>. That's R, unless R is inlined; then
// it's an empty object that makes R again, from Self's address, whenever
// it's used.
template <class R, class Self>
class inlined_receiver {
  public:
    TH_INLINE inlined_receiver(R r) noexcept { // implicit: operations are aggregates
        assert(get() == r && "the child isn't where its parent says it is");
        (void)r;
    }
    // Moved only where GCC asks for it in aggregate initialization (a
    // just's operation); an operation that is moved after it's connected
    // would find the wrong parent, as it would with a stored receiver
    // whose operation had moved.
    inlined_receiver(inlined_receiver&&) = default;

    TH_INLINE R get() const noexcept { return R::make_receiver_for(self()); }
    TH_INLINE   operator R() const noexcept { return get(); }

    template <class Sig>
    TH_INLINE auto complete() const noexcept {
        return get().template complete<Sig>();
    }
    template <class Sig>
    TH_INLINE void* destination() noexcept {
        return get().template destination<Sig>();
    }
    TH_INLINE decltype(auto) get_env() const noexcept
        requires requires(const R& r) { r.get_env(); }
    {
        return get().get_env();
    }
    TH_INLINE erased_handle abandon() const noexcept { return get().abandon(); }
    template <class Sig, class... Xs>
    TH_INLINE auto accept(Xs&&... xs) const noexcept
        requires requires(const R& r) { r.template accept<Sig>(std::forward<Xs>(xs)...); }
    {
        return get().template accept<Sig>(std::forward<Xs>(xs)...);
    }

  private:
    TH_INLINE Self* self() const noexcept {
        return container_of<Self>(const_cast<inlined_receiver*>(this),
                                  [](Self* p) { return &p->rcvr; });
    }
};

template <class R, class Self>
using receiver_member_t =
    std::conditional_t<inlinable_receiver<R>, inlined_receiver<R, Self>, R>;

#if TH_MODE == TH_SLOT
// Sig's completion on R goes to `next` rather than being a call.
template <class R, class Sig>
inline constexpr bool completes_through_next =
    is_erased<decltype(std::declval<R&>().template complete<Sig>())>;
#endif

// Delivering a completion from inside another delivery: the one place the
// mode shows. EAGER runs the completion at once (the call nests), unless the
// receiver handed back an erased handle; SLOT does too, and leaves an erased
// handle in `next`; the others return the handle.
template <class Sig, class R>
TH_INLINE auto later(R& rcvr TH_AND_DRIVER) noexcept {
    auto h = rcvr.template complete<Sig>();
#if TH_MODE == TH_SLOT
    #if TH_PUSH
    if constexpr (is_erased<decltype(h)>) {
        return th_deferrer_.set_next(h, rcvr.node());
    } else
    #endif
        return settle(h, th_deferrer_);
#elif TH_MODE == TH_EAGER
    if constexpr (is_erased<decltype(h)>) {
        return h;
    } else {
        return h();
    }
#elif TH_MODE == TH_ERASED
    return erased_handle(h);
#else // TYPED, VARIANT, DEFER
    return h;
#endif
}

// The last work of a step, then Sig's completion, which that work may prepare
// for (its payload, say). In SLOT an erased successor is named first: `next`
// runs when we've returned, so it can be named before there's anything for it
// to find, and then nothing has to keep the deferrer across the work's calls.
template <class Sig, class R, class F>
TH_INLINE auto complete_after(R& rcvr TH_AND_DRIVER, F work) noexcept {
#if TH_MODE == TH_SLOT
    if constexpr (completes_through_next<R, Sig>) {
        auto passed = later<Sig>(rcvr, th_deferrer_);
        work();
        return passed;
    } else
#endif
    {
        work();
        return later<Sig>(rcvr TH_AND_PASS);
    }
}

template <class Op>
TH_INLINE auto start_later(Op& op TH_AND_DRIVER) noexcept {
#if TH_MODE == TH_EAGER || TH_MODE == TH_SLOT
    return op.start(TH_PASS);
#elif TH_MODE == TH_ERASED
    return erased_handle(operation_handle<Op>(&op));
#else // TYPED, VARIANT, DEFER
    return operation_handle<Op>(&op);
#endif
}

// Starting in tail position is a plain call: start's result is the caller's.
template <class Op>
TH_INLINE auto start(Op& op TH_AND_DRIVER) noexcept {
    return op.start(TH_PASS);
}

// Start op from outside the protocol, and drive what follows.
template <class Op>
TH_INLINE void run_start(Op& op) noexcept {
#if TH_MODE == TH_SLOT
    th::run(operation_handle<Op>(&op)); // a start needs its driver
#else
    th::run(th::start(op));
#endif
}

// The type is the sender's connect's, named rather than deduced, so that
// naming connect doesn't make Clang instantiate the constexpr constructors its
// body calls, while the operation that will hold the result is incomplete.
template <class S, class R>
constexpr auto connect(S&& s, R r) noexcept(noexcept(std::forward<S>(s).connect(std::move(r))))
    -> decltype(std::forward<S>(s).connect(std::move(r))) {
    return std::forward<S>(s).connect(std::move(r));
}
template <class S, class R>
using connect_result_t = decltype(th::connect(std::declval<S>(), std::declval<R>()));

// Storage for a T that someone else constructs (tony's slot<T>).
template <class T>
class slot {
  public:
    constexpr slot() noexcept {}
    constexpr ~slot() { reset(); }
    slot(slot&&) = delete;
    constexpr void* address() noexcept { return &value_; }
    constexpr T&    adopt() noexcept {
        engaged_ = true;
        return value_;
    }
    constexpr T&   operator*() noexcept { return value_; }
    constexpr bool has_value() const noexcept { return engaged_; }
    constexpr void reset() noexcept {
        if (engaged_) {
            std::destroy_at(&value_);
            engaged_ = false;
        }
    }
    template <class F>
    constexpr T& emplace_from(F f) { // for immovable T, from f's result
        reset();
        ::new (&value_) T(f());
        return adopt();
    }

  private:
    union {
        T value_;
    };
    bool engaged_ = false;
};

} // namespace th
