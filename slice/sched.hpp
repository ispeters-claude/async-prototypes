// Asynchronous completion: a queue of erased handles, a run_loop and a
// thread pool that drain one, schedulers, schedule(), continues_on(),
// starts_on(), on(), and sync_wait().
//
// A completion that happens on another thread, or later, arrives through a
// queue, and what a queue holds is an erased handle: whoever drains it runs
// each handle with run(), so a typed chain still runs inline from there.
//
// schedule()'s completion signatures depend on the environment it's
// connected in: it declares set_stopped_t() only if the receiver's stop
// token can be stopped, and completes stopped if stop has been requested by
// the time it runs.
#pragma once
#include "algos.hpp"

#include <condition_variable>
#include <cstddef>
#include <exception>
#include <mutex>
#include <optional>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace th {

// SLICE_RESOURCE_PROBE: which resource's driver is running on this thread,
// for the checks (the protocol itself asks the deferrer).
#ifdef SLICE_RESOURCE_PROBE
inline thread_local const void* g_current_resource = nullptr;
struct resource_scope {
    const void* saved;
    explicit resource_scope(const void* r) noexcept : saved(g_current_resource) {
        g_current_resource = r;
    }
    ~resource_scope() { g_current_resource = saved; }
};
#endif

// ---- The queue ------------------------------------------------------------
// An item: what to run, and the queue's link. An operation state that waits
// in a queue derives from it.
struct work_item {
    work_item*    next = nullptr;
    erased_handle work;
};

// A FIFO of tasks, safe to push to and pop from on any thread. pop() waits
// for a task, and returns nullptr once finish() has been called and the
// queue is empty.
//
// push() and finish() notify while holding the lock. Either can be the last
// thing another thread does before the queue's owner stops waiting and
// destroys the queue (sync_wait's run_loop, when the completion arrives on a
// pool's thread), so the notifier must be done with the condition variable
// before the waiter can return.
class task_queue {
  public:
    void push(work_item* t) noexcept {
        std::lock_guard lock(mutex_);
        t->next = nullptr;
        *tail_  = t;
        tail_   = &t->next;
        cv_.notify_one();
    }

    work_item* pop() noexcept {
        std::unique_lock lock(mutex_);
        cv_.wait(lock, [&] { return head_ != nullptr || finishing_; });
        work_item* t = head_;
        if (t != nullptr) {
            head_ = t->next;
            if (head_ == nullptr) {
                tail_ = &head_;
            }
        }
        return t;
    }

    work_item* try_pop() noexcept {
        std::lock_guard lock(mutex_);
        work_item* t = head_;
        if (t != nullptr) {
            head_ = t->next;
            if (head_ == nullptr) {
                tail_ = &head_;
            }
        }
        return t;
    }

    void finish() noexcept {
        std::lock_guard lock(mutex_);
        finishing_ = true;
        cv_.notify_all();
    }

    // Run the tasks queued now, and any they queue, without waiting for more
    // (a run_loop's owner draining it in place).
    void poll(const void* context = nullptr) noexcept {
#if TH_HAS_DEFERRER
        trampoline driver(context);
        while (work_item* t = try_pop()) {
            erased_handle work = t->work;
            driver.run(work);
        }
#else
        (void)context;
        while (work_item* t = try_pop()) {
            erased_handle work = t->work;
            th::run(work);
        }
#endif
    }

    // Run tasks until finish() has been called and none are left. A task's
    // handle is copied out first: running it may end the task's lifetime.
    // context is the token of the resource the draining thread runs: in
    // DEFER, one driver runs every task, each chain and its deferred work
    // before the next task.
    void drain(const void* context = nullptr) noexcept {
#ifdef SLICE_RESOURCE_PROBE
        resource_scope scope(context);
#endif
#if TH_HAS_DEFERRER
        trampoline driver(context);
        while (work_item* t = pop()) {
            erased_handle work = t->work;
            driver.run(work);
        }
#else
        (void)context;
        while (work_item* t = pop()) {
            erased_handle work = t->work;
            th::run(work);
        }
#endif
    }

  private:
    std::mutex              mutex_;
    std::condition_variable cv_;
    work_item*                   head_      = nullptr;
    work_item**                  tail_      = &head_;
    bool                    finishing_ = false;
};

// ---- schedule() -----------------------------------------------------------
// Onto any queue with push(task*).
template <class Queue>
struct basic_schedule_sender {
    Queue* queue;

