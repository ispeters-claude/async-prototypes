// Coroutines and the deferral protocol (DEFER only).
//
// th::task<T, Environment>: a lazily started coroutine that is a sender, and
// that can co_await senders.
//
// Affinity ([task.promise], [exec.affine]): the task's start scheduler,
// SCHED, is start_scheduler_type(get_start_scheduler(get_env(rcvr))), or
// start_scheduler_type() if the receiver has none. Environment's
// start_scheduler_type, else task_scheduler (erased). The promise's
// environment answers get_start_scheduler with it, and await_transform
// wraps every awaited sender in affine, unless start_scheduler_type is
// inline_scheduler (affinity to it means nothing). A task's own completion
// is on SCHED's resource unless it's inline_scheduler, so a task offers
// affine() then, and awaiting a task wraps nothing. SCHED is set at connect
// rather than at start, as [task.state] has it: the receiver's environment
// is the same at both, and S1 starts a child without calling its start.
//
// operation_handle<coroutine_handle<P>> resumes a coroutine: its behaviour
// depends on what P supports. A promise that opts in (it has a `current`
// resumption record slot, as a task's does) makes it a deferring step: it
// puts a resumption record {deferrer, next} in the driver's own frame,
// points the promise at it, resumes the coroutine, and returns record.next,
// touching only the record afterwards. Any other promise (or void) is just
// resumed, by a call: that's how an executor's coroutine_handle<> joins the
// protocol. It converts explicitly to coroutine_handle<P>; resuming through
// that skips the record, so the coroutine sees a foreign resumption.
//
// When a task's coroutine awaits a sender, await_suspend starts the sender
// with the record's deferrer, following its chain as far as types allow: an
// inline completion lets the coroutine carry on without suspending
// (await_suspend returns false), and leftover work goes to the driver, which
// resumes the coroutine afterwards. When the coroutine finishes,
// final_suspend sets next to its receiver's completion.
//
// A resumption with no record (current is null), or a promise that doesn't
// opt in, is foreign: someone else resumed the coroutine, such as the first
// resume of a task started outside the protocol. Then await_suspend starts
// the sender on a local trampoline, which runs everything the start leads
// to; an inline completion again lets the coroutine carry on, so a loop of
// inline-completing awaits is flat whatever the promise. In both cases an
// atomic state (starting, suspended, done) settles a completion that
// arrives, on any thread, while await_suspend is still starting the sender:
// the completion resumes the coroutine only once await_suspend has chosen
// to suspend, after which it touches nothing.
//
// Completing: connect gives the promise its operation's address and a static
// table of the receiver's completion functions and destinations (two words).
// return_value or unhandled_exception constructs the payload at the
// receiver's destination and chooses the completion; final_suspend's
// await_suspend copies the chosen handle and calls nothing.
//
// Symmetric transfer (CORO_S1, CORO_S2):
//   S1: a task awaiting a task starts the child by moving its record to the
//       child and transferring to the child's coroutine, not by returning the
//       child's start to the driver.
//   S2: a task completing to an awaiting task transfers back to the parent's
//       coroutine, moving its record, where the parent's receiver is a task's
//       awaiter; any other receiver gets the record's next.
//
// sym_task<T> is the C++26-style baseline: the same coroutine machinery with
// symmetric transfer both ways and no protocol at all.
#pragma once
#include "algos.hpp"
#include "sched.hpp"

#include <atomic>
#include <coroutine>
#include <exception>
#include <type_traits>
#include <utility>

#if TH_MODE != TH_DEFER
    #error "coro.hpp is the deferral protocol's coroutine support: DEFER only"
#endif

#ifndef CORO_S1
    #define CORO_S1 0
#endif
#ifndef CORO_S2
    #define CORO_S2 0
#endif

namespace th {

struct resumption {
    deferrer*     d;
    erased_handle next;
};

// [task.class]/2: the start scheduler's type.
template <class E>
struct start_scheduler_of {
    using type = task_scheduler;
};
template <class E>
    requires requires { typename E::start_scheduler_type; }
struct start_scheduler_of<E> {
    using type = typename E::start_scheduler_type;
};

struct default_task_environment {};

template <class T, class Environment = default_task_environment>
class task;

// A promise that opts in to resumption records.
template <class P>
concept opts_in = requires(P& p) {
    { p.current } -> std::same_as<resumption*&>;
};

// Resume a coroutine (see above). One pointer: the frame's address.
template <class P>
class operation_handle<std::coroutine_handle<P>> {
  public:
    TH_INLINE explicit operation_handle(std::coroutine_handle<P> h) noexcept : h_(h) {}

