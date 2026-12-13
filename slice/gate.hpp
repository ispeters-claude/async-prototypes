// A serial gate (P4366R0's serial_gate, reduced): locked(gate, child) runs
// child while holding the gate, and child's completion passes through.
//
// Releasing the gate with a waiter queued has two things to continue: the
// waiter's admission (W, starting its protected child) and our own parent's
// completion (R). W runs first, so the gate passes on without sitting idle.
//
//   DEFER:  the release is seq<back>(W, R): W now, R deferred to the back of
//           the driver's list. The stack stays flat however long a cascade
//           of inline releases runs.
//   others: the C++26 shape. W runs in a nested driver, then R: the stack
//           grows with every release in a cascade.
//
// No thread-local state, no allocation, and nothing on the gate beyond its
// queue and a lock.
#pragma once
#include "algos.hpp"

#include <atomic>

namespace th {

class serial_gate {
  public:
    struct waiter {
        waiter*       next = nullptr;
        erased_handle admit; // start the protected child
    };

    // A waiter's admission, as a handle: it costs the waiter's address,
    // where its erased handle would cost two words.
    struct admission {
        waiter*                 w;
        TH_INLINE erased_handle operator()() const noexcept { return w->admit; }
        constexpr operator erased_handle() const noexcept { return {&thunk, w}; }

      private:
        static constexpr erased_handle thunk(TH_ERASED_PARAMS(data)) noexcept {
            erased_handle e = static_cast<waiter*>(data)->admit;
            TH_CONTINUE(e);
        }
    };

    serial_gate() noexcept = default;
    serial_gate(serial_gate&&) = delete;

    // True if w holds the gate now; otherwise w is queued.
    bool acquire(waiter& w) noexcept {
        lock();
        if (!held_) {
            held_ = true;
            unlock();
            return true;
        }
        w.next = nullptr;
        *tail_ = &w;
        tail_  = &w.next;
        unlock();
        return false;
    }

    // The next waiter, who holds the gate now; or null, and the gate is free.
    waiter* release() noexcept {
        lock();
        waiter* w = head_;
        if (w == nullptr) {
            held_ = false;
        } else {
            head_ = w->next;
            if (head_ == nullptr) {
                tail_ = &head_;
            }
        }
        unlock();
        return w;
    }

    bool idle() noexcept {
        lock();
        bool i = !held_ && head_ == nullptr;
        unlock();
        return i;
    }

  private:
    void lock() noexcept {
        while (mu_.test_and_set(std::memory_order_acquire)) {
        }
    }
    void unlock() noexcept { mu_.clear(std::memory_order_release); }

    std::atomic_flag mu_   = ATOMIC_FLAG_INIT;
    bool             held_ = false;
    waiter*          head_ = nullptr;
    waiter**         tail_ = &head_;
};

template <class Child, class R>
struct locked_op {
    struct rcvr_t : operation_handle<rcvr_t, locked_op> {
        using base_t = operation_handle<rcvr_t, locked_op>;
        using base_t::base_t;

      private:
        friend base_t;

        template <class C>
        TH_RUNTIME_INLINE static locked_op* parent_of(C* c) noexcept {
            return container_of<locked_op>(c, [](locked_op* p) { return &p->child; });
        }

        template <class Sig>
        constexpr static void* destination_for(locked_op& self) noexcept {
            return destination_of<R, Sig>(self.rcvr); // every payload passes through
        }

        TH_INLINE static env_of_t<R> env_for(locked_op& self) noexcept {
            return th::get_env(self.rcvr);
        }

        template <class Sig>
        TH_INLINE static auto resume(locked_op& self) noexcept {
            return self.template release<Sig>();
        }
    };

    serial_gate*                                         gate;
    [[no_unique_address]] receiver_member_t<R, locked_op> rcvr;
    connect_result_t<Child, rcvr_t>                      child;
#if TH_MODE == TH_DEFER
    // Our place in the gate's queue, until we hold the gate; then, if we
    // release it to a waiter, the release's storage. The two are never live
    // at once, so the fork costs only the waiter's address beyond the node.
    union {
        serial_gate::waiter                           waiting{};
        seq<placement::back, serial_gate::admission> fork; // W, then R
    };
#else
    serial_gate::waiter waiting;
#endif

    constexpr locked_op(serial_gate* g, Child&& c, R r) noexcept(
        noexcept(th::connect(std::declval<Child>(), std::declval<rcvr_t>())))
        : gate(g), rcvr(std::move(r)), child(th::connect(std::move(c), rcvr_t{this})) {}
    locked_op(locked_op&&) = delete;

    TH_INLINE auto start() & noexcept {
#if TH_MODE == TH_DEFER
        std::construct_at(&waiting);
#endif
        waiting.admit = operation_handle<connect_result_t<Child, rcvr_t>>(&child);
        return either(
            gate->acquire(waiting),
            [this] { return th::start(child); }, // ours now: start in tail position
            [] { return no_operation{}; });      // queued: admitted later
    }

    // The protected child has completed with Sig, its payload already at our
    // parent's destination. Free the gate, or hand it to the next waiter.
    template <class Sig>
    TH_INLINE auto release() noexcept {
        serial_gate::waiter* w = gate->release();
#if TH_MODE == TH_DEFER
        return either(
            w == nullptr,
            [this] { return later<Sig>(rcvr); },
            [this, w] {
                // We hold the gate, so waiting is out of its queue: reuse it.
                std::construct_at(&fork);
                return fork(serial_gate::admission{w}, erased_handle(later<Sig>(rcvr)));
            });
#else
        if (w != nullptr) {
            th::run(w->admit); // nested: the stack grows with each release
        }
        return later<Sig>(rcvr);
#endif
    }
};

template <class Child>
struct locked_sender {
    serial_gate* gate;
    Child        child;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return completions_of_t<Child, Env>();
    }

    template <class R>
    constexpr locked_op<Child, R> connect(R rcvr) && {
        return {gate, std::move(child), std::move(rcvr)};
    }
};
template <class Child>
constexpr locked_sender<std::decay_t<Child>> locked(serial_gate& g, Child&& c) {
    return {&g, std::forward<Child>(c)};
}

} // namespace th
