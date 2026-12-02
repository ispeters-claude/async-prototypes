// A stand-in for P4223's `function`, with a hidden entry, frames on the async
// stack, and the result destinations of the asynchronous calling convention.
//
//   function<Sigs, Args...>
//
// is a sender that completes with one of the completion signatures Sigs and
// curries Args. It is constructed as P4223R2's `function` is,
//
//   function(obj, args..., factory)
//
// where factory(obj, args&...) returns the sender that does the work. The
// factory must be stateless and noexcept, and borrows the curried arguments:
// they stay in the `function`, which the caller keeps until the call has
// completed, so they are constructed once, in the caller (arguments in
// place). The constructor generates the callee's entry point from the
// factory's type (the hidden entry):
//
//   submit(obj, args, k, sp)   invoke the factory, then connect and start
//                              the sender it returns, in one call
//
// k is the caller's continuation record and sp the strand. The name is
// stdexec's: `submit` there is the algorithm that combines connect and start,
// and that a sender customizes when it can do both at once more cheaply.
// Here it is also where the callee decides what of its state outlives the
// call. The callee runs on the machine stack and pushes on the strand only
// what it keeps: a body that completes before it has to wait pushes nothing,
// and one that waits pushes what must survive the wait ("whatever the
// operation keeps, start pushes on the async stack"). The caller notes the
// strand's top before the call and pops back to it when the callee completes,
// before its own code runs (release at completion), without knowing what was
// pushed. So the callee's state must be dead by the time it completes: a
// hand-lowered body says that it is (dead_at_completion), and any other
// sender's operation is destroyed on its way to completing.
//
// The continuation record is one pointer to a static table with one resume
// function per declared signature, in Sigs' order; the stop token is
// forwarded through the table, and the strand is passed to the callee
// directly. Where each completion's payload goes is the part that differs
// between builds (SLICE_DEST; the rows of kv-dest's W-157 grid):
//
//   CHAIN   4A: the table has a destination function per signature; the
//           callee calls it when it constructs the payload, and the caller
//           answers then, asking its own receiver (a chain of erased
//           pass-through layers chains the calls)
//   ONCE    4A, the same table and the same callee code; the caller asks its
//           receiver once, when the callee is started, and its destination
//           function loads the answer
//   RECORD  3A: a pointer per signature in the record, filled at start; the
//           callee loads it
//   OUT     2A, which is 5A's erased half: a pointer per signature in a table
//           beside the record, passed to the callee as one more argument;
//           the callee loads it
//
// In statically composed code every build uses the member template
// destination<Sig>(), the half of 5A that every design shares.
#pragma once
#include "algos.hpp"
#include "stack.hpp"

#include <cstddef>
#include <exception>
#include <memory>
#include <new>
#include <tuple>
#include <type_traits>
#include <utility>

#define SLICE_DEST_CHAIN 0
#define SLICE_DEST_ONCE 1
#define SLICE_DEST_RECORD 2
#define SLICE_DEST_OUT 3
#ifndef SLICE_DEST
    #define SLICE_DEST SLICE_DEST_CHAIN
#endif

namespace th {

inline constexpr bool dest_by_function =
    SLICE_DEST == SLICE_DEST_CHAIN || SLICE_DEST == SLICE_DEST_ONCE;

// ---- The ABI: the record, its table, the entry points ----------------------
struct fn_table_base {
    inplace_stop_token (*stop_token)(void*) noexcept;
#ifdef SLICE_PUSH_ABANDON
    // The call can't go on (a frame couldn't be allocated): release what
    // the caller holds for it, and return its own caller's abandon. It's no
    // completion, so no signature declares it and no algorithm sees it.
    erased_handle (*abandon)(void*) noexcept;
#endif
};
template <std::size_t N>
struct fn_table : fn_table_base {
    erased_handle::fn_t resume[N]; // tail_callable in TAIL mode
#if SLICE_DEST == SLICE_DEST_CHAIN || SLICE_DEST == SLICE_DEST_ONCE
    void* (*destination[N])(void*) noexcept; // null for no payload
#endif
};

template <std::size_t N>
struct fn_record {
    // RECORD's pointers are filled at start, so they're left uninitialized.
    explicit fn_record(const fn_table_base* t) noexcept : table(t) {}

