// A reader-writer gate: read_locked(gate, child) runs child sharing the gate
// with other readers, write_locked(gate, child) runs it holding the gate
// alone. Waiters queue in arrival order; a reader arriving while a writer
// waits queues behind it. Each child's completion passes through.
//
// The releases, in DEFER (W: admit a waiter; R: our parent's completion):
//
//   a writer's, to a writer:         seq<back>(W, R), as serial_gate's
//   a writer's, to the readers at
//   the head of the queue:           seq<back>(par_list<back>(readers), R)
//   a reader's, others still reading: seq<back>(nothing, R), a yield
//   the last reader's, to a writer:  seq<back>(W, R)
//   anyone's, nobody waiting:        R, typed
//
// So on the driver that releases, every reader a writer admits starts before
// any of their continuations runs: a reader that completes inline during the
// launch yields its continuation to the back of the list. The guarantee is
// the releasing driver's only (W-168): a reader whose critical section moves
// to another thread completes, and continues, there, unordered with the
// launch, and nothing waits for the launch to end. Exclusion doesn't depend
// on it: the release that admits a reader happens before its start.
//
// The launch detaches the run of readers from the gate, and counts them in,
// under the gate's lock, before starting any; after that it touches only the
// readers' own operations. It reads each reader's link before starting it,
// and the last reader is started in tail position, so nothing touches the
// launch once a reader may have completed and released the gate.
//
// The other modes have the C++26 shape: each admission runs in a nested
// driver, then R. A reader's continuation can then run before the next
// reader starts, and the stack grows with each release in a cascade.
#pragma once
#include "algos.hpp"

#include <atomic>

namespace th {

class rw_gate {
  public:
    struct waiter {
        waiter*       next = nullptr;
        erased_handle admit; // start the protected child
        bool          writer = false;
    };

    // A waiter's admission, as a handle (serial_gate's, for this gate).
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

    // What a release leaves to do.
    enum class next_t : int {
        free,    // nobody waits, or (a reader's release) nobody holds the gate
        writer,  // `first` is a writer, who holds the gate now
        readers, // `first` heads a list of readers, who hold the gate now
        others,  // (a reader's release) other readers still hold the gate
    };
    struct handoff {
        next_t  next;
        waiter* first = nullptr;
    };

    rw_gate() noexcept       = default;
    rw_gate(rw_gate&&)       = delete;

    // True if w holds the gate now; otherwise w is queued.
    bool acquire(waiter& w) noexcept {
        lock();
        bool now = w.writer ? (!writer_ && readers_ == 0) : (!writer_ && head_ == nullptr);
        if (now) {
            if (w.writer) {
                writer_ = true;
            } else {
                ++readers_;
            }
        } else {
            w.next = nullptr;
            *tail_ = &w;
            tail_  = &w.next;
        }
        unlock();
        return now;
    }

    // A writer releases: to the next writer, or to every reader up to the
    // next writer, detached as a list, or nobody.
    handoff release() noexcept {
        lock();
        handoff h{next_t::free};
        waiter* w = head_;
        if (w == nullptr) {
            writer_ = false;
        } else if (w->writer) {
            pop(w);
            h = {next_t::writer, w};
        } else {
            writer_     = false;
            waiter* end = w;
            readers_    = 1;
            while (end->next != nullptr && !end->next->writer) {
                end = end->next;
                ++readers_;
            }
            head_     = end->next;
            end->next = nullptr;
            if (head_ == nullptr) {
                tail_ = &head_;
            }
            h = {next_t::readers, w};
        }
        unlock();
        return h;
    }

    // A reader releases: the last one hands the gate to a waiting writer (a
    // queued reader would have been admitted with the readers before it).
    handoff release_shared() noexcept {
        lock();
        handoff h{next_t::others};
        if (--readers_ == 0) {
            waiter* w = head_;
            if (w == nullptr) {
                h = {next_t::free};
            } else {
                pop(w);
                writer_ = true;
                h       = {next_t::writer, w};
            }
        }
        unlock();
        return h;
    }

    bool idle() noexcept {
        lock();
        bool i = !writer_ && readers_ == 0 && head_ == nullptr;
        unlock();
        return i;
    }

  private:
    void pop(waiter* w) noexcept {
        head_ = w->next;
        if (head_ == nullptr) {
            tail_ = &head_;
        }
    }
    void lock() noexcept {
        while (mu_.test_and_set(std::memory_order_acquire)) {
        }
    }
    void unlock() noexcept { mu_.clear(std::memory_order_release); }

    std::atomic_flag mu_      = ATOMIC_FLAG_INIT;
    bool             writer_  = false;
    long             readers_ = 0;
    waiter*          head_    = nullptr;
    waiter**         tail_    = &head_;
};

#if TH_MODE == TH_DEFER
// A gate waiter's storage: its place in the queue until it's admitted; then,
// if starting it leaves work over, that work's node. A reader is admitted
// only by a launch, which reads its link before starting it.
struct rw_waiter_storage {
    union {
        rw_gate::waiter q{};
        deferral        left;
    };
};

// par<P> over a run-time list (the `list` leaf): start every waiter in the
// list now; whatever one leaves erased runs later, deferred at P, in a node
// in that waiter's own operation. A waiter's admission is erased, so each
// but the last is one call, which follows its typed chain and returns what
// it leaves; the last is started in tail position. The storage is the list's
// head.
//
// A waiter's leftover is on the path to its critical section's completion,
// so its operation lives until the leftover has run, and its release (which
// reuses the storage) can't happen before.
template <placement P>
class par_list {
  public:
    constexpr par_list() noexcept {}