    template <class Env>
    static consteval auto get_completion_signatures() {
        using stopped = std::conditional_t<
            unstoppable<decltype(get_stop_token(std::declval<const Env&>()))>,
            completion_signatures<>,
            completion_signatures<set_stopped_t()>>;
        return concat_t<completion_signatures<set_value_t()>, stopped>();
    }

    template <class R>
    struct op : work_item {
        [[no_unique_address]] receiver_member_t<R, op> rcvr;
        Queue* queue;

        op(R r, Queue* q) noexcept : rcvr(std::move(r)), queue(q) {}
        op(op&&) = delete;

        // Run from the queue: complete, then settle what the completion hands
        // back, so that a typed chain runs inline here.
        static erased_result execute(TH_ERASED_PARAMS(p)) noexcept {
            auto& self = *static_cast<op*>(p);
#if TH_MODE == TH_SLOT
            return self.complete(driver_ref<>(th_deferrer_));
#else
            TH_FINISH(self.complete());
#endif
        }
        TH_INLINE auto complete(TH_DRIVER) noexcept {
            if constexpr (unstoppable<stop_token_of_t<R>>) {
                return th::set_value(rcvr TH_AND_PASS);
            } else {
                return either(
                    get_stop_token(th::get_env(rcvr)).stop_requested(),
                    [&] TH_BRANCH { return th::set_stopped(rcvr TH_AND_PASS); },
                    [&] TH_BRANCH { return th::set_value(rcvr TH_AND_PASS); });
            }
        }

        TH_INLINE no_operation start(TH_DRIVER) & noexcept {
            this->work = erased_handle(&execute, static_cast<void*>(this));
            queue->push(this);
            return {};
        }
    };

    template <class R>
    op<R> connect(R rcvr) && noexcept {
        return op<R>(std::move(rcvr), queue);
    }
};
using schedule_sender = basic_schedule_sender<task_queue>;

// A scheduler: something to schedule() on, and a queue that something
// drains.
//
// A scheduler's context() is the token its resource's drivers pass to their
// trampolines (deferrer::context()): for a queue, the queue.
struct queue_scheduler {
    task_queue*     queue;
    schedule_sender schedule() const noexcept { return {queue}; }
    const void*     context() const noexcept { return queue; }
    friend bool     operator==(queue_scheduler, queue_scheduler) = default;
};

template <class Sch>
TH_INLINE auto schedule(Sch&& sch) noexcept {
    return std::forward<Sch>(sch).schedule();
}

// ---- run_loop and thread_pool ---------------------------------------------
// A run_loop is drained by whoever calls run(), until finish().
class run_loop {
  public:
    queue_scheduler get_scheduler() noexcept { return {&queue_}; }
    void            run() noexcept { queue_.drain(&queue_); }
    void            finish() noexcept { queue_.finish(); }

  private:
    task_queue queue_;
};

// A thread_pool is drained by its own threads, until it is destroyed.
class thread_pool {
  public:
    explicit thread_pool(std::size_t n) {
        threads_.reserve(n);
        for (std::size_t i = 0; i < n; ++i) {
            threads_.emplace_back([this] { queue_.drain(&queue_); });
        }
    }
    thread_pool(thread_pool&&) = delete;
    ~thread_pool() {
        queue_.finish();
        for (auto& t : threads_) {
            t.join();
        }
    }
    queue_scheduler get_scheduler() noexcept { return {&queue_}; }

  private:
    task_queue               queue_;
    std::vector<std::thread> threads_;
};

// ---- A serializing executor ------------------------------------------------
// Runs its tasks one at a time, in order, on another scheduler's threads (as
// Asio's strand does). It is an execution resource of its own: its drain task
// owns a driver with the executor's own token. That's needed whatever
// affinity asks: on the pool's driver, a fork's deferred continuation would
// run after the executor had released its serialization. A drain runs at
// most `batch` tasks, each with its deferred work, and then gives the
// thread back.
class serial_executor {
  public:
    explicit serial_executor(queue_scheduler under, int batch = 16) noexcept
        : under_(under), batch_(batch) {
        drain_.work = erased_handle(&drain, static_cast<void*>(this));
    }
    serial_executor(serial_executor&&) = delete;

    struct scheduler {
        serial_executor* ex;
        basic_schedule_sender<serial_executor> schedule() const noexcept { return {ex}; }
        const void* context() const noexcept { return ex; } // its drains' token
        friend bool operator==(scheduler, scheduler) = default;
    };
    scheduler get_scheduler() noexcept { return {this}; }

