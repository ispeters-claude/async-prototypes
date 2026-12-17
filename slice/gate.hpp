// A serial gate (P4366R0's serial_gate, reduced): locked(gate, child) runs
// child while holding the gate, and child's completion passes through.
//
// Releasing the gate with a waiter queued has two things to continue: the
// waiter's admission (W, starting its protected child) and our own parent's
// completion (R). W runs first, so the gate passes on without sitting idle.
//
//   DEFER:  the release is seq_deferred<front, back>(W, R): W deferred to
//           the front of the driver's list, in the waiter's own node, and R
//           to the back, in ours. W is the waiter's work, not ours, so the
//           release doesn't return it: whoever follows our completion keeps
//           what it returns in a node of its own, which mustn't hold another
//           operation's work. The stack stays flat however long a cascade of
//           inline releases runs.
//   SLOT:   the same two, in the same places in the list. The release has the
//           deferrer in hand, so it needs no step of its own to run later and
//           no storage beyond our node. W doesn't go in `next`: that holds a
//           step's own successor, which a launch would move to its own node.
//   others: the C++26 shape. W runs in a nested driver, then R: the stack
//           grows with every release in a cascade.
//
// No thread-local state, no allocation, and nothing on the gate beyond its
// queue and a lock.
//
// TH_GATE_RELEASE, for measuring other ways of bounding the stack against
// DEFER's (the default is 0):
//   0: as above.
//   1: a scheduler hop: the release queues W on the gate's task queue
//      (g.hop), as a serial_gate given a scheduler would, and R runs now.
//      Whoever drains the queue runs W.
//   2: a thread-local trampoline: the release runs W on this thread's
//      trampoline, queued behind its work if one is running, or in a new one
//      that then runs what W's chain queues; then R. (1 and 2 are C++26's
//      ways; any mode.)
//   3: an ambient store with the deferrer's verbs: this thread's list, W
//      pushed at the front in the waiter's node and R at the back in ours,
//      as DEFER's release does; if no ambient driver is running, the release
//      becomes one and runs the list. The deferrer's form against the
//      thread-local form, everything else equal (any mode; meant for
//      VARIANT, which has no deferrer).
//   4: competitive succession (Dice, "Malthusian Locks"): the release frees
//      the gate and defers the next waiter (the heir) to the back, to
//      re-contend when it runs; R runs now. An heir that finds the gate taken
//      (a barger got it first) requeues at the front. DEFER only.
// TH_GATE_W_BACK (DEFER, release 0): W at the back of the list, before R,
// instead of at the front. Lucian's knob: how promptly R runs.
#pragma once
#include "algos.hpp"
#ifndef TH_GATE_RELEASE
    #define TH_GATE_RELEASE 0
#endif
#if TH_GATE_RELEASE == 1
    #include "sched.hpp"
#endif
#if TH_GATE_RELEASE == 4 && TH_MODE != TH_DEFER
    #error "competitive succession (TH_GATE_RELEASE=4) defers the heir: DEFER only"
#endif

#if TH_MODE == TH_SLOT && TH_GATE_RELEASE != 0
    #error "SLOT has only the protocol's own release (TH_GATE_RELEASE=0)"
#endif

#include <atomic>

namespace th {

class serial_gate {
  public:
    // next: the queue's link; then: the admission, starting the protected
    // child. In DEFER a waiter is a deferral, so that once it's out of the
    // queue its release can defer it as it is.
#if TH_HAS_DEFERRER && (TH_GATE_RELEASE == 0 || TH_GATE_RELEASE == 4)
    using waiter = deferral;
#else
    struct waiter {
        waiter*       next = nullptr;
        erased_handle then;
    #if TH_GATE_RELEASE == 1
        work_item hop; // W, queued
    #endif
    };
#endif

#if TH_GATE_RELEASE == 1
    task_queue* hop = nullptr; // where releases queue W

    TH_RUNTIME_INLINE void admit(waiter* w) noexcept {
        w->hop.work = w->then;
        hop->push(&w->hop);
    }
#elif TH_GATE_RELEASE == 2
    // This thread's trampoline: the waiters it has yet to admit, and whether
    // one is running.
    static inline thread_local waiter*  tls_head_   = nullptr;
    static inline thread_local waiter** tls_tail_   = &tls_head_;
    static inline thread_local bool     tls_active_ = false;

