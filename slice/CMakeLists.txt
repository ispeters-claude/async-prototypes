# SPDX-License-Identifier: MIT

# stdexec provides the completion_signatures machinery and stop tokens, as
# for typed-handle, and the C++26 baselines: `task`, and P4223R2's
# `function`. At 30acdb0, which the slice used before the baselines, a
# `function` that names a query doesn't compile under let_value.
async_prototypes_stdexec(5afe072)

# The checks in every configuration: TH_MODE (EAGER 0, ERASED 1, TYPED 2,
# VARIANT 3) by SLICE_DEST (CHAIN 0, ONCE 1, RECORD 2, OUT 3) by
# TH_INLINE_RECEIVERS (0, 1).
foreach(mode 0 1 2 3)
    foreach(dest 0 1 2 3)
        foreach(inl 0 1)
            set(config ${mode}.${dest}.${inl})
            add_executable(async_prototypes.slice.checks.${config})
            target_sources(async_prototypes.slice.checks.${config} PRIVATE checks.cpp stores.cpp)
            target_compile_definitions(
                async_prototypes.slice.checks.${config}
                PRIVATE TH_MODE=${mode} SLICE_DEST=${dest} TH_INLINE_RECEIVERS=${inl} SLICE_COUNT
            )
            target_link_libraries(
                async_prototypes.slice.checks.${config}
                PRIVATE async_prototypes.stdexec.5afe072
            )
            add_test(NAME slice.checks.${config} COMMAND async_prototypes.slice.checks.${config})
        endforeach()
    endforeach()
endforeach()

# Where a push reports failure (SLICE_PUSH_THROWS): the checks again, and
# checks_fail, which fails each of a call's pushes in turn.
foreach(dest 0 1 2 3)
    foreach(inl 0 1)
        set(config ${dest}.${inl})
        foreach(program checks checks_fail)
            add_executable(async_prototypes.slice.${program}.throws.${config})
            target_sources(
                async_prototypes.slice.${program}.throws.${config}
                PRIVATE ${program}.cpp stores.cpp
            )
            target_compile_definitions(
                async_prototypes.slice.${program}.throws.${config}
                PRIVATE
                    TH_MODE=3
                    SLICE_DEST=${dest}
                    TH_INLINE_RECEIVERS=${inl}
                    SLICE_COUNT
                    SLICE_PUSH_THROWS
            )
            target_link_libraries(
                async_prototypes.slice.${program}.throws.${config}
                PRIVATE async_prototypes.stdexec.5afe072
            )
            add_test(
                NAME slice.${program}.throws.${config}
                COMMAND async_prototypes.slice.${program}.throws.${config}
            )
        endforeach()
    endforeach()
endforeach()

# The C++26 baselines' checks, once per C26_ALLOC: frames from
# std::allocator (0), or from the async stack with its allocator named and
# noexcept (1), erased (2), or named and able to throw (3).
foreach(alloc 0 1 2 3)
    add_executable(async_prototypes.slice.checks_c26.${alloc})
    target_sources(
        async_prototypes.slice.checks_c26.${alloc}
        PRIVATE checks_c26.cpp stores.cpp c26_stores.cpp
    )
    target_compile_definitions(
        async_prototypes.slice.checks_c26.${alloc}
        PRIVATE TH_MODE=3 C26_ALLOC=${alloc} SLICE_COUNT
    )
    target_link_libraries(
        async_prototypes.slice.checks_c26.${alloc}
        PRIVATE async_prototypes.stdexec.5afe072
    )
    add_test(
        NAME slice.checks_c26.${alloc}
        COMMAND async_prototypes.slice.checks_c26.${alloc}
    )
endforeach()

# The bench in the default configuration (VARIANT, CHAIN), with
# a short run of every scenario; cg.sh builds the others.
add_executable(async_prototypes.slice.bench)
target_sources(
    async_prototypes.slice.bench
    PRIVATE bench.cpp stores.cpp bench_c26.cpp c26_stores.cpp
)
target_compile_definitions(async_prototypes.slice.bench PRIVATE TH_MODE=3)
target_link_libraries(async_prototypes.slice.bench PRIVATE async_prototypes.stdexec.5afe072)
add_test(NAME slice.bench COMMAND sh -c "for s in $(\"$<TARGET_FILE:async_prototypes.slice.bench>\" list); do \"$<TARGET_FILE:async_prototypes.slice.bench>\" $s 100 || exit 1; done")