    // A promise that opts in: resume with the driver's record.
    TH_INLINE erased_handle operator()(deferrer& d) const noexcept
        requires opts_in<P>
    {
        resumption rec{&d, {}};
        h_.promise().current = &rec;
        h_.resume();
        return rec.next; // the frame may be gone: only the record is touched
    }
    // Any other: just resume.
    TH_INLINE no_operation operator()() const noexcept
        requires(!opts_in<P>)
    {
        h_.resume();
        return {};
    }

    constexpr operator erased_handle() const noexcept { return {&thunk, h_.address()}; }

    // Explicit: resuming through it skips the record, and the coroutine sees
    // a foreign resumption (correct, but every await then goes through a
    // frame and a trampoline).
    explicit operator std::coroutine_handle<P>() const noexcept { return h_; }

  private:
    static erased_handle thunk(TH_ERASED_PARAMS(data)) noexcept {
        erased_handle e = TH_SETTLE(operation_handle(std::coroutine_handle<P>::from_address(data)));
        TH_CONTINUE(e);
    }

    std::coroutine_handle<P> h_;
};
template <class P>
    requires opts_in<P>
inline constexpr bool is_deferring<operation_handle<std::coroutine_handle<P>>> = true;
template <class P>
    requires opts_in<P>
struct successors<operation_handle<std::coroutine_handle<P>>> {
    using type = hlist<erased_handle>;
};

namespace coro_detail {

template <class T>
using value_sig_of = std::conditional_t<std::is_void_v<T>, set_value_t(), set_value_t(T)>;

// What a task's promise knows of its receiver: an operation's address and a
// table of what can be done with it.
struct completer_table {
    erased_handle::fn_t complete[3]; // value, error, stopped
    void* (*destination[2])(void* op) noexcept; // value, error
    // S2: where the receiver is a task's awaiter, the awaiting coroutine to
    // transfer to, with the record moved; otherwise null.
    std::coroutine_handle<> (*transfer)(void* op, resumption* rec) noexcept;
};
enum completion_index : int { value = 0, error = 1, stopped = 2 };

// S2: where the receiver is an awaiting task, what completing to it with a
// value takes, set when the awaiter starts the child: where the value goes
// and the coroutine to transfer to. With it, return_value and final_suspend
// make no call through the table.
struct task_link {
    void*                   value_dest;     // the awaiter's staging
    int*                    which;          // set to 0: a value arrived
    resumption**            parent_current; // where the record goes
    std::coroutine_handle<> parent;
};

template <class P, class Sch>
struct promise_base {
    using start_scheduler_type = Sch;

    // The promise's environment ([task.promise]/12): the start scheduler.
    struct env_t {
        const promise_base* p;
        TH_INLINE Sch query(get_start_scheduler_t) const noexcept { return p->sched; }
    };
    TH_INLINE env_t get_env() const noexcept { return {this}; }

    Sch                    sched{}; // SCHED(*this)
    resumption*            current = nullptr;
    void*                  op      = nullptr;
    const completer_table* table   = nullptr;
    int                    chosen  = completion_index::stopped;
#if CORO_S2
    const task_link* link = nullptr; // S2: an awaiting task, or null
#endif

    std::suspend_always initial_suspend() noexcept { return {}; }

    void unhandled_exception() noexcept {
        ::new (table->destination[completion_index::error](op))
            std::exception_ptr(std::current_exception());
        chosen = completion_index::error;
    }