    static void admit(waiter* w) noexcept {
        struct {
            waiter*&  head;
            waiter**& tail;
            bool&     active;
        } t{tls_head_, tls_tail_, tls_active_};
        if (t.active) {
            w->next = nullptr;
            *t.tail = w;
            t.tail  = &w->next;
            return;
        }
        t.active = true;
        for (;;) {
            erased_handle e = w->then; // running it may end w's lifetime
            th::run(e);
            w = t.head;
            if (w == nullptr) {
                break;
            }
            t.head = w->next;
            if (t.head == nullptr) {
                t.tail = &t.head;
            }
        }
        t.active = false;
    }
#elif TH_GATE_RELEASE == 3
    // The ambient store: this thread's list, with the deferrer's verbs, and
    // whether a driver is running it.
    static inline thread_local waiter*  amb_head_   = nullptr;
    static inline thread_local waiter** amb_tail_   = &amb_head_;
    static inline thread_local bool     amb_active_ = false;

    static void amb_push_back(waiter* n) noexcept {
        TH_COUNT_PUSH();
        n->next    = nullptr;
        *amb_tail_ = n;
        amb_tail_  = &n->next;
    }
    static void amb_push_front(waiter* n) noexcept {
        TH_COUNT_PUSH();
        n->next = amb_head_;
        if (amb_head_ == nullptr) {
            amb_tail_ = &n->next;
        }
        amb_head_ = n;
    }
    static waiter* amb_pop() noexcept {
        waiter* n = amb_head_;
        if (n != nullptr) {
            TH_COUNT_POP();
            amb_head_ = n->next;
            if (amb_head_ == nullptr) {
                amb_tail_ = &amb_head_;
            }
        }
        return n;
    }

    // W at the front, in the waiter's node; R at the back, in ours. If no
    // ambient driver is running, become one.
    static void hand_over(waiter* w, waiter* r) noexcept {
        amb_push_back(r);
        amb_push_front(w);
        if (amb_active_) {
            return;
        }
        amb_active_ = true;
        while (waiter* n = amb_pop()) {
            erased_handle e = n->then; // running it may end n's lifetime
            TH_COUNT_STEP();
            th::run(e);
        }
        amb_active_ = false;
    }
#elif TH_GATE_RELEASE == 4
    // The gate is free now; the heir, if any, is out of the queue, to
    // re-contend when it runs.
    waiter* release_competitive() noexcept {
        lock();
        waiter* w = head_;
        if (w != nullptr) {
            head_ = w->next;
            if (head_ == nullptr) {
                tail_ = &head_;
            }
        }
        held_ = false;
        unlock();
        return w;
    }
    // An heir re-contends: true if it holds the gate now; otherwise it is
    // queued again, at the front.
    bool reacquire(waiter& w) noexcept {
        lock();
        if (!held_) {
            held_ = true;
            unlock();
            return true;
        }
        w.next = head_;
        if (head_ == nullptr) {
            tail_ = &w.next;
        }
        head_ = &w;
        unlock();
        return false;
    }
#endif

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
        TH_INLINE static auto resume(locked_op& self TH_AND_DRIVER) noexcept {
            return self.template release<Sig>(TH_PASS);
        }
    };

