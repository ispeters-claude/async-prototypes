// The C++26 baselines' definitions, compiled on their own, as stores.cpp's
// are: a caller sees only the tasks and `function`s the interfaces return.
#include "c26.hpp"

#include <utility>

// GCC 13 reports task's operator delete as mismatched with its operator new
// wherever a coroutine is handed an allocator. They do match: both go
// through the allocator stored behind the promise.
#if defined(__GNUC__) && !defined(__clang__)
    #pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif

namespace c26::tk {

// The head of each coroutine. In the default build it's the member function
// itself and SELF is *this; in the strand build it's the static coroutine
// the member function forwards to (see c26.hpp).
#if C26_ALLOC
    #define C26_TK_CO(R, Class, name, ...) \
        R Class::name##_co(std::allocator_arg_t, [[maybe_unused]] alloc_t alloc, \
                           [[maybe_unused]] const Class& self, __VA_ARGS__)
    #define SELF self
    #define C26_TK_FORWARD1(R, Class, name) \
        R Class::name(std::allocator_arg_t, alloc_t alloc, str key) const { \
            return name##_co(std::allocator_arg, alloc, *this, std::move(key)); \
        }
C26_TK_FORWARD1(get_task, mem_store, get)
C26_TK_FORWARD1(fetch_task, mem_store, fetch)
C26_TK_FORWARD1(get_task, cache, get)
C26_TK_FORWARD1(fetch_task, cache, fetch)
C26_TK_FORWARD1(get_task, pass_store, get)
C26_TK_FORWARD1(fetch_task, pass_store, fetch)
C26_TK_FORWARD1(get_task, two_tier, get)
C26_TK_FORWARD1(fetch_task, two_tier, fetch)
str_task with_default::get_or(std::allocator_arg_t, alloc_t alloc, str key, str fallback) const {
    return get_or_co(std::allocator_arg, alloc, *this, std::move(key), std::move(fallback));
}
#else
    #define C26_TK_CO(R, Class, name, ...) R Class::name(__VA_ARGS__) const
    #define SELF (*this)
#endif

// ---- the leaf ---------------------------------------------------------------
C26_TK_CO(get_task, mem_store, get, str key) {
    if (auto it = SELF.data.find(key); it != SELF.data.end()) {
        co_return value_t(it->second);
    }
    co_return value_t();
}
C26_TK_CO(fetch_task, mem_store, fetch, str key) {
    if (auto it = SELF.data.find(key); it != SELF.data.end()) {
        co_return it->second;
    }
    co_yield ex::with_error(not_found{});
    std::unreachable(); // the yield doesn't come back
}

// ---- the cache --------------------------------------------------------------
C26_TK_CO(get_task, cache, get, str key) {
    if (auto it = SELF.entries.find(key); it != SELF.entries.end()) {
        co_return value_t(it->second);
    }
    auto value = co_await SELF.backing->get(C26_ALLOC_ARG key);
    if (value && SELF.retain) {
        SELF.entries.insert_or_assign(key, *value);
    }
    co_return value;
}

// A typed error reaches the coroutine that awaits a task as an exception.
// To pass it on as the typed error it was, a layer catches it and yields it
// again, outside the handler, where C++ allows an await. Without that the
// exception would leave a task that declares no exception_ptr, which ends
// the program.
#define C26_TK_PASS(call)                   \
    bool missed = false;                    \
    try {                                   \
        co_return co_await call;            \
    } catch (not_found) {                   \
        missed = true;                      \
    }                                       \
    (void) missed;                          \
    co_yield ex::with_error(not_found{});   \
    std::unreachable() /* the yield doesn't come back */

C26_TK_CO(fetch_task, cache, fetch, str key) {
    C26_TK_PASS(SELF.backing->fetch(C26_ALLOC_ARG std::move(key)));
}

// ---- a pass-through layer ---------------------------------------------------
C26_TK_CO(get_task, pass_store, get, str key) {
    ++SELF.calls;
    co_return co_await SELF.inner->get(C26_ALLOC_ARG std::move(key));
}
C26_TK_CO(fetch_task, pass_store, fetch, str key) {
    ++SELF.calls;
    C26_TK_PASS(SELF.inner->fetch(C26_ALLOC_ARG std::move(key)));
}

// ---- two tiers --------------------------------------------------------------
C26_TK_CO(get_task, two_tier, get, str key) {
    if (auto v = co_await SELF.primary->get(C26_ALLOC_ARG key)) {
        co_return v;
    }
    co_return co_await SELF.secondary->get(C26_ALLOC_ARG std::move(key));
}
// The slice's source awaits the second backend inside the handler. C++
// doesn't allow an await there, so the handler only notes the miss.
C26_TK_CO(fetch_task, two_tier, fetch, str key) {
    try {
        co_return co_await SELF.primary->fetch(C26_ALLOC_ARG key);
    } catch (not_found) {
    }
    C26_TK_PASS(SELF.secondary->fetch(C26_ALLOC_ARG std::move(key)));
}