    struct final_awaiter {
        bool await_ready() noexcept { return false; }
#if CORO_S2
        TH_RUNTIME_INLINE std::coroutine_handle<> await_suspend(
            std::coroutine_handle<P> h) noexcept {
            promise_base& p   = h.promise();
            resumption*   rec = std::exchange(p.current, nullptr);
            if (rec != nullptr && p.chosen == completion_index::value) {
                if (const task_link* l = p.link) { // an awaiting task: no table
                    *l->which          = 0;
                    *l->parent_current = rec;
                    return l->parent; // the parent, record and all
                }
                if (p.table->transfer != nullptr) {
                    return p.table->transfer(p.op, rec);
                }
            }
            erased_handle next{p.table->complete[p.chosen], p.op};
            if (rec != nullptr) {
                rec->next = next;
            } else {
                trampoline t; // foreign: run the completion here
                t.run(next);
            }
            return std::noop_coroutine();
        }
#else
        void await_suspend(std::coroutine_handle<P> h) noexcept {
            promise_base& p   = h.promise();
            erased_handle next{p.table->complete[p.chosen], p.op};
            resumption*   rec = std::exchange(p.current, nullptr);
            if (rec != nullptr) {
                rec->next = next;
            } else {
                trampoline t; // foreign: run the completion here, touch nothing after
                t.run(next);
            }
        }
#endif
        void await_resume() noexcept {}
    };
    final_awaiter final_suspend() noexcept { return {}; }

    template <class S>
    auto await_transform(S&& s) noexcept;
};

template <class P>
using resume_handle = operation_handle<std::coroutine_handle<P>>;
template <class P>
TH_INLINE resume_handle<P> resume_of(P* p) noexcept {
    return resume_handle<P>(std::coroutine_handle<P>::from_promise(*p));
}

// Take a staged exception_ptr out of its storage, destroying it there, and
// throw it.
[[noreturn]] inline void rethrow_staged(void* p) {
    auto*              ep = static_cast<std::exception_ptr*>(p);
    std::exception_ptr e  = std::move(*ep);
    std::destroy_at(ep);
    std::rethrow_exception(std::move(e));
}

// co_await sndr, inside a coroutine whose promise is P: a task's, or any
// other (then every resumption is foreign, and an unhandled stop or an
// error that isn't an exception_ptr ends the program).
// What an awaited sender sees of the coroutine: its promise's environment,
// if it has one.
template <class P>
TH_INLINE auto promise_env(P& p) noexcept {
    if constexpr (requires { p.get_env(); }) {
        return p.get_env();
    } else {
        return empty_env{};
    }
}
template <class P>
using promise_env_t = decltype(promise_env(std::declval<P&>()));

template <class P, class S>
struct sender_awaiter {
    using sigs       = completions_of_t<S, promise_env_t<P>>;
    using value_list = select_t<set_value_t, sigs>;
    static_assert(size_of<value_list> <= 1, "co_await takes one value completion at most");
    // With none, await_resume never returns normally.
    using value_sig = typename std::conditional_t<size_of<value_list> == 1,
                                                  nth<0, value_list>,
                                                  std::type_identity<set_value_t()>>::type;
    using list      = as_list_t<sigs>;
    // A sender that completes inline by its type is started in await_ready,
    // with no atomics and no suspension unless it stops (as stdexec's awaiter
    // does for a sender whose completion behaviour is inline).
    static constexpr bool inline_sender = completes_inline_v<S>;
    static constexpr bool records       = opts_in<P>;

    struct rcvr_t : operation_handle<rcvr_t, sender_awaiter> {
        using base_t = operation_handle<rcvr_t, sender_awaiter>;
        using base_t::base_t;

      private:
        friend base_t;
        template <class Sig>
        constexpr static void* destination_for(sender_awaiter& self) noexcept {
            return self.result.template destination<Sig>();
        }
        TH_INLINE static promise_env_t<P> env_for(sender_awaiter& self) noexcept {
            return promise_env(*self.owner);
        }
        template <class Sig>
        TH_INLINE static auto resume(sender_awaiter& self) noexcept {
            self.which = int(index_in<Sig, list>);
            if constexpr (inline_sender) {
                return no_operation{}; // await_ready is still starting us
            } else if constexpr (same_as<Sig, set_stopped_t()>) {
                // Unhandled: the task completes with set_stopped; its frame
                // stays suspended until its operation is destroyed. (If the
                // sender stops inline, await_suspend completes it.)
                bool inline_ = self.state.exchange(done, std::memory_order_acq_rel) == starting;
                return either(
                    inline_,
                    [] { return no_operation{}; },
                    [&self] { return self.complete_stopped(); });
            } else {
                // Inline, while await_suspend is still starting us: it sees
                // done and doesn't suspend. Otherwise resume the coroutine.
                bool inline_ = self.state.exchange(done, std::memory_order_acq_rel) == starting;
                return either(
                    inline_,
                    [] { return no_operation{}; },
                    [&self] { return resume_of(self.owner); });
            }
        }
    };
    using op_t = connect_result_t<S, rcvr_t>;