    void push(work_item* t) noexcept {
        bool start;
        {
            std::lock_guard lock(mutex_);
            t->next = nullptr;
            *tail_  = t;
            tail_   = &t->next;
            start   = !active_;
            active_ = true;
        }
        if (start) {
            under_.queue->push(&drain_);
        }
    }

  private:
    work_item* pop() noexcept {
        std::lock_guard lock(mutex_);
        work_item*           t = head_;
        if (t != nullptr) {
            head_ = t->next;
            if (head_ == nullptr) {
                tail_ = &head_;
            }
        } else {
            active_ = false;
        }
        return t;
    }

    static erased_result drain(TH_ERASED_PARAMS(p)) noexcept {
        auto& self = *static_cast<serial_executor*>(p);
        {
    #ifdef SLICE_RESOURCE_PROBE
            resource_scope scope(&self);
    #endif
#if TH_HAS_DEFERRER
            trampoline driver(&self);
#endif
            for (int i = 0; i < self.batch_; ++i) {
                work_item* t = self.pop();
                if (t == nullptr) {
                    return no_operation{}; // inactive: the next push starts a drain
                }
                erased_handle work = t->work;
#if TH_HAS_DEFERRER
                driver.run(work); // the task and everything it deferred
#else
                th::run(work);
    #endif
            }
        }
        // Still active: give the thread back and carry on later.
        self.under_.queue->push(&self.drain_);
        return no_operation{};
    }

    queue_scheduler under_;
    int             batch_;
    work_item            drain_;
    std::mutex      mutex_;
    work_item*           head_   = nullptr;
    work_item**          tail_   = &head_;
    bool            active_ = false;
};

// ---- continues_on ---------------------------------------------------------
// Completes as the child does, but from sch's context: when the child
// completes, schedule on sch, then deliver. The child's payload goes straight
// to the receiver's destination where its signature is already decayed, so
// nothing is moved for the hop; a signature that decays (a reference) is
// staged here and decay-copied after the hop, as C++26 does.
template <class Sig>
inline constexpr bool decays = !std::same_as<Sig, decayed_t<Sig>>;

// Whether decay-copying a completion's arguments can't throw.
template <class Sig>
inline constexpr bool nothrow_decay_copy = false;
template <class Tag, class... As>
inline constexpr bool nothrow_decay_copy<Tag(As...)> =
    nothrow_payload<Tag(std::decay_t<As>...), As...>;

    #ifdef SLICE_COUNT
// affine's fast paths and reschedules, for the checks.
inline std::atomic<long> g_affine_fast{0}, g_affine_hops{0};
    #endif

// Affine (affine below): the same, but in DEFER the hop is skipped where the
// child completes on sch's resource. The child's completion compares its
// driver's token with sch's (sch.context(), known at connect: an erased
// scheduler captures it when it's made, so this is a pointer comparison and
// no call). Equal: deliver now. Different, or either unknown: hop. The
// hop's completion delivers unconditionally. A scheduler with no context()
// leaves the start to record its driver's token, which [exec.affine]/7 makes
// sch's. Elsewhere there is no token, and affine always hops, as C++26's
// does. Affine's hop is unstoppable ([exec.affine]/4): its schedule sees no
// stop token.
template <class Child, class Sch, class R, bool Affine = false>
struct continues_on_op {
    using env_t                    = env_of_t<R>;
    using child_list               = as_list_t<completions_of_t<Child, env_t>>;
    using hop_sender               = decltype(th::schedule(std::declval<Sch>()));
    using hop_env_t                = std::conditional_t<Affine, empty_env, env_t>;
    static constexpr std::size_t n = size_of<child_list>;
    static constexpr bool sch_token = requires(const Sch& s) { s.context(); };

    struct child_rcvr : operation_handle<child_rcvr, continues_on_op> {
        using base_t = operation_handle<child_rcvr, continues_on_op>;
        using base_t::base_t;

      private:
        friend base_t;

        // Inlinable: the child is at a fixed place in continues_on_op.
        template <class C>
        TH_RUNTIME_INLINE static continues_on_op* parent_of(C* c) noexcept {
            return container_of<continues_on_op>(
                c, [](continues_on_op* p) { return &p->child; });
        }