    serial_gate*                                         gate;
    [[no_unique_address]] receiver_member_t<R, locked_op> rcvr;
    connect_result_t<Child, rcvr_t>                      child;
#if TH_MODE == TH_DEFER && TH_GATE_RELEASE == 0
    // Our place in the gate's queue, until we hold the gate (the driver pops
    // it before running it, if we waited); then, if we release the gate to a
    // waiter, the release's storage. The two are never live at once, and the
    // release needs only a node, so it costs nothing beyond ours.
    union {
        serial_gate::waiter waiting{};
#ifdef TH_GATE_W_BACK
        seq_deferred<placement::back, placement::back> fork; // W, then R, at the back
#else
        seq_deferred<> fork; // W at the front, R at the back
#endif
    };
#elif TH_GATE_RELEASE == 4
    // Our place in the queue, or our node as heir; then the release's.
    union {
        serial_gate::waiter waiting{};
        defer_and<>         succeed; // the heir at the back, R now
    };
    // Re-contending as heir.
    struct contend_t {
        locked_op* self;
        TH_INLINE auto start() & noexcept {
            return either(
                self->gate->reacquire(self->waiting),
                [s = self] { return th::start(s->child); },
                [] { return no_operation{}; });
        }
    };
    contend_t contend{this};
#else
    // Our place in the queue; in SLOT, then R's node in the driver's list.
    serial_gate::waiter waiting;
    #if TH_GATE_RELEASE == 3
    serial_gate::waiter r_node; // R's node in the ambient store
    #endif
#endif

    constexpr locked_op(serial_gate* g, Child&& c, R r) noexcept(
        noexcept(th::connect(std::declval<Child>(), std::declval<rcvr_t>())))
        : gate(g), rcvr(std::move(r)), child(th::connect(std::move(c), rcvr_t{this})) {}
    locked_op(locked_op&&) = delete;
    TH_CHECKS_NODES(locked_op)

    TH_INLINE auto start(TH_DRIVER) & noexcept {
#if TH_MODE == TH_DEFER && (TH_GATE_RELEASE == 0 || TH_GATE_RELEASE == 4)
        std::construct_at(&waiting);
#endif
#if TH_GATE_RELEASE == 4
        waiting.then = operation_handle<contend_t>(&contend); // woken: re-contend
#else
        waiting.then = operation_handle<connect_result_t<Child, rcvr_t>>(&child);
#endif
        return either(
            gate->acquire(waiting),
            [this TH_AND_CAPTURE] TH_BRANCH {
                return th::start(child TH_AND_PASS);
            },                              // ours now: start in tail position
            [] { return no_operation{}; }); // queued: admitted later
    }

    // The protected child has completed with Sig, its payload already at our
    // parent's destination. Free the gate, or hand it to the next waiter.
    template <class Sig>
    TH_INLINE auto release(TH_DRIVER) noexcept {
#if TH_MODE == TH_SLOT
        serial_gate::waiter* w = gate->release();
        return either(
            w == nullptr,
            [&] TH_BRANCH { return later<Sig>(rcvr, th_deferrer_); },
            [&] TH_BRANCH {
                waiting.then = erased_handle(rcvr.template complete<Sig>());
    #ifdef TH_GATE_W_BACK
                th_deferrer_.push_back(*w);
    #else
                th_deferrer_.push_front(*w);
    #endif
                th_deferrer_.push_back(waiting);
                return no_operation{};
            });
#elif TH_GATE_RELEASE == 4
        serial_gate::waiter* w = gate->release_competitive();
        return either(
            w == nullptr,
            [this] { return later<Sig>(rcvr); },
            [this, w] {
                std::construct_at(&succeed);
                return succeed(*w, erased_handle(later<Sig>(rcvr)));
            });
#elif TH_GATE_RELEASE == 3
        serial_gate::waiter* w = gate->release();
        return either(
            w == nullptr,
            [this] { return later<Sig>(rcvr); },
            [this, w] {
                r_node.then = erased_handle(later<Sig>(rcvr));
                serial_gate::hand_over(w, &r_node);
                return no_operation{};
            });
#elif TH_GATE_RELEASE != 0
        serial_gate::waiter* w = gate->release();
        if (w != nullptr) {
            gate->admit(w); // queued on the scheduler, or on this thread's trampoline
        }
        return later<Sig>(rcvr);
#elif TH_MODE == TH_DEFER
        serial_gate::waiter* w = gate->release();
        return either(
            w == nullptr,
            [this] { return later<Sig>(rcvr); },
            [this, w] {
                // We hold the gate, so waiting is out of its queue: reuse it.
                std::construct_at(&fork);
                return fork(*w, erased_handle(later<Sig>(rcvr)));
            });
#else
        serial_gate::waiter* w = gate->release();
        if (w != nullptr) {
            th::run(w->then); // nested: the stack grows with each release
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