foreach(mode 2 3)
    foreach(firewall 0 4)
        add_executable(async_prototypes.slice.build_time.${mode}.${firewall})
        target_sources(async_prototypes.slice.build_time.${mode}.${firewall} PRIVATE build_time.cpp)
        target_compile_definitions(
            async_prototypes.slice.build_time.${mode}.${firewall}
            PRIVATE TH_MODE=${mode} DEPTH=16 FIREWALL=${firewall}
        )
        target_link_libraries(
            async_prototypes.slice.build_time.${mode}.${firewall}
            PRIVATE async_prototypes.stdexec.5afe072
        )
        add_test(
            NAME slice.build_time.${mode}.${firewall}
            COMMAND async_prototypes.slice.build_time.${mode}.${firewall}
        )
    endforeach()
endforeach()

# One more build of a checks program, with further definitions: VARIANT, and
# CHAIN unless the definitions say otherwise.
function(slice_variant name program)
    set(target async_prototypes.slice.${name})
    add_executable(${target})
    target_sources(${target} PRIVATE ${program}.cpp stores.cpp)
    target_compile_definitions(${target} PRIVATE TH_MODE=3 SLICE_COUNT ${ARGN})
    target_link_libraries(${target} PRIVATE async_prototypes.stdexec.5afe072)
    add_test(NAME slice.${name} COMMAND ${target})
endfunction()

# The reductions of a layer's cost, each alone and all together: no liveness
# flags, arguments by reference, the direct entry.
slice_variant(checks.no_flags checks SLICE_NO_LIVE_FLAGS TH_INLINE_RECEIVERS=1)
slice_variant(checks.args_by_ref checks SLICE_ARGS_BY_REF TH_INLINE_RECEIVERS=1)
slice_variant(checks.direct checks SLICE_DIRECT_ENTRY TH_INLINE_RECEIVERS=1)
foreach(dest 0 1 2 3)
    foreach(inl 0 1)
        slice_variant(
            checks.reduced.${dest}.${inl}
            checks
            SLICE_DEST=${dest}
            TH_INLINE_RECEIVERS=${inl}
            SLICE_NO_LIVE_FLAGS
            SLICE_ARGS_BY_REF
            SLICE_DIRECT_ENTRY
        )
    endforeach()
endforeach()
foreach(program checks checks_fail)
    slice_variant(
        ${program}.reduced.throws
        ${program}
        TH_INLINE_RECEIVERS=1
        SLICE_NO_LIVE_FLAGS
        SLICE_ARGS_BY_REF
        SLICE_DIRECT_ENTRY
        SLICE_PUSH_THROWS
    )
endforeach()

# Other ways to report a failed push, and the caller's choice of policy.
foreach(inl 0 1)
    foreach(program checks checks_fail)
        slice_variant(
            ${program}.typed.${inl} ${program} TH_INLINE_RECEIVERS=${inl} SLICE_PUSH_THROWS
            SLICE_PUSH_FAILURE_TYPED
        )
        slice_variant(${program}.returns.${inl} ${program} TH_INLINE_RECEIVERS=${inl} SLICE_PUSH_RETURNS)
        slice_variant(${program}.abandon.${inl} ${program} TH_INLINE_RECEIVERS=${inl} SLICE_PUSH_ABANDON)
        slice_variant(
            ${program}.policy.${inl} ${program} TH_INLINE_RECEIVERS=${inl} SLICE_PUSH_THROWS
            SLICE_PUSH_POLICY
        )
        # Frames allocated in connect: a failure thrown (1), or kept for start (2).
        foreach(cell 1 2)
            slice_variant(
                ${program}.connect${cell}.${inl} ${program} TH_INLINE_RECEIVERS=${inl}
                SLICE_PUSH_THROWS SLICE_ALLOC_CONNECT=${cell}
            )
        endforeach()
    endforeach()
    slice_variant(
        checks_policy.${inl} checks_policy TH_INLINE_RECEIVERS=${inl} SLICE_PUSH_THROWS
        SLICE_PUSH_POLICY
    )
endforeach()

# Machine stack depth on the way into and out of a call.
add_executable(async_prototypes.slice.stack_depth)
target_sources(async_prototypes.slice.stack_depth PRIVATE stack_depth.cpp stores.cpp)
target_compile_definitions(async_prototypes.slice.stack_depth PRIVATE TH_MODE=3 SLICE_STACK_DEPTH)
target_link_libraries(async_prototypes.slice.stack_depth PRIVATE async_prototypes.stdexec.5afe072)
add_test(NAME slice.stack_depth COMMAND async_prototypes.slice.stack_depth)