    const fn_table_base* table;
#if SLICE_DEST == SLICE_DEST_RECORD
    void* dests[N];
#endif
    const fn_table<N>* tbl() const noexcept { return static_cast<const fn_table<N>*>(table); }
};

#if SLICE_DEST == SLICE_DEST_OUT
    #define SLICE_OUT_PARAM , void* const *out
    #define SLICE_OUT_ARG , out
    #define SLICE_OUT_ARG_OP , out
#else
    #define SLICE_OUT_ARG_OP
    #define SLICE_OUT_PARAM
    #define SLICE_OUT_ARG
#endif

// SLICE_ALLOC_CONNECT: the frame is allocated in connect, as P4223R2's
// `function` allocates it, so the entry is in two parts. prepare pushes the
// callee's whole operation and connects it, and start starts it. With 1,
// prepare throws what a push throws; with 2, it's noexcept and returns null,
// and the caller's start completes with the failure.
#if defined(SLICE_ALLOC_CONNECT) && SLICE_ALLOC_CONNECT == 1
    #define SLICE_CONNECT_NOEXCEPT
#else
    #define SLICE_CONNECT_NOEXCEPT noexcept
#endif

template <std::size_t N, class... Args>
struct fn_entry {
    using args_t = std::tuple<Args...>;
#ifdef SLICE_ALLOC_CONNECT
    void* (*prepare)(const void* obj, args_t* args, fn_record<N>* k,
                     strand* sp) SLICE_CONNECT_NOEXCEPT;
    erased_handle (*start)(void* op) noexcept;
#elif TH_MODE == TH_TAIL
    // A tail call: it returns only when the chain it starts ends or waits.
    erased_result (*submit)(const void*     obj,
                            args_t*         args,
                            fn_record<N>* k SLICE_OUT_PARAM,
                            strand*         sp) noexcept [[gnu::tail_callable]];
#else
    erased_handle (*submit)(const void* obj, args_t* args, fn_record<N>* k SLICE_OUT_PARAM,
                            strand* sp) noexcept;
#endif
};

// ---- The callee's side ------------------------------------------------------
struct fn_env {
    const fn_table_base* const* k; // the record, which starts with its table
    strand*                     sp;
    TH_INLINE inplace_stop_token query(get_stop_token_t) const noexcept {
        return (*k)->stop_token(const_cast<const fn_table_base**>(k));
    }
#ifdef SLICE_PUSH_POLICY
    // Behind the erasure the callee can't see which kind of allocator its
    // caller's environment offered, so it's compiled for one that reports.
    TH_INLINE reporting query(get_frame_allocator_t) const noexcept { return {sp}; }
#else
    TH_INLINE strand* query(get_frame_allocator_t) const noexcept { return sp; }
#endif
};

// What the callee is connected to: the caller's record, the strand, and in
// the OUT build the destination table.
template <class Sigs>
struct fn_receiver {
    using list                     = as_list_t<Sigs>;
    static constexpr std::size_t n = size_of<list>;

    fn_record<n>* k;
#if SLICE_DEST == SLICE_DEST_OUT
    void* const* out;
#endif
    strand* sp;

    TH_INLINE fn_env get_env() const noexcept { return {&k->table, sp}; }