    enum : int { starting, suspended, done };

    P*                   owner;
    S                    sndr;
    storage_for_t<list>  result;
    int                  which = -1;
    std::atomic<int>     state{starting};
    deferral             late; // resumes us after work an inline completion left
    slot<op_t>           op;

    sender_awaiter(P* p, S s) noexcept(std::is_nothrow_move_constructible_v<S>)
        : owner(p), sndr(std::move(s)) {}
    sender_awaiter(sender_awaiter&&) = delete;
    TH_CHECKS_NODES(sender_awaiter)

    bool await_ready() noexcept {
        if constexpr (inline_sender) {
            // Typed all the way to our receiver, which returns nothing: no
            // deferrer, no driver, and the record stays where it is.
            op.emplace_from([&] { return th::connect(std::move(sndr), rcvr_t{this}); });
            [[maybe_unused]] erased_handle e = settle(operation_handle<op_t>(&*op));
            assert(!e && "a sender that completes inline left work over");
            return !stopped_inline();
        } else {
            return false;
        }
    }

    // Start the sender here, following its chain as far as types allow. If
    // it completes before that's done, don't suspend at all: no driver
    // round trip, no resumption. Otherwise suspend, and whatever the chain
    // left goes to the driver.
    bool await_suspend(std::coroutine_handle<P>) noexcept {
        if constexpr (inline_sender) { // it stopped, in await_ready
            resumption* rec = take_record();
            if (rec != nullptr) {
                rec->next = after_inline();
            } else {
                trampoline t; // foreign: complete the task here, touch nothing after
                t.run(after_inline());
            }
            return true;
        } else {
            op.emplace_from([&] { return th::connect(std::move(sndr), rcvr_t{this}); });
            resumption* rec = current();
            if (rec == nullptr) {
                trampoline t; // foreign: start it here
                t.run(operation_handle<op_t>(&*op));
                return suspend_unless_done(nullptr); // t ran everything it left
            }
            erased_handle e = settle(operation_handle<op_t>(&*op), *rec->d);
            if (!e) {
                return suspend_unless_done(rec);
            }
            // Work left over: it runs first. If we completed already, we
            // resume after it, from the front of the list; otherwise as it
            // completes us.
            take_record();
            rec->next    = e;
            int expected = starting;
            if (!state.compare_exchange_strong(expected, suspended, std::memory_order_acq_rel)) {
                late.then = after_inline();
                rec->d->push_front(late);
            }
            return true; // nothing here after: the coroutine may already have resumed
        }
    }

  private:
    TH_INLINE resumption* current() const noexcept {
        if constexpr (records) {
            return owner->current;
        } else {
            return nullptr;
        }
    }
    TH_INLINE resumption* take_record() noexcept {
        if constexpr (records) {
            return std::exchange(owner->current, nullptr);
        } else {
            return nullptr;
        }
    }

    // The chain has run out: suspend unless the sender completed meanwhile.
    TH_INLINE bool suspend_unless_done(resumption* rec) noexcept {
        if (rec != nullptr) {
            take_record();
        }
        int expected = starting;
        if (state.compare_exchange_strong(expected, suspended, std::memory_order_acq_rel)) {
            return true; // completes later, and resumes us then
        }
        if (stopped_inline()) { // the task completes stopped
            if (rec != nullptr) {
                rec->next = after_inline();
            } else {
                trampoline t;
                t.run(after_inline());
            }
            return true;
        }
        if constexpr (records) {
            owner->current = rec; // completed inline: carry on, with the same record
        }
        return false;
    }

