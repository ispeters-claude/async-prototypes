// A stop source for the deferral protocol (DEFER only): stdexec's
// inplace_stop_source, with the one change trampolines ask for.
//
// C++26's stop request runs each callback and discards its result
// ([stoptoken.concepts]/3), so a callback that completes an operation has
// to run the completion itself: inside the request, on the stack of
// whoever asked, before the next callback runs. Here a callback may instead
// return the handle that completes its operation. The request runs every
// callback as C++26 does, in order, and defers only the handles they
// return: those run on the requester's driver, after the request has
// visited every callback, in the order the request reached them. The
// request itself is then a bounded step, and the completions it causes are
// ordinary handles on one trampoline. A deferred handle is erased, so it
// costs one indirect call beyond running the callback.
//
// A callback is one of:
//
//   f()                    returns void: as in C++26, so any C++26 callback
//                          works unchanged
//   f()                    returns a handle: run in the request, as in
//                          C++26; a handle that isn't empty is deferred
//   f(deferrer&)           returns void: it may add to the requester's list,
//                          as forwarding a request to another source does
//
// A callback that returns a handle hands its owner's completion to that
// handle: the owner completes only through it, and destroys the callback
// only once it has run. The handle's node lives in the callback, which is
// in the owner, so it lives until the handle has run. An operation that can
// complete another way too (a timer, say) arbitrates in the callback, as it
// must in C++26: a callback that loses returns an empty handle, and nothing
// is deferred. Running the callbacks in the request, and not deferring
// them, is what makes that sound: by the time the request has finished,
// each callback has made its choice, and a deregistration after that waits
// for nothing.
//
// A request made where there's no driver (request_stop()) runs the deferred
// handles on a local trampoline, once the request has visited every
// callback. A request made from a step (request_stop(d)) puts them at the
// back of d's list; forwarding from one source to another is such a
// request, so a whole tree of stop sources is stopped on the trampoline of
// whoever asked first. Its recursion is one level per source in the tree:
// bounded by the program, not by how often it runs.
//
// A callback registered after stop was requested runs in its constructor,
// as in C++26, and its handle on a local trampoline: there is no driver to
// hand it to. Code that needs to complete through its own driver checks
// first, as stop_leaf does.
//
// Everything else follows stdexec 5afe072's inplace_stop_source: the list,
// the spin lock, and deregistration that waits for a callback running on
// another thread.
#pragma once
#include "handle.hpp"

#include <atomic>
#include <concepts>
#include <memory>
#include <thread>
#include <type_traits>
#include <utility>

#if TH_MODE == TH_DEFER

namespace th {

class inplace_stop_source;
class inplace_stop_token;
template <class F>
class inplace_stop_callback;

namespace stop_detail {

inline void pause() noexcept {
    #if defined(__i386__) || defined(__x86_64__)
    __builtin_ia32_pause();
    #elif defined(__aarch64__) || defined(__arm__)
    asm volatile("yield");
    #endif
}

struct spin_wait {
    void wait() noexcept {
        if (count_++ < yield_threshold) {
            pause();
        } else {
            if (count_ == 0) {
                count_ = yield_threshold;
            }
            std::this_thread::yield();
        }
    }

  private:
    static constexpr unsigned yield_threshold = 20;
    unsigned                  count_          = 0;
};

class callback_base {
  public:
    void execute(deferrer& d) noexcept { execute_(this, d); }

    // A deferring step that runs the callback: for one registered too late,
    // which runs in its constructor, on a local trampoline.
    no_operation defer(deferrer& d) noexcept {
        execute(d);
        return {};
    }

  protected:
    using execute_fn_t = void(callback_base*, deferrer&) noexcept;

    callback_base(const inplace_stop_source* source, execute_fn_t* fn) noexcept
        : source_(source), execute_(fn) {}
    ~callback_base() = default;

    void register_callback() noexcept;

    friend inplace_stop_source;

    // While the callback is in the source's list.
    struct list_members {
        callback_base*  next = nullptr;
        callback_base** prev = nullptr;
    };
    // Once the request has taken it off the list to run it.
    struct execute_members {
        bool*             removed_during_callback = nullptr;
        std::atomic<bool> completed{false};
    };

    const inplace_stop_source* source_;
    // The request sets this to null, under the lock, when it takes the
    // callback off the list; that also switches the union's active member.
    execute_fn_t* execute_;
    union {
        list_members    list_{};
        execute_members exec_;
    };
};

} // namespace stop_detail

class inplace_stop_source {
  public:
    inplace_stop_source() noexcept = default;
    ~inplace_stop_source() {
        if (stop_requested()) {
            sync_with_request_stop();
        }
    }
    inplace_stop_source(inplace_stop_source&&) = delete;

    inplace_stop_token get_token() const noexcept;