    template <class Sig>
    TH_INLINE void* destination() noexcept {
        constexpr std::size_t i = index_in<Sig, list>;
        static_assert(i < n, "the callee completes with a signature its function doesn't declare");
#if SLICE_DEST == SLICE_DEST_CHAIN || SLICE_DEST == SLICE_DEST_ONCE
        return k->tbl()->destination[i](k);
#elif SLICE_DEST == SLICE_DEST_RECORD
        return k->dests[i];
#else
        return out[i];
#endif
    }
    template <class Sig>
    TH_INLINE erased_handle complete() const noexcept {
        constexpr std::size_t i = index_in<Sig, list>;
        static_assert(i < n, "the callee completes with a signature its function doesn't declare");
        return {k->tbl()->resume[i], k}; // returned, not called
    }
#ifdef SLICE_PUSH_ABANDON
    TH_INLINE erased_handle abandon() const noexcept { return {k->table->abandon, k}; }
#endif
};

// ---- A frame allocation that fails -----------------------------------------
// Where a failed push is a completion, every `function` also completes with
// it: set_error(exception_ptr) or, where it's reported by type,
// set_error(stack_exhaustion). So the completions on the wire are the
// declared ones and, where needed, that one more.
#if defined(SLICE_PUSH_FAILURE_TYPED) || defined(SLICE_PUSH_RETURNS)
using push_failure_sig = set_error_t(stack_exhaustion);
#else
using push_failure_sig = set_error_t(std::exception_ptr);
#endif

template <class Sigs, bool Add = push_can_fail>
struct wire_sigs {
    using type = Sigs;
};
template <class... S>
    requires(!(std::same_as<S, push_failure_sig> || ...))
struct wire_sigs<completion_signatures<S...>, true> {
    using type = completion_signatures<S..., push_failure_sig>;
};
template <class Sigs>
using wire_sigs_t = typename wire_sigs<Sigs>::type;

// SLICE_WITH_FRAME(rcvr, T, p, { ... }) pushes storage for a T on rcvr's
// strand and runs the block with p pointing at it; the block returns the
// handle to run next. Where a push returns null on failure, the failure is
// completed instead, to the receiver the frame was for. (A macro, so that
// the builds in which a push can't return null keep the code they had.)
#ifdef SLICE_PUSH_RETURNS
template <class R, class Then>
TH_INLINE auto with_frame(R& rcvr, std::size_t size, std::size_t align, Then then) noexcept {
    void* p = frame_allocator_of(rcvr)->push(size, align);
    return either(
        p != nullptr,
        [&] { return then(p); },
        [&] {
            ::new (destination_of<R, push_failure_sig>(rcvr)) stack_exhaustion{};
            return later<push_failure_sig>(rcvr);
        });
}
    #define SLICE_WITH_FRAME(rcvr, T, p, ...) \
        return with_frame(rcvr, sizeof(T), alignof(T), [&](void* p) __VA_ARGS__)
#else
    #define SLICE_WITH_FRAME(rcvr, T, p, ...)                              \
        do {                                                               \
            void* p = frame_allocator_of(rcvr)->push(sizeof(T), alignof(T)); \
            __VA_ARGS__                                                    \
        } while (false)
#endif

// An operation whose state is dead whenever it can be destroyed: by the time
// it completes it has destroyed everything it owns, and before it starts it
// owns nothing that needs destroying. A compiler-lowered body is like this,
// though its type's destructor may not be trivial; it says so with
//   static constexpr bool dead_at_completion = true;
// and the strand is then popped past it without destroying it.
template <class Op>
inline constexpr bool dead_at_completion = [] {
    if constexpr (requires { Op::dead_at_completion; }) {
        return bool(Op::dead_at_completion);
    } else {
        return false;
    }
}();

template <class Sigs, class Sub>
inline constexpr bool sigs_within = [] {
    using big = as_list_t<Sigs>;
    return []<class... S>(type_list<S...>) {
        return ((index_in<S, big> < size_of<big>) && ...);
    }(as_list_t<Sub>());
}();

// ---- submit: connect and start, keeping only what outlives the call --------
// A sender may do both itself, with a member submit(rcvr), running on the
// machine stack and pushing what it keeps on the receiver's strand.
// Otherwise its operation is pushed whole and started. If that operation
// isn't dead at completion, it's pushed inside a wrapper that destroys it
// on its way to completing, so that popping the strand is enough.
template <class Child, class R>
struct owned_op {
    struct rcvr_t : operation_handle<rcvr_t, owned_op> {
        using base_t = operation_handle<rcvr_t, owned_op>;
        using base_t::base_t;

      private:
        friend base_t;

        // Inlinable: the child is at a fixed place in owned_op.
        template <class C>
        TH_INLINE static owned_op* parent_of(C* c) noexcept {
            return container_of<owned_op>(c, [](owned_op* p) { return &p->child; });
        }

        template <class Sig>
        TH_INLINE static void* destination_for(owned_op& self) noexcept {
            return destination_of<R, Sig>(self.rcvr);
        }
        TH_INLINE static env_of_t<R> env_for(owned_op& self) noexcept {
            return th::get_env(self.rcvr);
        }
        // The child's code has returned by the time this runs.
        template <class Sig>
        TH_TC TH_INLINE static auto resume(owned_op& self) noexcept {
            R r = std::move(self.rcvr);
            std::destroy_at(&self);
#if TH_MODE == TH_TAIL
            // r is a local: its handle, not r, reaches the tail call.
            TH_TR return go(r.template complete<Sig>());
#else
            return later<Sig>(r);
#endif
        }
        TH_INLINE static erased_handle abandon_for(owned_op& self) noexcept {
            R r = std::move(self.rcvr);
            std::destroy_at(&self);
            return r.abandon();
        }
    };

    [[no_unique_address]] receiver_member_t<R, owned_op> rcvr;
    connect_result_t<Child, rcvr_t> child;