    TH_INLINE erased_handle complete_stopped() noexcept {
        if constexpr (records) {
            P& p = *owner;
            return erased_handle{p.table->complete[completion_index::stopped], p.op};
        } else {
            std::terminate(); // a coroutine that can't complete stopped
        }
    }

    bool stopped_inline() const noexcept {
        if constexpr (index_in<set_stopped_t(), list> < size_of<list>) {
            return which == int(index_in<set_stopped_t(), list>);
        } else {
            return false;
        }
    }
    // What an inline completion leads to, once its leftovers have run.
    erased_handle after_inline() noexcept {
        if (stopped_inline()) {
            return complete_stopped();
        }
        return resume_of(owner);
    }

  public:
    decltype(auto) await_resume() {
        if (which != int(index_in<value_sig, list>)) {
            using E = set_error_t(std::exception_ptr);
            if constexpr (index_in<E, list> < size_of<list>) {
                if (which == int(index_in<E, list>)) {
                    rethrow_staged(result.template address<E>());
                }
            }
            std::terminate(); // an error that isn't an exception_ptr
        }
        if constexpr (has_payload<value_sig>) {
            auto& v = *static_cast<payload_t<value_sig>*>(result.template address<value_sig>());
            if constexpr (sig_traits<value_sig>::size == 1) {
                auto r = std::move(v);
                destroy_payload<value_sig>(result.template address<value_sig>());
                return r;
            } else {
                static_assert(sig_traits<value_sig>::size == 1, "one value at most");
            }
        }
    }
};

#if CORO_S1
// co_await child_task, inside a task whose promise is P: as a sender, but the
// child is started by transferring to it with the record.
template <class P, class Task>
struct task_awaiter;
#endif

template <class P, class Sch>
template <class S>
auto promise_base<P, Sch>::await_transform(S&& s) noexcept {
#if CORO_S1
    if constexpr (requires { typename std::remove_cvref_t<S>::is_th_task; }) {
        return task_awaiter<P, std::remove_cvref_t<S>>{static_cast<P*>(this), std::forward<S>(s)};
    } else
#endif
        if constexpr (std::same_as<Sch, inline_scheduler>) {
        return sender_awaiter<P, std::decay_t<S>>{static_cast<P*>(this), std::forward<S>(s)};
    } else {
        using A = decltype(affine(std::forward<S>(s)));
        return sender_awaiter<P, A>{static_cast<P*>(this), affine(std::forward<S>(s))};
    }
}

template <class T, class E>
struct promise : promise_base<promise<T, E>, typename start_scheduler_of<E>::type> {
    task<T, E> get_return_object() noexcept;
    template <class V>
    void return_value(V&& v) noexcept(std::is_nothrow_constructible_v<T, V>) {
#if CORO_S2
        void* dest = this->link != nullptr
                         ? this->link->value_dest
                         : this->table->destination[completion_index::value](this->op);
#else
        void* dest = this->table->destination[completion_index::value](this->op);
#endif
        ::new (dest) T(std::forward<V>(v));
        this->chosen = completion_index::value;
    }
};
template <class E>
struct promise<void, E> : promise_base<promise<void, E>, typename start_scheduler_of<E>::type> {
    task<void, E> get_return_object() noexcept;
    void       return_void() noexcept { this->chosen = completion_index::value; }
};

} // namespace coro_detail

template <class T, class Environment>
class task {
  public:
    using promise_type         = coro_detail::promise<T, Environment>;
    using value_type           = T;
    using is_th_task           = void;
    using start_scheduler_type = typename start_scheduler_of<Environment>::type;

    // Completes on SCHED's resource, which is its receiver's start
    // scheduler's, unless that's inline_scheduler.
    task affine() && noexcept
        requires(!std::same_as<start_scheduler_type, inline_scheduler>)
    {
        return std::move(*this);
    }

    explicit task(std::coroutine_handle<promise_type> h) noexcept : h_(h) {}
    task(task&& o) noexcept : h_(std::exchange(o.h_, {})) {}
    ~task() {
        if (h_) {
            h_.destroy();
        }
    }

    template <class Env>
    static consteval auto get_completion_signatures() {
        return completion_signatures<coro_detail::value_sig_of<T>,
                                     set_error_t(std::exception_ptr),
                                     set_stopped_t()>();
    }