// ---- a default for a typed error --------------------------------------------
C26_TK_CO(str_task, with_default, get_or, str key, str fallback) {
    try {
        co_return co_await SELF.backing->fetch(C26_ALLOC_ARG std::move(key));
    } catch (not_found) {
        co_return std::move(fallback);
    }
}

} // namespace c26::tk

namespace c26::fn {

// ---- the leaf ---------------------------------------------------------------
get_fn mem_store::get(str key) const {
    return get_fn(*this, std::move(key), [](const mem_store& self, str key) noexcept {
        return ex::just() | ex::then([&self, key = std::move(key)]() noexcept {
                   const str* v = self.lookup(key);
                   return v ? value_t(*v) : value_t();
               });
    });
}
// A value and an error are different senders, so the leaf returns a variant
// of them, as P4223R2's cache does for a hit and a miss.
fetch_fn mem_store::fetch(str key) const {
    return fetch_fn(*this, std::move(key), [](const mem_store& self, str key) noexcept {
        using found  = decltype(ex::just(str()));
        using absent = decltype(ex::just_error(not_found{}));
        using result = exec::variant_sender<found, absent>;
        if (const str* v = self.lookup(key)) {
            return result(ex::just(str(*v)));
        }
        return result(ex::just_error(not_found{}));
    });
}

// ---- the cache: P4223R2's cached_lookup -------------------------------------
get_fn cache::get(str key) const {
    return get_fn(*this, std::move(key), [](const cache& self, str key) noexcept {
        return ex::just(std::move(key)) | ex::let_value([&self](const str& key) noexcept {
                   auto miss = [&]() noexcept {
                       return self.backing->get(str(key))
                            | ex::then([&self, &key](value_t value) noexcept {
                                  if (value && self.retain) {
                                      self.entries.insert_or_assign(key, *value);
                                  }
                                  return value;
                              });
                   };
                   using lookup =
                       exec::variant_sender<decltype(ex::just(value_t())), decltype(miss())>;
                   if (auto it = self.entries.find(key); it != self.entries.end()) {
                       return lookup(ex::just(value_t(it->second)));
                   }
                   return lookup(miss());
               });
    });
}
fetch_fn cache::fetch(str key) const {
    return fetch_fn(*this, std::move(key), [](const cache& self, str key) noexcept {
        return self.backing->fetch(std::move(key));
    });
}

// ---- a pass-through layer: the factory returns the inner `function` ---------
get_fn pass_store::get(str key) const {
    return get_fn(*this, std::move(key), [](const pass_store& self, str key) noexcept {
        ++self.calls;
        return self.inner->get(std::move(key));
    });
}
fetch_fn pass_store::fetch(str key) const {
    return fetch_fn(*this, std::move(key), [](const pass_store& self, str key) noexcept {
        ++self.calls;
        return self.inner->fetch(std::move(key));
    });
}

// ---- two tiers --------------------------------------------------------------
get_fn two_tier::get(str key) const {
    return get_fn(*this, std::move(key), [](const two_tier& self, str key) noexcept {
        return ex::just(std::move(key)) | ex::let_value([&self](str& key) noexcept {
                   return self.primary->get(str(key))
                        | ex::let_value([&self, &key](value_t& v) noexcept {
                              using lookup = exec::variant_sender<decltype(ex::just(value_t())),
                                                                  get_fn>;
                              if (v) {
                                  return lookup(ex::just(std::move(v)));
                              }
                              return lookup(self.secondary->get(std::move(key)));
                          });
               });
    });
}
fetch_fn two_tier::fetch(str key) const {
    return fetch_fn(*this, std::move(key), [](const two_tier& self, str key) noexcept {
        return ex::just(std::move(key)) | ex::let_value([&self](str& key) noexcept {
                   return self.primary->fetch(str(key))
                        | ex::let_error(on_not_found{[&self, &key](not_found) noexcept {
                              return self.secondary->fetch(std::move(key));
                          }});
               });
    });
}

// ---- a default for a typed error --------------------------------------------
get_or_fn with_default::get_or(str key, str fallback) const {
    return get_or_fn(*this,
                     std::move(key),
                     std::move(fallback),
                     [](const with_default& self, str key, str fallback) noexcept {
                         return self.backing->fetch(std::move(key))
                              | ex::let_error(on_not_found{
                                  [fallback = std::move(fallback)](not_found) mutable noexcept {
                                      return ex::just(std::move(fallback));
                                  }});
                     });
}

} // namespace c26::fn