    owned_op(Child&& c, R r) SLICE_CONNECT_NOEXCEPT
        : rcvr(std::move(r)), child(th::connect(std::move(c), rcvr_t(this))) {}
    owned_op(owned_op&&) = delete;
};

// Not noexcept where a push can fail: the failure goes to the entry point.
#if TH_MODE == TH_TAIL
// In TAIL mode the sender is a local of the entry point, which the tail call
// outlives. A sender that submits itself does it from its parts, by value
// (S::submit_parts(rcvr, parts...), where S::parts is a tuple of them): its
// own member function would be called on a local, and a class that isn't
// trivially copyable (std::tuple isn't) is passed by the address of a copy
// in the caller's frame. Any other sender is connected on the strand here,
// before the tail call (connect_pushed), and the tail call starts it.
template <class S>
inline constexpr bool submits_by_parts = requires { typename S::parts_t; };

template <class S, class R>
TH_INLINE auto& connect_pushed(S&& sndr, R rcvr) noexcept {
    using op_t = connect_result_t<S, R>;
    if constexpr (std::is_trivially_destructible_v<op_t> || dead_at_completion<op_t>) {
        void* p = frame_allocator_of(rcvr)->push(sizeof(op_t), alignof(op_t));
        return *::new (p) op_t(th::connect(std::forward<S>(sndr), std::move(rcvr)));
    } else {
        using own_t = owned_op<std::decay_t<S>, R>;
        void*  p    = frame_allocator_of(rcvr)->push(sizeof(own_t), alignof(own_t));
        own_t* own  = ::new (p) own_t(std::forward<S>(sndr), std::move(rcvr));
        return own->child;
    }
}
#else
template <class S, class R>
TH_INLINE auto submit(S&& sndr, R rcvr) SLICE_PUSH_NOEXCEPT {
    if constexpr (requires { std::forward<S>(sndr).submit(std::move(rcvr)); }) {
        return std::forward<S>(sndr).submit(std::move(rcvr));
    } else {
        using op_t = connect_result_t<S, R>;
        if constexpr (std::is_trivially_destructible_v<op_t> || dead_at_completion<op_t>) {
            SLICE_WITH_FRAME(rcvr, op_t, p, {
                auto* op = ::new (p) op_t(th::connect(std::forward<S>(sndr), std::move(rcvr)));
                return th::start(*op);
            });
        } else {
            using own_t = owned_op<std::decay_t<S>, R>;
            SLICE_WITH_FRAME(rcvr, own_t, p, {
                auto* own = ::new (p) own_t(std::forward<S>(sndr), std::move(rcvr));
                return th::start(own->child);
            });
        }
    }
}
#endif

// ---- prepare: connect, with the whole operation on the strand ---------------
// For SLICE_ALLOC_CONNECT. A sender may do it itself (prepare(rcvr), as a
// hand-lowered body does); otherwise its operation is pushed, inside the
// destroying wrapper if it isn't dead at completion.
template <class S, class R>
auto prepare(S&& sndr, R rcvr) {
    if constexpr (requires { std::forward<S>(sndr).prepare(std::move(rcvr)); }) {
        return std::forward<S>(sndr).prepare(std::move(rcvr));
    } else {
        strand* sp = frame_allocator_of(rcvr);
        using op_t = connect_result_t<S, R>;
        if constexpr (std::is_trivially_destructible_v<op_t> || dead_at_completion<op_t>) {
            return ::new (sp->push(sizeof(op_t), alignof(op_t)))
                op_t(th::connect(std::forward<S>(sndr), std::move(rcvr)));
        } else {
            using own_t = owned_op<std::decay_t<S>, R>;
            return ::new (sp->push(sizeof(own_t), alignof(own_t)))
                own_t(std::forward<S>(sndr), std::move(rcvr));
        }
    }
}
template <class Child, class R>
TH_INLINE auto start_prepared(owned_op<Child, R>* own) noexcept {
    return th::start(own->child);
}
template <class Op>
TH_INLINE auto start_prepared(Op* op) noexcept {
    return th::start(*op);
}

// The entry point for one factory, generated from its type.
template <class Sigs, class Obj, class Factory, class... Args>
struct fn_gen {
    static_assert(std::is_empty_v<Factory> && std::is_default_constructible_v<Factory>,
                  "the factory must be stateless");
    static_assert(std::is_nothrow_invocable_v<Factory, const Obj&, Args&...>,
                  "the factory must be noexcept");
    using rcvr_t                   = fn_receiver<Sigs>;
    static constexpr std::size_t n = rcvr_t::n;
    using sndr_t                   = std::invoke_result_t<Factory, const Obj&, Args&...>;
    using args_t                   = std::tuple<Args...>;
    static_assert(sigs_within<Sigs, completions_of_t<sndr_t, fn_env>>,
                  "the factory's sender completes in a way the function doesn't declare");