        template <class Sig>
        static void* destination_for(continues_on_op& self) noexcept {
            if constexpr (decays<Sig>) {
                return self.staged.template destination<Sig>();
            } else {
                return destination_of<R, Sig>(self.rcvr);
            }
        }
        TH_INLINE static env_t env_for(continues_on_op& self) noexcept {
            return th::get_env(self.rcvr);
        }

        // Remember which completion arrived, then hop (affine: perhaps).
        template <class Sig>
        TH_INLINE static auto resume(continues_on_op& self TH_AND_DRIVER) noexcept {
            self.which = int(index_in<Sig, child_list>);
    #if TH_MODE == TH_DEFER
            if constexpr (Affine) {
                return deferring_handle<check_step>(&self.check_);
            } else
#elif TH_MODE == TH_SLOT
            if constexpr (Affine) {
                return self.check(th_deferrer_);
            } else
#endif
            {
#ifdef SLICE_COUNT
                if constexpr (Affine) {
                    g_affine_hops.fetch_add(1, std::memory_order_relaxed);
                }
    #endif
                return start_later(self.hop TH_AND_PASS);
            }
        }
    };

    struct hop_rcvr : operation_handle<hop_rcvr, continues_on_op> {
        using base_t = operation_handle<hop_rcvr, continues_on_op>;
        using base_t::base_t;

      private:
        friend base_t;

        // Inlinable: the child is at a fixed place in continues_on_op.
        template <class C>
        TH_RUNTIME_INLINE static continues_on_op* parent_of(C* c) noexcept {
            return container_of<continues_on_op>(
                c, [](continues_on_op* p) { return &p->hop; });
        }

        template <class Sig>
        static void* destination_for(continues_on_op&) noexcept {
            static_assert(!has_payload<Sig>,
                          "a scheduler's completion carries nothing here");
            return nullptr;
        }
        TH_INLINE static hop_env_t env_for(continues_on_op& self) noexcept {
            if constexpr (Affine) {
                return {};
            } else {
                return th::get_env(self.rcvr);
            }
        }

        template <class Sig>
        TH_INLINE static auto resume(continues_on_op& self TH_AND_DRIVER) noexcept {
            if constexpr (std::same_as<Sig, set_value_t()>) {
                return self.deliver(TH_PASS);
            } else {
                self.drop(); // the child's payload won't be delivered
                return later<Sig>(self.rcvr TH_AND_PASS);
            }
        }
    };

    #if TH_MODE == TH_DEFER
    // affine's two steps that read the driver's token.
    struct start_step {
        continues_on_op* op;
        TH_INLINE auto   defer(deferrer& d) noexcept {
            op->token = d.context();
            return th::start(op->child);
        }
    };
    struct check_step {
        continues_on_op* op;
        TH_INLINE auto   defer(deferrer& d) noexcept {
            const void* here = d.context();
            return either(
                op->token != nullptr && op->token == here,
                [this] {
        #ifdef SLICE_COUNT
                    g_affine_fast.fetch_add(1, std::memory_order_relaxed);
        #endif
                    return op->deliver();
                },
                [this] {
        #ifdef SLICE_COUNT
                    g_affine_hops.fetch_add(1, std::memory_order_relaxed);
        #endif
                    return start_later(op->hop);
                });
        }
    };
    const void* token = nullptr;
    start_step  start_{this};
    check_step  check_{this};
#elif TH_MODE == TH_SLOT
    // Every step has the driver, so affine's check is an ordinary step.
    TH_INLINE auto check(auto d) noexcept {
        const void* here = d.context();
        return either(
            token != nullptr && token == here,
            [&] TH_BRANCH {
    #ifdef SLICE_COUNT
                g_affine_fast.fetch_add(1, std::memory_order_relaxed);
    #endif
                return deliver(d);
            },
            [&] TH_BRANCH {
    #ifdef SLICE_COUNT
                g_affine_hops.fetch_add(1, std::memory_order_relaxed);
    #endif
                return start_later(hop, d);
            });
    }
    const void* token = nullptr;
#endif

    [[no_unique_address]] receiver_member_t<R, continues_on_op> rcvr;
    int                                    which = -1;
    storage_for_t<child_list>              staged; // only for signatures that decay
    connect_result_t<Child, child_rcvr>    child;
    connect_result_t<hop_sender, hop_rcvr> hop;