    bool stop_requested() const noexcept {
        return (state_.load(std::memory_order_acquire) & stop_requested_flag) != 0;
    }
    static constexpr bool stop_possible() noexcept { return true; }

    // A request with no driver: callbacks' handles run on a local
    // trampoline, once every callback has run.
    bool request_stop() noexcept {
        request r{this};
        run(deferring_handle<request>(&r));
        return r.made;
    }

    // A request from a step: callbacks' handles go to the back of d's list.
    bool request_stop(deferrer& d) noexcept;

  private:
    using callback_base = stop_detail::callback_base;
    friend callback_base;

    struct request {
        inplace_stop_source* source;
        bool                 made = false;
        no_operation         defer(deferrer& d) noexcept {
            made = source->request_stop(d);
            return {};
        }
    };

    std::uint8_t lock() const noexcept;
    void unlock(std::uint8_t old) const noexcept { state_.store(old, std::memory_order_release); }
    bool try_lock_unless_stop_requested(bool set_stop_requested) const noexcept;
    bool try_add_callback(callback_base* cb) const noexcept;
    void remove_callback(callback_base* cb) const noexcept;
    void sync_with_request_stop() noexcept;

    template <class F>
    friend class inplace_stop_callback;

    static constexpr std::uint8_t stop_requested_flag = 1;
    static constexpr std::uint8_t locked_flag         = 2;

    mutable std::atomic<std::uint8_t> state_{0};
    mutable callback_base*            callbacks_ = nullptr;
    std::thread::id                   notifying_thread_;
    bool*                             destroyed_ = nullptr;
};

class inplace_stop_token {
  public:
    template <class F>
    using callback_type = inplace_stop_callback<F>;

    inplace_stop_token() noexcept = default;

    bool stop_requested() const noexcept {
        return source_ != nullptr && source_->stop_requested();
    }
    bool stop_possible() const noexcept { return source_ != nullptr; }

    void swap(inplace_stop_token& o) noexcept { std::swap(source_, o.source_); }
    friend bool operator==(const inplace_stop_token&, const inplace_stop_token&) = default;

  private:
    friend inplace_stop_source;
    template <class F>
    friend class inplace_stop_callback;

    explicit inplace_stop_token(const inplace_stop_source* s) noexcept : source_(s) {}

    const inplace_stop_source* source_ = nullptr;
};

inline inplace_stop_token inplace_stop_source::get_token() const noexcept {
    return inplace_stop_token(this);
}

template <class F>
class inplace_stop_callback : stop_detail::callback_base {
    static constexpr bool takes_deferrer = std::invocable<F, deferrer&>;
    using result_t =
        typename std::conditional_t<takes_deferrer,
                                    std::invoke_result<F, deferrer&>,
                                    std::invoke_result<F>>::type;
    static constexpr bool returns_handle = !std::is_void_v<result_t>;
    static_assert(!(takes_deferrer && returns_handle),
                  "a callback that takes the deferrer adds to its list instead of returning");

    struct no_node {};

  public:
    using callback_type = F;

    template <class G>
        requires std::constructible_from<F, G>
    explicit inplace_stop_callback(inplace_stop_token token, G&& g) noexcept(
        std::is_nothrow_constructible_v<F, G>)
        : callback_base(token.source_, &execute_impl), f_(std::forward<G>(g)) {
        register_callback();
    }
    ~inplace_stop_callback() {
        if (source_ != nullptr) {
            source_->remove_callback(this);
        }
    #ifdef TH_CHECK_NODES
        if constexpr (returns_handle) {
            node_check::none_in(&deferred_, sizeof deferred_, "inplace_stop_callback");
        }
    #endif
        if (execute_ == nullptr) {
            std::destroy_at(&exec_);
        }
    }
    inplace_stop_callback(inplace_stop_callback&&) = delete;

  private:
    // Run by the request (or, registered too late, by the constructor). A
    // handle the callback returns is deferred to the back of d's list, in
    // the callback's node: after the request, or the constructor, has
    // finished with the callback.
    static void execute_impl(callback_base* b, deferrer& d) noexcept {
        auto& self = *static_cast<inplace_stop_callback*>(b);
        if constexpr (takes_deferrer) {
            std::move(self.f_)(d);
        } else if constexpr (!returns_handle) {
            std::move(self.f_)();
        } else {
            erased_handle e = erased_handle(std::move(self.f_)());
            if (e) {
                self.deferred_.then = e;
                d.push_back(self.deferred_);
            }
        }
    }