    // With the direct entry this is the body of the interface's virtual
    // function, so it's inlined there.
#if TH_MODE == TH_TAIL
    // The factory's sender is made here and handed on by value; the
    // arguments are the caller's, so pointers to them outlive this frame.
    #ifdef SLICE_DIRECT_ENTRY
    TH_INLINE
    #endif
    TH_TC static erased_result submit(const void*     obj,
                                      args_t*         args,
                                      fn_record<n>* k SLICE_OUT_PARAM,
                                      strand*         sp) noexcept {
        TH_TR return submit_i(static_cast<const Obj*>(obj),
                              args,
                              k SLICE_OUT_ARG,
                              sp,
                              std::index_sequence_for<Args...>(),
                              parts_seq());
    }
    static constexpr auto parts_seq() noexcept {
        if constexpr (submits_by_parts<sndr_t>) {
            return std::make_index_sequence<
                std::tuple_size_v<typename sndr_t::parts_t>>();
        } else {
            return std::index_sequence<>();
        }
    }
    template <std::size_t... I, std::size_t... J>
    TH_TC TH_INLINE static erased_result submit_i(const Obj*      obj,
                                                  args_t*         args,
                                                  fn_record<n>* k SLICE_OUT_PARAM,
                                                  strand*         sp,
                                                  std::index_sequence<I...>,
                                                  std::index_sequence<J...>) noexcept {
        if constexpr (submits_by_parts<sndr_t>) {
            sndr_t sndr = Factory{}(*obj, std::get<I>(*args)...);
            TH_TR return sndr_t::submit_parts(rcvr_t{k SLICE_OUT_ARG, sp},
                                              std::get<J>(sndr.args)...);
        } else {
            auto& op = connect_pushed(Factory{}(*obj, std::get<I>(*args)...),
                                      rcvr_t{k SLICE_OUT_ARG, sp});
            TH_TR return th::start(op);
        }
    }
#else
    #ifdef SLICE_DIRECT_ENTRY
    TH_INLINE
    #endif
    static erased_handle submit(const void* obj, args_t* args, fn_record<n>* k SLICE_OUT_PARAM,
                                strand* sp) noexcept {
        // Expanded in place, not through std::apply: see body_sender::submit.
        auto run = [&]<std::size_t... I>(std::index_sequence<I...>) __attribute__((always_inline)) {
            return settle(th::submit(Factory{}(*static_cast<const Obj*>(obj), std::get<I>(*args)...),
                                     rcvr_t{k SLICE_OUT_ARG, sp}));
        };
        if constexpr (push_throws) {
            // Only a push throws, and it throws before the frame it was for
            // exists, so there's nothing of this call's to destroy: the
            // arguments are still the caller's, and the caller pops the
            // strand to its mark when it's resumed.
            try {
                return run(std::index_sequence_for<Args...>());
            } catch (...) {
                rcvr_t r{k SLICE_OUT_ARG, sp};
    #if defined(SLICE_PUSH_ABANDON)
                sp->abandoned = std::current_exception();
                return r.abandon();
    #else
        #if defined(SLICE_PUSH_FAILURE_TYPED)
                ::new (r.template destination<push_failure_sig>()) stack_exhaustion{};
        #else
                ::new (r.template destination<push_failure_sig>())
                    std::exception_ptr(std::current_exception());
        #endif
                return r.template complete<push_failure_sig>();
    #endif
            }
        } else {
            return run(std::index_sequence_for<Args...>());
        }
    }
#endif

#ifdef SLICE_ALLOC_CONNECT
    using prepared_t = decltype(th::prepare(std::declval<sndr_t>(), std::declval<rcvr_t>()));
    static void* prepare(const void* obj, args_t* args, fn_record<n>* k,
                         strand* sp) SLICE_CONNECT_NOEXCEPT {
        auto run = [&]<std::size_t... I>(std::index_sequence<I...>) __attribute__((always_inline)) {
            return th::prepare(Factory{}(*static_cast<const Obj*>(obj), std::get<I>(*args)...),
                               rcvr_t{k, sp});
        };
    #if SLICE_ALLOC_CONNECT == 2
        try {
            return run(std::index_sequence_for<Args...>());
        } catch (...) {
            sp->pending = std::current_exception();
            return nullptr;
        }
    #else
        return run(std::index_sequence_for<Args...>());
    #endif
    }
    static erased_handle start(void* op) noexcept {
        return settle(start_prepared(static_cast<prepared_t>(op)));
    }
    static constexpr fn_entry<n, Args...> entry{&prepare, &start};
#else
    static constexpr fn_entry<n, Args...> entry{&submit};
#endif
};

// ---- The caller's side -----------------------------------------------------
template <class Sigs, class... Args>
class function;

template <class Fn, class R, bool Owns>
struct fn_op;

template <class Sigs, class... Args>
class function {
  public:
    // What crosses the erasure: the declared completions and, where a push
    // can fail, the failure's.
    using wire_t                   = wire_sigs_t<Sigs>;
    using list                     = as_list_t<wire_t>;
    static constexpr std::size_t n = size_of<list>;
    using entry_t                  = fn_entry<n, Args...>;
    using args_t                   = std::tuple<Args...>;
    template <class Obj, class Factory>
    using gen_t = fn_gen<wire_t, Obj, Factory, Args...>;

