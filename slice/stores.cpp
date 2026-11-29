// The definitions behind the interfaces, compiled on their own: a caller
// sees only `function`s and the entry points their constructors generate.
// Each factory borrows the object and the curried arguments, and returns
// the hand-lowered body as a sender.
#include "kv.hpp"
#include "sync.hpp"

namespace kv {

template <template <class> class Body, class Sigs, class... Args>
TH_INLINE body_sender<Body, Sigs, Args...> body(Args... args) noexcept {
    return {{args...}};
}

// One interface function's definition: KV_ENTRY(class, name, its function
// type, (parameters), (the parameters, forwarded), factory). With the direct
// entry it defines the virtual entry point, whose code is what the
// descriptor's submit would have been.
#ifdef SLICE_DIRECT_ENTRY
    #define KV_ENTRY(Class, name, Fn, params, fwd, ...)                                      \
        KV_ENTRY_DECL(Class::name, Fn) {                                                     \
            return Fn::gen_t<Class, decltype(__VA_ARGS__)>::submit(this, args,               \
                                                                      k SLICE_OUT_ARG, sp);  \
        }
#else
    #define KV_ENTRY(Class, name, Fn, params, fwd, ...)                                      \
        Fn Class::name(KV_STRIP params) const { return Fn(*this, KV_STRIP fwd, __VA_ARGS__); }
#endif

KV_ENTRY(mem_store, get, get_fn, (KV_PARAM(str) key), (std::move(key)), [](const mem_store& self, str& key) noexcept {
        return body<mem_get_op, get_sigs>(&self, &key);
    })
KV_ENTRY(mem_store, fetch, fetch_fn, (KV_PARAM(str) key), (std::move(key)), [](const mem_store& self, str& key) noexcept {
        return body<mem_fetch_op, fetch_sigs>(&self, &key);
    })

KV_ENTRY(cache, get, get_fn, (KV_PARAM(str) key), (std::move(key)), [](const cache& self, str& key) noexcept {
        return body<cache_get_op, get_sigs>(&self, &key);
    })
KV_ENTRY(cache, fetch, fetch_fn, (KV_PARAM(str) key), (std::move(key)), [](const cache& self, str& key) noexcept {
        return body<cache_fetch_op, fetch_sigs>(self.backing, &key);
    })

KV_ENTRY(pass_store, get, get_fn, (KV_PARAM(str) key), (std::move(key)), [](const pass_store& self, str& key) noexcept {
        ++self.calls;
        return body<pass_get_op, get_sigs>(self.inner, &key);
    })
KV_ENTRY(pass_store, fetch, fetch_fn, (KV_PARAM(str) key), (std::move(key)), [](const pass_store& self, str& key) noexcept {
        ++self.calls;
        return body<pass_fetch_op, fetch_sigs>(self.inner, &key);
    })

KV_ENTRY(eager_pass, get, get_fn, (KV_PARAM(str) key), (std::move(key)), [](const eager_pass& self, str& key) noexcept {
        ++self.calls;
        return self.inner->get(std::move(key));
    })
KV_ENTRY(eager_pass, fetch, fetch_fn, (KV_PARAM(str) key), (std::move(key)), [](const eager_pass& self, str& key) noexcept {
        ++self.calls;
        return self.inner->fetch(std::move(key));
    })

KV_ENTRY(two_tier, get, get_fn, (KV_PARAM(str) key), (std::move(key)), [](const two_tier& self, str& key) noexcept {
        return body<tier_get_op, get_sigs>(&self, &key);
    })
KV_ENTRY(two_tier, fetch, fetch_fn, (KV_PARAM(str) key), (std::move(key)), [](const two_tier& self, str& key) noexcept {
        return body<tier_fetch_op, fetch_sigs>(&self, &key);
    })

KV_ENTRY(with_default, get_or, get_or_fn, (KV_PARAM(str) key, KV_PARAM(str) fallback), (std::move(key), std::move(fallback)), [](const with_default& self, str& key, str& fallback) noexcept {
        return body<get_or_op, str_sigs>(&self, &key, &fallback);
    })

KV_ENTRY(mem5_store, fetch, fetch5_fn, (KV_PARAM(str) key), (std::move(key)), [](const mem5_store& self, str& key) noexcept {
        return body<mem5_op, fetch5_sigs>(&self, &key);
    })
KV_ENTRY(pass5_store, fetch, fetch5_fn, (KV_PARAM(str) key), (std::move(key)), [](const pass5_store& self, str& key) noexcept {
        return body<pass5_op, fetch5_sigs>(self.inner, &key);
    })

KV_ENTRY(pinned_mem, fetch, pinned_fn, (KV_PARAM(str) key), (std::move(key)), [](const pinned_mem& self, str& key) noexcept {
        return body<pinned_fetch_op, pinned_sigs>(&self, &key);
    })
KV_ENTRY(pinned_default, get_or, pinned_value_fn, (KV_PARAM(str) key), (std::move(key)), [](const pinned_default& self, str& key) noexcept {
        return body<pinned_get_or_op, pinned_value_sigs>(&self, &key);
    })

generic_fn generic_src::value() const {
    return generic_fn(*this, [](const generic_src&) noexcept {
        return then(just(str("value-g")), [](str v) noexcept { return v; });
    });
}

} // namespace kv

// ---- the synchronous yardstick ---------------------------------------------
// STORES_NO_YARD leaves the yardstick out, to size the slice's stores alone.
#ifndef STORES_NO_YARD
    #include "sync_stores.inc"
#endif