    continues_on_op(Child&& c, Sch sch, R r)
        : rcvr(std::move(r)),
          child(th::connect(std::move(c), child_rcvr(this))),
          hop(th::connect(th::schedule(sch), hop_rcvr(this))) {
#if TH_HAS_DEFERRER
        if constexpr (Affine && sch_token) {
            token = sch.context();
        }
#endif
    }
    continues_on_op(continues_on_op&&) = delete;

    TH_INLINE auto start(TH_DRIVER) & noexcept {
    #if TH_MODE == TH_DEFER
        if constexpr (Affine && !sch_token) {
            return deferring_handle<start_step>(&start_);
        } else
#elif TH_MODE == TH_SLOT
        if constexpr (Affine && !sch_token) {
            token = th_deferrer_.context();
        }
#endif
        {
            return th::start(child TH_AND_PASS);
        }
    }

    TH_INLINE auto deliver(TH_DRIVER) noexcept {
        return by_index<n>(which, [this TH_AND_CAPTURE]<std::size_t I>() TH_BRANCH_ATTR {
            using Sig = nth_t<I, child_list>;
            if constexpr (!decays<Sig>) {
                return later<Sig>(rcvr TH_AND_PASS);
            } else {
                return apply_payload<Sig>(
                    staged.template address<Sig>(),
                    [this TH_AND_CAPTURE](auto&&... as) TH_BRANCH_ATTR {
                        return try_complete_with<decayed_t<Sig>>(
                            rcvr TH_AND_PASS, static_cast<decltype(as)&&>(as)...);
                    });
            }
        });
    }

    void drop() noexcept {
        for_each_index<n>([&]<std::size_t I>() {
            using Sig = nth_t<I, child_list>;
            if (which == int(I)) {
                if constexpr (decays<Sig>) {
                    destroy_payload<Sig>(staged.template address<Sig>());
                } else if constexpr (has_payload<Sig>) {
                    destroy_payload<Sig>(destination_of<R, Sig>(rcvr));
                }
            }
        });
    }
};

// The scheduler's completions other than its value.
template <class Sch, class Env>
using hop_extra_sigs = to_sigs_t<
    decltype(select_t<
                 set_error_t,
                 completions_of_t<decltype(th::schedule(std::declval<Sch>())), Env>>() +
             select_t<
                 set_stopped_t,
                 completions_of_t<decltype(th::schedule(std::declval<Sch>())), Env>>())>;

template <class Child, class Sch, bool Affine = false>
struct continues_on_sender {
    Child child;
    Sch   sch;

    template <class Env>
    static consteval auto get_completion_signatures() {
        using child_list              = as_list_t<completions_of_t<Child, Env>>;
        constexpr bool nothrow_copies = []<class... S>(type_list<S...>) {
            return ((!decays<S> || nothrow_decay_copy<S>) && ...);
        }(child_list());
        using decayed = decltype([]<class... S>(type_list<S...>) {
            return concat_t<completion_signatures<>,
                            completion_signatures<decayed_t<S>>...>();
        }(child_list()));
        using hop_env = std::conditional_t<Affine, empty_env, Env>; // affine's hop is unstoppable
        return concat_t<decayed, hop_extra_sigs<Sch, hop_env>, eptr_unless<nothrow_copies>>();
    }

    template <class R>
    continues_on_op<Child, Sch, R, Affine> connect(R rcvr) && {
        return {std::move(child), sch, std::move(rcvr)};
    }
};
template <class Child, class Sch>
continues_on_sender<std::decay_t<Child>, std::decay_t<Sch>> continues_on(Child&& c,
                                                                         Sch&&   sch) {
    return {std::forward<Child>(c), std::forward<Sch>(sch)};
}
// ---- inline_scheduler and task_scheduler ---------------------------------
// [exec.inline.scheduler]: schedule() completes at once, where it starts. No
// resource, so no context().
struct inline_scheduler {
    constexpr auto schedule() const noexcept { return just(); }
    friend constexpr bool operator==(inline_scheduler, inline_scheduler) noexcept = default;
};

// An erased scheduler (task's default start scheduler, as [exec.task.scheduler]
// is C++26's): any scheduler that schedules onto a queue with push(work_item*),
// as a function and the queue, plus its context token, captured when it's
// made. Made from inline_scheduler, or default-constructed, it schedules
// inline and has no token. Scheduling makes one indirect call; the token
// costs nothing to read.
class task_scheduler {
  public:
    using push_fn = void (*)(void* queue, work_item*) noexcept;