    template <class R>
    struct op {
        using value_sig = coro_detail::value_sig_of<T>;

        R                                  rcvr;
        std::coroutine_handle<promise_type> h;

        op(R r, std::coroutine_handle<promise_type> c) noexcept : rcvr(std::move(r)), h(c) {
            h.promise().op    = this;
            h.promise().table = &table;
            if constexpr (requires { start_scheduler_type(get_start_scheduler(th::get_env(rcvr))); }) {
                h.promise().sched = start_scheduler_type(get_start_scheduler(th::get_env(rcvr)));
            }
        }
        op(op&&) = delete;
        ~op() { h.destroy(); }

        // Starting is resuming, by a driver, with a record.
        TH_INLINE coro_detail::resume_handle<promise_type> start() & noexcept {
            return coro_detail::resume_handle<promise_type>(h);
        }

        template <class Sig>
        static erased_handle complete_thunk(TH_ERASED_PARAMS(p)) noexcept {
            erased_handle e = TH_SETTLE(static_cast<op*>(p)->rcvr.template complete<Sig>());
            TH_CONTINUE(e);
        }
        static void* value_dest(void* p) noexcept {
            if constexpr (std::is_void_v<T>) {
                return nullptr;
            } else {
                return destination_of<R, value_sig>(static_cast<op*>(p)->rcvr);
            }
        }
        static void* error_dest(void* p) noexcept {
            return destination_of<R, set_error_t(std::exception_ptr)>(static_cast<op*>(p)->rcvr);
        }
        static std::coroutine_handle<> transfer(void* p, resumption* rec) noexcept {
            return static_cast<op*>(p)->rcvr.transfer_to(rec);
        }
        static constexpr coro_detail::completer_table table{
            {&complete_thunk<value_sig>,
             &complete_thunk<set_error_t(std::exception_ptr)>,
             &complete_thunk<set_stopped_t()>},
            {&value_dest, &error_dest},
            [] {
                if constexpr (requires(R& r, resumption* rec) { r.transfer_to(rec); }) {
                    return &transfer;
                } else {
                    return static_cast<std::coroutine_handle<> (*)(void*, resumption*) noexcept>(
                        nullptr);
                }
            }()};
    };

    template <class R>
    op<R> connect(R r) && noexcept {
        return op<R>(std::move(r), std::exchange(h_, {}));
    }

  private:
    std::coroutine_handle<promise_type> h_;
};

namespace coro_detail {
template <class T, class E>
task<T, E> promise<T, E>::get_return_object() noexcept {
    return task<T, E>(std::coroutine_handle<promise<T, E>>::from_promise(*this));
}
template <class E>
task<void, E> promise<void, E>::get_return_object() noexcept {
    return task<void, E>(std::coroutine_handle<promise<void, E>>::from_promise(*this));
}

#if CORO_S1
template <class P, class Task>
struct task_awaiter {
    using U         = typename Task::value_type;
    using Q         = typename Task::promise_type;
    using value_sig = value_sig_of<U>;

    struct rcvr_t : operation_handle<rcvr_t, task_awaiter> {
        using base_t = operation_handle<rcvr_t, task_awaiter>;
        using base_t::base_t;

      private:
        friend base_t;
#if CORO_S2
        // S2: the child completes to us with a value by transferring to our
        // coroutine, record and all (operation_handle's transfer_to).
        static std::coroutine_handle<> transfer_for(task_awaiter& self,
                                                    resumption*   rec) noexcept {
            self.which            = 0;
            self.owner->current = rec;
            return std::coroutine_handle<P>::from_promise(*self.owner);
        }
#endif
        template <class Sig>
        constexpr static void* destination_for(task_awaiter& self) noexcept {
            return self.result.template destination<Sig>();
        }
        TH_INLINE static promise_env_t<P> env_for(task_awaiter& self) noexcept {
            return promise_env(*self.owner);
        }
        template <class Sig>
        TH_INLINE static auto resume(task_awaiter& self) noexcept {
            self.which = int(index_in<Sig, list>);
            if constexpr (same_as<Sig, set_stopped_t()>) {
                P& p = *self.owner;
                return erased_handle{p.table->complete[completion_index::stopped], p.op};
            } else {
                return erased_handle(resume_of(self.owner));
            }
        }
    };
    using list = as_list_t<decltype(Task::template get_completion_signatures<empty_env>())>;
    using op_t = typename Task::template op<rcvr_t>;