    template <class Obj, class Factory>
    function(const Obj& obj, Args&&... args, Factory) noexcept(
        (std::is_nothrow_move_constructible_v<Args> && ...))
        : entry_(&fn_gen<wire_t, Obj, Factory, Args...>::entry),
          obj_(&obj),
          args_(std::move(args)...) {}

    function(function&&) = default;

    // The declared completions and, if the environment's frame allocator
    // reports a failed push, the failure's.
    using declared_t = Sigs;
    template <class Env>
    static consteval auto get_completion_signatures() {
        if constexpr (allocator_reports<Env>) {
            return wire_t();
        } else {
            return Sigs();
        }
    }

    // Connecting an lvalue borrows the function, and with it the curried
    // arguments; the caller keeps it until the operation has completed.
    template <class R>
    fn_op<function, R, false> connect(R rcvr) & SLICE_CONNECT_NOEXCEPT {
        return {*this, std::move(rcvr)};
    }
    // Connecting an rvalue moves it into the operation.
    template <class R>
    fn_op<function, R, true> connect(R rcvr) && SLICE_CONNECT_NOEXCEPT {
        return {std::move(*this), std::move(rcvr)};
    }

  private:
    template <class, class, bool>
    friend struct fn_op;

#ifdef SLICE_ALLOC_CONNECT
    void* prepare_to(fn_record<n>* k, strand* sp) SLICE_CONNECT_NOEXCEPT {
        return entry_->prepare(obj_, &args_, k, sp);
    }
    erased_handle start_op(void* op) noexcept { return entry_->start(op); }
#else
    TH_TC TH_INLINE erased_result submit_to(fn_record<n>* k SLICE_OUT_PARAM,
                                            strand*         sp) noexcept {
        TH_TR return entry_->submit(obj_, &args_, k SLICE_OUT_ARG, sp);
    }
#endif

    const entry_t*      entry_;
    const void*         obj_;
    std::tuple<Args...> args_;
};

// ---- The direct entry (W-150) -----------------------------------------------
// `function` hides its entry behind a descriptor, so a call through an
// interface is two indirect calls: the virtual function, which only builds
// the `function`, and then the descriptor's submit. Here the interface's
// virtual function is the entry point itself, and what the caller holds
// names it statically: Tag::call(obj, args, k, sp) makes the virtual call.
// The curried arguments are still the caller's, and everything after the
// call is `function`'s.
template <class Sigs, class Tag, class... Args>
class direct_function {
#ifdef SLICE_ALLOC_CONNECT
    static_assert(false, "SLICE_ALLOC_CONNECT isn't built for the direct entry");
#endif
  public:
    using wire_t                   = wire_sigs_t<Sigs>;
    using list                     = as_list_t<wire_t>;
    static constexpr std::size_t n = size_of<list>;
    using args_t                   = std::tuple<Args...>;
    using iface_t                  = typename Tag::iface;
    template <class Obj, class Factory>
    using gen_t = fn_gen<wire_t, Obj, Factory, Args...>;

    TH_INLINE direct_function(const iface_t* obj, Args&&... args) noexcept(
        (std::is_nothrow_move_constructible_v<Args> && ...))
        : obj_(obj), args_(std::move(args)...) {}
    direct_function(direct_function&&) = default;

    // The declared completions and, if the environment's frame allocator
    // reports a failed push, the failure's.
    using declared_t = Sigs;
    template <class Env>
    static consteval auto get_completion_signatures() {
        if constexpr (allocator_reports<Env>) {
            return wire_t();
        } else {
            return Sigs();
        }
    }
    template <class R>
    fn_op<direct_function, R, false> connect(R rcvr) & noexcept {
        return {*this, std::move(rcvr)};
    }
    template <class R>
    fn_op<direct_function, R, true> connect(R rcvr) && noexcept {
        return {std::move(*this), std::move(rcvr)};
    }

  private:
    template <class, class, bool>
    friend struct fn_op;