    constexpr task_scheduler() noexcept = default;
    constexpr task_scheduler(inline_scheduler) noexcept {}
    template <class Sch>
        requires(!std::same_as<std::remove_cvref_t<Sch>, task_scheduler>) &&
                    requires(const Sch& s) {
                        s.schedule().queue;
                        s.context();
                    }
    task_scheduler(const Sch& s) noexcept
        : push_(&push_to<std::remove_pointer_t<decltype(s.schedule().queue)>>),
          queue_(s.schedule().queue),
          token_(s.context()) {}

    struct sender;
    sender      schedule() const noexcept;
    const void* context() const noexcept { return token_; }
    friend bool operator==(const task_scheduler& a, const task_scheduler& b) noexcept {
        return a.push_ == b.push_ && a.queue_ == b.queue_;
    }

  private:
    template <class Queue>
    static void push_to(void* q, work_item* t) noexcept {
        static_cast<Queue*>(q)->push(t);
    }

    push_fn     push_  = nullptr;
    void*       queue_ = nullptr;
    const void* token_ = nullptr;
};

struct task_scheduler::sender {
    push_fn push;
    void*   queue;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return basic_schedule_sender<task_queue>::get_completion_signatures<Env>();
    }

    template <class R>
    struct op : work_item {
        [[no_unique_address]] receiver_member_t<R, op> rcvr;
        push_fn push;
        void*   queue;

        op(R r, push_fn p, void* q) noexcept : rcvr(std::move(r)), push(p), queue(q) {}
        op(op&&) = delete;

        static erased_result execute(TH_ERASED_PARAMS(p)) noexcept {
            auto& self = *static_cast<op*>(p);
#if TH_MODE == TH_SLOT
            return self.complete(driver_ref<>(th_deferrer_));
#else
            TH_FINISH(self.complete());
#endif
        }
        TH_INLINE auto complete(TH_DRIVER) noexcept {
            if constexpr (unstoppable<stop_token_of_t<R>>) {
                return th::set_value(rcvr TH_AND_PASS);
            } else {
                return either(
                    get_stop_token(th::get_env(rcvr)).stop_requested(),
                    [&] TH_BRANCH { return th::set_stopped(rcvr TH_AND_PASS); },
                    [&] TH_BRANCH { return th::set_value(rcvr TH_AND_PASS); });
            }
        }

        // Inline (no queue): complete now. Otherwise queue, through the
        // erased push.
        TH_INLINE auto start(TH_DRIVER) & noexcept {
            return either(
                push == nullptr,
                [this TH_AND_CAPTURE] TH_BRANCH { return complete(TH_PASS); },
                [this] {
                    this->work = erased_handle(&execute, static_cast<void*>(this));
                    push(queue, this);
                    return no_operation{};
                });
        }
    };

    template <class R>
    op<R> connect(R rcvr) && noexcept {
        return op<R>(std::move(rcvr), push, queue);
    }
};
inline task_scheduler::sender task_scheduler::schedule() const noexcept { return {push_, queue_}; }

// ---- affine ---------------------------------------------------------------
// [exec.affine]: completes as the child does, on the resource associated
// with its receiver's start scheduler, on which it must have been started.
// A child with an affine() member (one that completes where it started) is
// replaced by what that returns, with no hop (para 5). Otherwise the child
// is connected through continues_on, to the receiver's
// get_start_scheduler, with an unstoppable hop and DEFER's token check
// (para 7 allows completing early on the same resource).
template <class Child>
struct affine_sender {
    Child child;

    template <class Env>
    static consteval auto get_completion_signatures() {
        using Sch = decltype(get_start_scheduler(std::declval<const Env&>()));
        return continues_on_sender<Child, Sch, true>::template get_completion_signatures<Env>();
    }

    template <class R>
    auto connect(R rcvr) && {
        auto sch = get_start_scheduler(th::get_env(rcvr));
        return continues_on_op<Child, decltype(sch), R, true>(std::move(child), sch,
                                                               std::move(rcvr));
    }
};
template <class Child>
auto affine(Child&& c) {
    if constexpr (requires { std::move(c).affine(); }) {
        return std::forward<Child>(c).affine();
    } else {
        return affine_sender<std::decay_t<Child>>{std::forward<Child>(c)};
    }
}

