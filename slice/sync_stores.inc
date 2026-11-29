// The synchronous yardstick's definitions: included by stores.cpp, and by
// sync_size.cpp on their own to measure what readiness for an exception
// costs synchronous code.
namespace yard {

value_t mem_store::get(str key) const YARD_NOEXCEPT {
    if (auto it = data.find(key); it != data.end()) {
        return it->second;
    }
    return std::nullopt;
}
result mem_store::fetch(str key) const YARD_NOEXCEPT {
#ifdef SLICE_STACK_DEPTH
    SLICE_NOTE_STACK(in);
#endif
    if (auto it = data.find(key); it != data.end()) {
        return it->second;
    }
    return not_found{};
}

value_t cache::get(str key) const YARD_NOEXCEPT {
    if (auto it = entries.find(key); it != entries.end()) {
        return value_t(it->second);
    }
    auto value = backing->get(key);
    if (value && retain) {
        entries.insert_or_assign(key, *value);
    }
    return value;
}
result cache::fetch(str key) const YARD_NOEXCEPT { return backing->fetch(std::move(key)); }

value_t pass_store::get(str key) const YARD_NOEXCEPT {
    ++calls;
    return inner->get(std::move(key));
}
result pass_store::fetch(str key) const YARD_NOEXCEPT {
    ++calls;
    return inner->fetch(std::move(key));
}

value_t two_tier::get(str key) const YARD_NOEXCEPT {
    if (auto v = primary->get(key)) {
        return v;
    }
    return secondary->get(std::move(key));
}
result two_tier::fetch(str key) const YARD_NOEXCEPT {
    if (auto r = primary->fetch(key)) {
        return r;
    }
    return secondary->fetch(std::move(key));
}

str with_default::get_or(str key, str fallback) const YARD_NOEXCEPT {
    if (auto r = backing->fetch(std::move(key))) {
        return std::move(*r);
    }
    return fallback;
}

} // namespace yard