    TH_TC TH_INLINE erased_result submit_to(fn_record<n>* k SLICE_OUT_PARAM,
                                            strand*         sp) noexcept {
        TH_TR return Tag::call(obj_, &args_, k SLICE_OUT_ARG, sp);
    }

    const iface_t*      obj_;
    std::tuple<Args...> args_;
};

template <class Fn, class R, bool Owns>
struct fn_op : fn_record<Fn::n> {
    static constexpr std::size_t n = Fn::n;
    using list                     = typename Fn::list;
    using record_t                 = fn_record<n>;

    using held_t = std::conditional_t<Owns, Fn, Fn*>;
    held_t fn;
    [[no_unique_address]] receiver_member_t<R, fn_op> rcvr;
    void*  mark = nullptr; // the strand's top before the call
#if SLICE_DEST == SLICE_DEST_ONCE
    void* saved[n];
#elif SLICE_DEST == SLICE_DEST_OUT
    void* out[n];
#endif

    Fn& f() noexcept {
        if constexpr (Owns) {
            return fn;
        } else {
            return *fn;
        }
    }
    strand* sp() noexcept { return frame_allocator_of(rcvr); }

#ifdef SLICE_ALLOC_CONNECT
    // The callee's whole operation is pushed here, in connect.
    void* op_ = nullptr;
    template <class F>
    fn_op(F&& f_, R r) SLICE_CONNECT_NOEXCEPT : record_t(&table),
                                                fn(hold(f_)),
                                                rcvr(std::move(r)) {
        static_assert(SLICE_DEST == SLICE_DEST_CHAIN);
        strand* s = sp();
        mark      = s->top();
    #if SLICE_ALLOC_CONNECT == 1
        try {
            op_ = f().prepare_to(this, s);
        } catch (...) {
            s->pop_to(mark); // what the callee had pushed before it failed
            throw;
        }
    #else
        op_ = f().prepare_to(this, s);
    #endif
    }
    fn_op(fn_op&&) = delete;

    erased_handle start() & noexcept {
    #ifdef SLICE_COUNT
        ++g_starts;
    #endif
    #if SLICE_ALLOC_CONNECT == 2
        if (op_ == nullptr) {
            strand* s = sp();
            s->pop_to(mark);
            ::new (destination_of<R, push_failure_sig>(rcvr))
                std::exception_ptr(std::move(s->pending));
            return settle(rcvr.template complete<push_failure_sig>());
        }
    #endif
        return f().start_op(op_);
    }
#else
    template <class F>
    fn_op(F&& f_, R r) noexcept : record_t(&table), fn(hold(f_)), rcvr(std::move(r)) {}
    fn_op(fn_op&&) = delete;

    TH_TC TH_INLINE erased_result start() & noexcept {
    #ifdef SLICE_COUNT
        ++g_starts;
    #endif
        resolve();
        strand* s = sp();
        mark      = s->top();
        TH_TR return f().submit_to(this SLICE_OUT_ARG_OP, s);
    }
#endif

  private:
    template <class F>
    static held_t hold(F& f_) noexcept {
        if constexpr (Owns) {
            return std::move(f_);
        } else {
            return &f_;
        }
    }

    // Ask the receiver once for every payload's destination (ONCE, RECORD,
    // OUT). CHAIN asks when the callee does.
    TH_INLINE void resolve() noexcept {
#if SLICE_DEST != SLICE_DEST_CHAIN
        for_each_index<n>([&]<std::size_t I>() {
            using Sig = nth_t<I, list>;
            if constexpr (has_payload<Sig> && offered<Sig>) {
    #if SLICE_DEST == SLICE_DEST_ONCE
                saved[I] = destination_of<R, Sig>(rcvr);
    #elif SLICE_DEST == SLICE_DEST_RECORD
                this->dests[I] = destination_of<R, Sig>(rcvr);
    #else
                out[I] = destination_of<R, Sig>(rcvr);
    #endif
            }
        });
#endif
    }