// ---- starts_on ------------------------------------------------------------
// Schedules on sch, then starts the child there; the child's environment
// says its scheduler is sch.
// (SCHED-ENV: get_start_scheduler, and here get_scheduler too.)
template <class Sch, class Env>
using scheduler_env =
    env<prop<get_start_scheduler_t, Sch>, env<prop<get_scheduler_t, Sch>, Env>>;

template <class Sch, class Child, class R>
struct starts_on_op {
    using env_t      = scheduler_env<Sch, env_of_t<R>>;
    using hop_sender = decltype(th::schedule(std::declval<Sch>()));

    struct child_rcvr : operation_handle<child_rcvr, starts_on_op> {
        using base_t = operation_handle<child_rcvr, starts_on_op>;
        using base_t::base_t;

      private:
        friend base_t;

        // Inlinable: the child is at a fixed place in starts_on_op.
        template <class C>
        TH_RUNTIME_INLINE static starts_on_op* parent_of(C* c) noexcept {
            return container_of<starts_on_op>(c,
                                              [](starts_on_op* p) { return &p->child; });
        }

        template <class Sig>
        static void* destination_for(starts_on_op& self) noexcept {
            return destination_of<R, Sig>(self.rcvr);
        }
        TH_INLINE static env_t env_for(starts_on_op& self) noexcept {
            return {{self.sch}, {{self.sch}, th::get_env(self.rcvr)}};
        }

        template <class Sig>
        TH_INLINE static auto resume(starts_on_op& self TH_AND_DRIVER) noexcept {
            return later<Sig>(self.rcvr TH_AND_PASS);
        }
    };

    struct hop_rcvr : operation_handle<hop_rcvr, starts_on_op> {
        using base_t = operation_handle<hop_rcvr, starts_on_op>;
        using base_t::base_t;

      private:
        friend base_t;

        // Inlinable: the child is at a fixed place in starts_on_op.
        template <class C>
        TH_RUNTIME_INLINE static starts_on_op* parent_of(C* c) noexcept {
            return container_of<starts_on_op>(c, [](starts_on_op* p) { return &p->hop; });
        }

        template <class Sig>
        static void* destination_for(starts_on_op&) noexcept {
            static_assert(!has_payload<Sig>,
                          "a scheduler's completion carries nothing here");
            return nullptr;
        }
        TH_INLINE static env_of_t<R> env_for(starts_on_op& self) noexcept {
            return th::get_env(self.rcvr);
        }

        template <class Sig>
        TH_INLINE static auto resume(starts_on_op& self TH_AND_DRIVER) noexcept {
            if constexpr (std::same_as<Sig, set_value_t()>) {
                return start_later(self.child TH_AND_PASS);
            } else {
                return later<Sig>(self.rcvr TH_AND_PASS);
            }
        }
    };

    [[no_unique_address]] receiver_member_t<R, starts_on_op> rcvr;
    Sch                                    sch;
    connect_result_t<Child, child_rcvr>    child;
    connect_result_t<hop_sender, hop_rcvr> hop;

    starts_on_op(Sch s, Child&& c, R r)
        : rcvr(std::move(r)),
          sch(s),
          child(th::connect(std::move(c), child_rcvr(this))),
          hop(th::connect(th::schedule(s), hop_rcvr(this))) {}
    starts_on_op(starts_on_op&&) = delete;

    TH_INLINE auto start(TH_DRIVER) & noexcept { return th::start(hop TH_AND_PASS); }
};

template <class Sch, class Child>
struct starts_on_sender {
    Sch   sch;
    Child child;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return concat_t<completions_of_t<Child, scheduler_env<Sch, Env>>,
                        hop_extra_sigs<Sch, Env>>();
    }

    template <class R>
    starts_on_op<Sch, Child, R> connect(R rcvr) && {
        return {sch, std::move(child), std::move(rcvr)};
    }
};
template <class Sch, class Child>
starts_on_sender<std::decay_t<Sch>, std::decay_t<Child>> starts_on(Sch&& sch, Child&& c) {
    return {std::forward<Sch>(sch), std::forward<Child>(c)};
}

// ---- on -------------------------------------------------------------------
// Starts the child on sch, then comes back to the scheduler of the
// receiver's environment: starts_on, then continues_on. Its completions
// depend on that scheduler's type, so on an environment without one it has
// none to offer, and connecting fails.
template <class Env>
using scheduler_of_t = decltype(get_scheduler(std::declval<const Env&>()));

template <class Sch, class Child>
struct on_sender {
    Sch   sch;
    Child child;