    P*                  owner;
    Task                child;
    storage_for_t<list> result;
    int                 which = -1;
    slot<op_t>          op;
#if CORO_S2
    task_link link;
#endif

    bool await_ready() noexcept { return false; }
    std::coroutine_handle<> await_suspend(std::coroutine_handle<P>) noexcept {
        op.emplace_from([&] { return std::move(child).connect(rcvr_t{this}); });
        resumption* rec = std::exchange(owner->current, nullptr);
        Q&          q   = (*op).h.promise();
#if CORO_S2
        void* dest = nullptr;
        if constexpr (!std::is_void_v<U>) {
            dest = result.template destination<value_sig>();
        }
        link   = {dest, &which, &owner->current, std::coroutine_handle<P>::from_promise(*owner)};
        q.link = &link;
#endif
        if (rec != nullptr) {
            q.current = rec; // the record moves to the child
            return (*op).h;
        }
        trampoline t; // foreign: start it here
        t.run(operation_handle<op_t>(&*op));
        return std::noop_coroutine();
    }
    decltype(auto) await_resume() {
        if (which != 0) {
            using E = set_error_t(std::exception_ptr);
            if (which == int(index_in<E, list>)) {
                rethrow_staged(result.template address<E>());
            }
            std::terminate();
        }
        if constexpr (!std::is_void_v<U>) {
            auto& v = *static_cast<U*>(result.template address<value_sig>());
            U     r = std::move(v);
            destroy_payload<value_sig>(result.template address<value_sig>());
            return r;
        }
    }
};
#endif
} // namespace coro_detail

// co_await a sender from any coroutine: a promise's await_transform can
// return this. A task's promise opts in to resumption records; any other's
// resumptions are all foreign.
template <class P, class S>
auto await_sender(P& p, S&& s) noexcept(std::is_nothrow_constructible_v<std::decay_t<S>, S>) {
    return coro_detail::sender_awaiter<P, std::decay_t<S>>{&p, std::forward<S>(s)};
}

// ---- The C++26-style baseline --------------------------------------------------
// A lazily started task with symmetric transfer both ways: co_await child
// transfers to the child, and the child's final_suspend transfers back.
template <class T>
class sym_task {
  public:
    struct promise_type {
        std::coroutine_handle<> continuation = std::noop_coroutine();
        union {
            T value;
        };
        promise_type() noexcept {}
        ~promise_type() {}

        sym_task get_return_object() noexcept {
            return sym_task(std::coroutine_handle<promise_type>::from_promise(*this));
        }
        std::suspend_always initial_suspend() noexcept { return {}; }
        struct final_awaiter {
            bool await_ready() noexcept { return false; }
            std::coroutine_handle<> await_suspend(std::coroutine_handle<promise_type> h) noexcept {
                return h.promise().continuation;
            }
            void await_resume() noexcept {}
        };
        final_awaiter final_suspend() noexcept { return {}; }
        template <class V>
        void return_value(V&& v) noexcept {
            ::new (&value) T(std::forward<V>(v));
        }
        void unhandled_exception() noexcept { std::terminate(); }
    };

    explicit sym_task(std::coroutine_handle<promise_type> h) noexcept : h_(h) {}
    sym_task(sym_task&& o) noexcept : h_(std::exchange(o.h_, {})) {}
    ~sym_task() {
        if (h_) {
            h_.promise().value.~T();
            h_.destroy();
        }
    }

    bool await_ready() noexcept { return false; }
    std::coroutine_handle<> await_suspend(std::coroutine_handle<> c) noexcept {
        h_.promise().continuation = c;
        return h_;
    }
    T await_resume() noexcept { return std::move(h_.promise().value); }

    // Run to completion from outside, for the root.
    T run() noexcept {
        h_.resume();
        return std::move(h_.promise().value);
    }

  private:
    std::coroutine_handle<promise_type> h_;
};

} // namespace th