    [[no_unique_address]] F f_;
    [[no_unique_address]] std::conditional_t<returns_handle, deferral, no_node> deferred_;
};

template <class F>
inplace_stop_callback(inplace_stop_token, F) -> inplace_stop_callback<F>;

// ---- The source -------------------------------------------------------------

inline void stop_detail::callback_base::register_callback() noexcept {
    if (source_ != nullptr && !source_->try_add_callback(this)) {
        source_ = nullptr;
        // Stop was requested already: run now, as C++26 does.
        run(deferring_handle<callback_base>(this));
    }
}

inline bool inplace_stop_source::request_stop(deferrer& d) noexcept {
    if (!try_lock_unless_stop_requested(true)) {
        return false;
    }
    notifying_thread_ = std::this_thread::get_id();

    // The destructor sets this if a callback destroys us.
    bool destroyed = false;
    destroyed_     = &destroyed;

    while (callbacks_ != nullptr) {
        callback_base* cb = callbacks_;
        callbacks_        = cb->list_.next;
        if (callbacks_ != nullptr) {
            callbacks_->list_.prev = &callbacks_;
        }
        // Off the list: reuse its list members' storage. Before unlocking:
        // once remove_callback sees execute_ null, it reads these.
        auto* execute = std::exchange(cb->execute_, nullptr);
        std::construct_at(&cb->exec_);

        bool removed_during_callback        = false;
        cb->exec_.removed_during_callback = &removed_during_callback;

        state_.store(stop_requested_flag, std::memory_order_release);

        execute(cb, d);

        if (!removed_during_callback) {
            cb->exec_.removed_during_callback = nullptr;
            cb->exec_.completed.store(true, std::memory_order_release);
        }
        if (destroyed) {
            return true; // a callback destroyed us: don't touch *this
        }
        lock();
    }

    destroyed_ = nullptr;
    state_.store(stop_requested_flag, std::memory_order_release);
    return true;
}

inline void inplace_stop_source::sync_with_request_stop() noexcept {
    std::uint8_t    old       = lock();
    bool*           destroyed = destroyed_;
    std::thread::id notifier  = notifying_thread_;
    unlock(old);

    if (destroyed != nullptr && std::this_thread::get_id() == notifier) {
        *destroyed = true; // a callback is destroying us from inside the request
    } else {
        stop_detail::spin_wait spin; // wait for the request on the other thread
        while (destroyed != nullptr) {
            spin.wait();
            old       = lock();
            destroyed = destroyed_;
            unlock(old);
        }
    }
}

inline std::uint8_t inplace_stop_source::lock() const noexcept {
    stop_detail::spin_wait spin;
    std::uint8_t           old = state_.load(std::memory_order_relaxed);
    do {
        while ((old & locked_flag) != 0) {
            spin.wait();
            old = state_.load(std::memory_order_relaxed);
        }
    } while (!state_.compare_exchange_weak(
        old, old | locked_flag, std::memory_order_acquire, std::memory_order_relaxed));
    return old;
}

inline bool inplace_stop_source::try_lock_unless_stop_requested(
    bool set_stop_requested) const noexcept {
    stop_detail::spin_wait spin;
    std::uint8_t           old = state_.load(std::memory_order_relaxed);
    do {
        for (;;) {
            if ((old & stop_requested_flag) != 0) {
                return false;
            }
            if (old == 0) {
                break;
            }
            spin.wait();
            old = state_.load(std::memory_order_relaxed);
        }
    } while (!state_.compare_exchange_weak(
        old,
        set_stop_requested ? std::uint8_t(locked_flag | stop_requested_flag) : locked_flag,
        std::memory_order_acq_rel,
        std::memory_order_relaxed));
    return true;
}

inline bool inplace_stop_source::try_add_callback(callback_base* cb) const noexcept {
    if (!try_lock_unless_stop_requested(false)) {
        return false;
    }
    cb->list_.next = callbacks_;
    cb->list_.prev = &callbacks_;
    if (callbacks_ != nullptr) {
        callbacks_->list_.prev = &cb->list_.next;
    }
    callbacks_ = cb;
    unlock(0);
    return true;
}

inline void inplace_stop_source::remove_callback(callback_base* cb) const noexcept {
    std::uint8_t old = lock();
    if (cb->execute_ != nullptr) {
        // Not run yet: unlink it.
        *cb->list_.prev = cb->list_.next;
        if (cb->list_.next != nullptr) {
            cb->list_.next->list_.prev = cb->list_.prev;
        }
        unlock(old);
        return;
    }
    std::thread::id notifier = notifying_thread_;
    unlock(old);
    // Run already, or running on another thread.
    if (std::this_thread::get_id() == notifier) {
        if (cb->exec_.removed_during_callback != nullptr) {
            *cb->exec_.removed_during_callback = true;
        }
    } else {
        stop_detail::spin_wait spin;
        while (!cb->exec_.completed.load(std::memory_order_acquire)) {
            spin.wait();
        }
    }
}

} // namespace th

#endif