    template <class Env>
    static consteval auto get_completion_signatures() {
        return completions_of_t<
            continues_on_sender<starts_on_sender<Sch, Child>, scheduler_of_t<Env>>,
            Env>();
    }

    template <class R>
    auto connect(R rcvr) && {
        auto back = get_scheduler(th::get_env(rcvr));
        return th::connect(continues_on(starts_on(sch, std::move(child)), back),
                           std::move(rcvr));
    }
};
template <class Sch, class Child>
on_sender<std::decay_t<Sch>, std::decay_t<Child>> on(Sch&& sch, Child&& c) {
    return {std::forward<Sch>(sch), std::forward<Child>(c)};
}

// ---- sync_wait() ----------------------------------------------------------
// Connects to a receiver whose environment's scheduler is a run_loop on the
// calling thread, starts, and drains that loop until the operation
// completes. Returns the values as a tuple, or nothing if stopped; rethrows
// an exception_ptr and throws any other error.
using sync_wait_env =
    env<prop<get_scheduler_t, queue_scheduler>, prop<get_start_scheduler_t, queue_scheduler>>;

template <class Sigs>
struct sync_wait_state {
    using list = as_list_t<Sigs>;
    storage_for_t<list> storage;
    int                 which = -1;
    run_loop            loop;

    sync_wait_state()                  = default;
    sync_wait_state(sync_wait_state&&) = delete;
    ~sync_wait_state() {
        for_each_index<size_of<list>>([&]<std::size_t I>() {
            if (which == int(I)) {
                using Sig = nth_t<I, list>;
                destroy_payload<Sig>(storage.template address<Sig>());
            }
        });
    }
};

template <class Sigs>
struct sync_wait_rcvr : operation_handle<sync_wait_rcvr<Sigs>, sync_wait_state<Sigs>> {
    using state_t = sync_wait_state<Sigs>;
    using base_t  = operation_handle<sync_wait_rcvr, state_t>;
    using base_t::base_t;

  private:
    friend base_t;

    TH_INLINE static sync_wait_env env_for(sync_wait_state<Sigs>& self) noexcept {
        return {{self.loop.get_scheduler()}, {self.loop.get_scheduler()}};
    }
    template <class Sig>
    static void* destination_for(sync_wait_state<Sigs>& self) noexcept {
        return self.storage.template destination<Sig>();
    }

    // Record which completion arrived, then let the loop's run() return.
    template <class Sig>
    TH_INLINE static no_operation resume(state_t& self TH_AND_DRIVER) noexcept {
        self.which = int(index_in<Sig, typename state_t::list>);
        self.loop.finish();
        return {};
    }
};

template <class Sig>
struct decayed_tuple;
template <class Tag, class... As>
struct decayed_tuple<Tag(As...)> {
    using type = std::tuple<std::decay_t<As>...>;
};

template <class S>
auto sync_wait(S&& s) {
    using Sigs   = completions_of_t<S, sync_wait_env>;
    using list   = as_list_t<Sigs>;
    using values = select_t<set_value_t, Sigs>;
    static_assert(size_of<values> == 1, "sync_wait needs exactly one value completion");
    using value_sig = nth_t<0, values>;
    using result    = std::optional<typename decayed_tuple<value_sig>::type>;

    sync_wait_state<Sigs> st;
    auto                  op = th::connect(std::forward<S>(s), sync_wait_rcvr<Sigs>(&st));
    th::run_start(op);
    st.loop.run();

    if (st.which == int(index_in<value_sig, list>)) {
        return apply_payload<value_sig>(st.storage.template address<value_sig>(), [](auto&&... as) {
            return result(std::in_place, static_cast<decltype(as)&&>(as)...);
        });
    }
    for_each_index<size_of<list>>([&]<std::size_t I>() {
        using Sig = nth_t<I, list>;
        if constexpr (std::same_as<tag_of_t<Sig>, set_error_t>) {
            if (st.which == int(I)) {
                apply_payload<Sig>(st.storage.template address<Sig>(), [](auto&& e) {
                    if constexpr (std::same_as<std::decay_t<decltype(e)>,
                                               std::exception_ptr>) {
                        std::rethrow_exception(e);
                    } else {
                        TH_THROW(std::decay_t<decltype(e)>(static_cast<decltype(e)&&>(e)));
                    }
                });
            }
        }
    });
    return result(); // stopped
}

} // namespace th