    static fn_op* self_of(void* k) noexcept {
        return static_cast<fn_op*>(static_cast<record_t*>(k));
    }
    template <class Sig>
    TH_TC static erased_result resume(void* k) noexcept {
        SLICE_NOTE_STACK(out);
        fn_op* self = self_of(k);
        self->sp()->pop_to(self->mark); // release at completion
#if TH_MODE == TH_TAIL
        TH_TR return later<Sig>(self->rcvr);
#else
        return settle(self->rcvr.template complete<Sig>());
#endif
    }
    template <class Sig>
    static void* dest(void* k) noexcept {
#if SLICE_DEST == SLICE_DEST_ONCE
        return self_of(k)->saved[index_in<Sig, list>];
#else
        return destination_of<R, Sig>(self_of(k)->rcvr);
#endif
    }
    static inplace_stop_token stop_token_of(void* k) noexcept {
        if constexpr (unstoppable<stop_token_of_t<R>>) {
            return {};
        } else {
            return get_stop_token(th::get_env(self_of(k)->rcvr));
        }
    }
    // The completions this receiver is offered: all of the wire's, except
    // that where the caller chooses the policy (SLICE_PUSH_POLICY) a receiver
    // whose frame allocator doesn't report isn't offered the failure's. The
    // wire still has its slot, which is then never reached.
    template <class Sig>
    static constexpr bool offered =
        !std::same_as<Sig, push_failure_sig> || allocator_reports<env_of_t<R>>
        || index_in<Sig, as_list_t<typename Fn::declared_t>> < size_of<as_list_t<typename Fn::declared_t>>;
    TH_TC static erased_result not_offered(void*) noexcept { std::terminate(); }
#ifdef SLICE_PUSH_ABANDON
    static erased_handle abandon(void* k) noexcept {
        fn_op* self = self_of(k);
        self->sp()->pop_to(self->mark);
        return self->rcvr.abandon();
    }
#endif
    static constexpr fn_table<n> make_table() {
        fn_table<n> t{};
        t.stop_token = &stop_token_of;
#ifdef SLICE_PUSH_ABANDON
        t.abandon = &abandon;
#endif
        for_each_index<n>([&]<std::size_t I>() {
            using Sig = nth_t<I, list>;
            if constexpr (offered<Sig>) {
                t.resume[I] = &resume<Sig>;
#if SLICE_DEST == SLICE_DEST_CHAIN || SLICE_DEST == SLICE_DEST_ONCE
                if constexpr (has_payload<Sig>) {
                    t.destination[I] = &dest<Sig>;
                }
#endif
            } else {
                t.resume[I] = &not_offered;
            }
        });
        return t;
    }
    static constexpr fn_table<n> table = make_table();
};

// ---- erase_handles: a lightweight firewall ----------------------------------
// Erases the handles that cross it and nothing else: the child's receiver
// forwards destinations and the environment to the parent's statically, but
// its completions, and the child's start, hand back erased handles. The
// child's types then stay out of the parent's, and the parent's out of the
// child's, at one indirect call per crossing.
template <class Child, class R>
struct erase_handles_op {
    struct rcvr_t : operation_handle<rcvr_t, erase_handles_op> {
        using base_t = operation_handle<rcvr_t, erase_handles_op>;
        using base_t::base_t;

      private:
        friend base_t;

        // Inlinable: the child is at a fixed place in erase_handles_op.
        template <class C>
        TH_INLINE static erase_handles_op* parent_of(C* c) noexcept {
            return container_of<erase_handles_op>(
                c, [](erase_handles_op* p) { return &p->child; });
        }

        template <class Sig>
        TH_INLINE static void* destination_for(erase_handles_op& self) noexcept {
            return destination_of<R, Sig>(self.rcvr);
        }
        TH_INLINE static env_of_t<R> env_for(erase_handles_op& self) noexcept {
            return th::get_env(self.rcvr);
        }
        template <class Sig>
        TH_TC TH_INLINE static erased_handle resume(erase_handles_op& self) noexcept {
#if TH_MODE == TH_TAIL
            static_assert(false,
                          "erase_handles isn't built in TAIL mode: no handle comes back");
#endif
            return erased_handle(later<Sig>(self.rcvr));
        }
        TH_INLINE static erased_handle abandon_for(erase_handles_op& self) noexcept {
            return self.rcvr.abandon();
        }
    };

    [[no_unique_address]] receiver_member_t<R, erase_handles_op> rcvr;
    connect_result_t<Child, rcvr_t> child;

    erase_handles_op(Child&& c, R r)
        : rcvr(std::move(r)), child(th::connect(std::move(c), rcvr_t(this))) {}
    erase_handles_op(erase_handles_op&&) = delete;

    TH_INLINE erased_handle start() & noexcept { return erased_handle(th::start(child)); }
};

template <class Child>
struct erase_handles_sender {
    Child child;
    template <class Env>
    static consteval auto get_completion_signatures() {
        return completions_of_t<Child, Env>();
    }
    template <class R>
    erase_handles_op<Child, R> connect(R rcvr) && {
        return {std::move(child), std::move(rcvr)};
    }
};
template <class Child>
erase_handles_sender<std::decay_t<Child>> erase_handles(Child&& c) {
    return {std::forward<Child>(c)};
}

} // namespace th