# The defaulted completion function: `then` takes its values as arguments.
foreach(inl 0 1)
    slice_variant(checks.set_value.${inl} checks TH_INLINE_RECEIVERS=${inl} TH_SET_VALUE_CPO=1)
    add_executable(async_prototypes.slice.build_time.set_value.${inl})
    target_sources(async_prototypes.slice.build_time.set_value.${inl} PRIVATE build_time.cpp)
    target_compile_definitions(
        async_prototypes.slice.build_time.set_value.${inl}
        PRIVATE TH_MODE=3 DEPTH=16 FIREWALL=0 TH_INLINE_RECEIVERS=${inl} TH_SET_VALUE_CPO=1
    )
    target_link_libraries(
        async_prototypes.slice.build_time.set_value.${inl}
        PRIVATE async_prototypes.stdexec.5afe072
    )
    add_test(
        NAME slice.build_time.set_value.${inl}
        COMMAND async_prototypes.slice.build_time.set_value.${inl}
    )
endforeach()

# A C++26 sender through the generic adaptor, and the checks beyond the
# spine: three of P4014R2's examples, threads, forks and stop requests.
foreach(inl 0 1)
    foreach(program adapt_bench checks_extra)
        add_executable(async_prototypes.slice.${program}.${inl})
        target_sources(async_prototypes.slice.${program}.${inl} PRIVATE ${program}.cpp)
        target_compile_definitions(
            async_prototypes.slice.${program}.${inl}
            PRIVATE TH_MODE=3 TH_INLINE_RECEIVERS=${inl} SLICE_COUNT
        )
        target_link_libraries(
            async_prototypes.slice.${program}.${inl}
            PRIVATE async_prototypes.stdexec.5afe072
        )
        add_test(NAME slice.${program}.${inl} COMMAND async_prototypes.slice.${program}.${inl})
    endforeach()
    target_sources(async_prototypes.slice.checks_extra.${inl} PRIVATE stores.cpp)
endforeach()

# TAIL (4), where the compiler has Robert Leahy's tail returns
# ([[gnu::tail_callable]], [[gnu::tail_return]]; see the README): the checks
# in every destination design, the reduced layer, the checks beyond the
# spine, the adaptor and machine stack depth. Other compilers ignore unknown
# attributes with a warning, hence -Werror.
include(CheckCXXSourceCompiles)
set(CMAKE_REQUIRED_FLAGS "-Werror")
check_cxx_source_compiles(
    "[[gnu::tail_callable]] int f(int x) { return x; }
     [[gnu::tail_callable]] int g(int x) { [[gnu::tail_return]] return f(x); }
     int main() { return g(0); }"
    ASYNC_PROTOTYPES_HAVE_TAIL_RETURN
)
unset(CMAKE_REQUIRED_FLAGS)
if(ASYNC_PROTOTYPES_HAVE_TAIL_RETURN)
    function(slice_tail name)
        set(target async_prototypes.slice.${name})
        add_executable(${target})
        target_sources(${target} PRIVATE ${ARGV1})
        target_compile_definitions(${target} PRIVATE TH_MODE=4 ${ARGV2})
        target_link_libraries(${target} PRIVATE async_prototypes.stdexec.5afe072)
        add_test(NAME slice.${name} COMMAND ${target})
    endfunction()
    foreach(dest 0 1 2 3)
        foreach(inl 0 1)
            slice_tail(checks.4.${dest}.${inl} "checks.cpp;stores.cpp"
                       "SLICE_DEST=${dest};TH_INLINE_RECEIVERS=${inl};SLICE_COUNT")
        endforeach()
    endforeach()
    slice_tail(checks.reduced.4 "checks.cpp;stores.cpp"
               "SLICE_COUNT;SLICE_NO_LIVE_FLAGS;SLICE_ARGS_BY_REF;SLICE_DIRECT_ENTRY")
    foreach(inl 0 1)
        slice_tail(checks_extra.4.${inl} "checks_extra.cpp;stores.cpp"
                   "TH_INLINE_RECEIVERS=${inl};SLICE_COUNT")
        slice_tail(adapt_bench.4.${inl} "adapt_bench.cpp" "TH_INLINE_RECEIVERS=${inl};SLICE_COUNT")
    endforeach()
    slice_tail(stack_depth.4 "stack_depth.cpp;stores.cpp" "SLICE_STACK_DEPTH")
endif()