    TH_INLINE deferring_handle<par_list> operator()(rw_gate::waiter* first) noexcept {
        first_ = first;
        return deferring_handle<par_list>(this);
    }

    TH_INLINE rw_gate::admission defer(deferrer& d) noexcept {
        rw_gate::waiter* w = first_;
        for (;;) {
            rw_gate::waiter* next = w->next; // before w can complete
            if (next == nullptr) {
                return {w};
            }
            erased_handle e = w->admit(d); // erased: one call, which follows its chain
            if (e) {
                auto* s = reinterpret_cast<rw_waiter_storage*>(w);
                std::construct_at(&s->left);
                s->left.then = e;
                defer_at<P>(d, s->left);
            }
            w = next;
        }
    }

  private:
    rw_gate::waiter* first_ = nullptr;
};
#endif

template <bool Shared, class Child, class R>
struct rw_locked_op {
    struct rcvr_t : operation_handle<rcvr_t, rw_locked_op> {
        using base_t = operation_handle<rcvr_t, rw_locked_op>;
        using base_t::base_t;

      private:
        friend base_t;

        template <class C>
        TH_RUNTIME_INLINE static rw_locked_op* parent_of(C* c) noexcept {
            return container_of<rw_locked_op>(c, [](rw_locked_op* p) { return &p->child; });
        }

        template <class Sig>
        constexpr static void* destination_for(rw_locked_op& self) noexcept {
            return destination_of<R, Sig>(self.rcvr); // every payload passes through
        }

        TH_INLINE static env_of_t<R> env_for(rw_locked_op& self) noexcept {
            return th::get_env(self.rcvr);
        }

        template <class Sig>
        TH_INLINE static auto resume(rw_locked_op& self) noexcept {
            return self.template release<Sig>();
        }
    };

    rw_gate*                                                 gate;
    [[no_unique_address]] receiver_member_t<R, rw_locked_op> rcvr;
    connect_result_t<Child, rcvr_t>                          child;
#if TH_MODE == TH_DEFER
    // The waiter's storage (queue place, then a leftover's node) and the
    // release's never live at once: the release follows the critical
    // section, which follows any leftover.
    struct admit_readers {
        seq<placement::back, deferring_handle<par_list<placement::back>>> fork;
        par_list<placement::back>                                          launch;
    };
    union {
        rw_waiter_storage                            waiting{};
        seq<placement::back, rw_gate::admission>     handoff;   // W, then R
        admit_readers                                readers;   // the readers, then R
        seq<placement::back, no_operation>           yield;     // nothing, then R
    };
    TH_INLINE rw_gate::waiter& w() noexcept { return waiting.q; }
#else
    rw_gate::waiter waiting;
    TH_INLINE rw_gate::waiter& w() noexcept { return waiting; }
#endif

    constexpr rw_locked_op(rw_gate* g, Child&& c, R r) noexcept(
        noexcept(th::connect(std::declval<Child>(), std::declval<rcvr_t>())))
        : gate(g), rcvr(std::move(r)), child(th::connect(std::move(c), rcvr_t{this})) {}
    rw_locked_op(rw_locked_op&&) = delete;

    TH_INLINE auto start() & noexcept {
#if TH_MODE == TH_DEFER
        std::construct_at(&waiting);
#endif
        w().admit  = operation_handle<connect_result_t<Child, rcvr_t>>(&child);
        w().writer = !Shared;
        return either(
            gate->acquire(w()),
            [this] { return th::start(child); }, // ours now: start in tail position
            [] { return no_operation{}; });      // queued: admitted later
    }

    // The protected child has completed with Sig, its payload already at our
    // parent's destination.
    template <class Sig>
    TH_INLINE auto release() noexcept {
        rw_gate::handoff h = Shared ? gate->release_shared() : gate->release();
#if TH_MODE == TH_DEFER
        auto r = [this] { return erased_handle(later<Sig>(rcvr)); };
        return by_index<4>(int(h.next), [&]<std::size_t I>() {
            constexpr auto n = rw_gate::next_t(I);
            if constexpr (n == rw_gate::next_t::free) {
                return later<Sig>(rcvr);
            } else if constexpr (n == rw_gate::next_t::writer) {
                std::construct_at(&handoff);
                return handoff(rw_gate::admission{h.first}, r());
            } else if constexpr (n == rw_gate::next_t::readers) {
                std::construct_at(&readers);
                return readers.fork(readers.launch(h.first), r());
            } else {
                std::construct_at(&yield);
                return yield(no_operation{}, r());
            }
        });
#else
        if (h.next == rw_gate::next_t::writer) {
            th::run(rw_gate::admission{h.first}); // nested
        } else if (h.next == rw_gate::next_t::readers) {
            for (rw_gate::waiter* w = h.first; w != nullptr;) {
                rw_gate::waiter* next = w->next; // before w can complete
                th::run(rw_gate::admission{w});  // nested, one after another
                w = next;
            }
        }
        return later<Sig>(rcvr);
#endif
    }
};

template <bool Shared, class Child>
struct rw_locked_sender {
    rw_gate* gate;
    Child    child;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return completions_of_t<Child, Env>();
    }

    template <class R>
    constexpr rw_locked_op<Shared, Child, R> connect(R rcvr) && {
        return {gate, std::move(child), std::move(rcvr)};
    }
};
template <class Child>
constexpr rw_locked_sender<true, std::decay_t<Child>> read_locked(rw_gate& g, Child&& c) {
    return {&g, std::forward<Child>(c)};
}
template <class Child>
constexpr rw_locked_sender<false, std::decay_t<Child>> write_locked(rw_gate& g, Child&& c) {
    return {&g, std::forward<Child>(c)};
}

} // namespace th
