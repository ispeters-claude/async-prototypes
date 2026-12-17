# SPDX-License-Identifier: MIT

# stdexec provides the completion_signatures machinery and stop tokens, as
# for typed-handle, and the C++26 baselines: `task`, and P4223R2's
# `function`. At 30acdb0, which the slice used before the baselines, a
# `function` that names a query doesn't compile under let_value.
async_prototypes_stdexec(5afe072)

# The checks in every configuration: TH_MODE (EAGER 0, ERASED 1, TYPED 2,
# VARIANT 3, DEFER 4, and 4t: DEFER with guaranteed tail calls) by SLICE_DEST
# (CHAIN 0, ONCE 1, RECORD 2, OUT 3) by TH_INLINE_RECEIVERS (0, 1).
function(slice_mode_definitions target mode)
    if(mode STREQUAL "4t")
        target_compile_definitions(${target} PRIVATE TH_MODE=4 TH_TAIL=1)
    elseif(mode STREQUAL "5t")
        target_compile_definitions(${target} PRIVATE TH_MODE=5 TH_TAIL=1)
    else()
        target_compile_definitions(${target} PRIVATE TH_MODE=${mode})
    endif()
endfunction()

foreach(mode 0 1 2 3 4 4t)
    foreach(dest 0 1 2 3)
        foreach(inl 0 1)
            set(config ${mode}.${dest}.${inl})
            add_executable(async_prototypes.slice.checks.${config})
            target_sources(async_prototypes.slice.checks.${config} PRIVATE checks.cpp stores.cpp)
            slice_mode_definitions(async_prototypes.slice.checks.${config} ${mode})
            target_compile_definitions(
                async_prototypes.slice.checks.${config}
                PRIVATE SLICE_DEST=${dest} TH_INLINE_RECEIVERS=${inl} SLICE_COUNT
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
# The same beyond the spine in DEFER, with and without tail calls.
foreach(mode 4 4t)
    foreach(inl 0 1)
        foreach(program adapt_bench checks_extra)
            set(target async_prototypes.slice.${program}.${mode}.${inl})
            add_executable(${target})
            target_sources(${target} PRIVATE ${program}.cpp)
            slice_mode_definitions(${target} ${mode})
            target_compile_definitions(${target} PRIVATE TH_INLINE_RECEIVERS=${inl} SLICE_COUNT)
            target_link_libraries(${target} PRIVATE async_prototypes.stdexec.5afe072)
            add_test(NAME slice.${program}.${mode}.${inl} COMMAND ${target})
        endforeach()
        target_sources(
            async_prototypes.slice.checks_extra.${mode}.${inl}
            PRIVATE stores.cpp
        )
    endforeach()
endforeach()

# Small programs run inside static_assert, and again at run time, in EAGER,
# VARIANT and DEFER. Under UBSan, GCC 16 inserts null checks on function pointers that it
# then can't fold in a constant expression, so those three checks are off here.
foreach(mode 0 3 4 4t)
    add_executable(async_prototypes.slice.checks_constexpr.${mode})
    target_sources(async_prototypes.slice.checks_constexpr.${mode} PRIVATE checks_constexpr.cpp)
    slice_mode_definitions(async_prototypes.slice.checks_constexpr.${mode} ${mode})
    target_compile_options(
        async_prototypes.slice.checks_constexpr.${mode}
        PRIVATE
            $<$<CXX_COMPILER_ID:GNU>:-fno-sanitize=null,nonnull-attribute,returns-nonnull-attribute>
    )
    target_link_libraries(
        async_prototypes.slice.checks_constexpr.${mode}
        PRIVATE async_prototypes.stdexec.5afe072
    )
    add_test(
        NAME slice.checks_constexpr.${mode}
        COMMAND async_prototypes.slice.checks_constexpr.${mode}
    )
endforeach()

# The deferral protocol's checks: gate cascades, loops and erased loops, with
# machine-stack depth. The nested baselines (EAGER, VARIANT) stop at 1000
# waiters; DEFER runs to 1,000,000.
foreach(mode 0 3 4 4t)
    add_executable(async_prototypes.slice.checks_defer.${mode})
    target_sources(async_prototypes.slice.checks_defer.${mode} PRIVATE checks_defer.cpp)
    slice_mode_definitions(async_prototypes.slice.checks_defer.${mode} ${mode})
    target_compile_definitions(async_prototypes.slice.checks_defer.${mode} PRIVATE TH_CHECK_NODES)
    target_link_libraries(
        async_prototypes.slice.checks_defer.${mode}
        PRIVATE async_prototypes.stdexec.5afe072
    )
    if(mode STREQUAL "0" OR mode STREQUAL "3")
        set(cap 1000)
    else()
        set(cap 1000000)
    endif()
    add_test(
        NAME slice.checks_defer.${mode}
        COMMAND async_prototypes.slice.checks_defer.${mode} ${cap}
    )
    # Stack depth is meaningless on ASan's fake stack.
    set_tests_properties(
        slice.checks_defer.${mode}
        PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0"
    )
endforeach()

# SLOT: the same checks, and its scenarios. (Its reader-writer, leftover and
# stop checks are with the other modes', below.)
foreach(name checks_defer bench_defer)
    set(target async_prototypes.slice.${name}.5)
    add_executable(${target})
    target_sources(${target} PRIVATE ${name}.cpp)
    slice_mode_definitions(${target} 5)
    target_compile_definitions(${target} PRIVATE TH_CHECK_NODES)
    target_link_libraries(${target} PRIVATE async_prototypes.stdexec.5afe072)
endforeach()
add_test(
    NAME slice.checks_defer.5
    COMMAND async_prototypes.slice.checks_defer.5 1000000
)
set_tests_properties(
    slice.checks_defer.5
    PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0"
)
foreach(
    scenario
    rt4
    rt4_typed
    erased4
    loop_typed
    loop_erased
    loop_mixed
    empty50
    parse50
    gate_alone
    gate_handoff
    rw_to_readers4
    stop_tree
    any_stop
    all3_typed
    all3_erased
)
    add_test(
        NAME slice.bench_defer.5.${scenario}
        COMMAND async_prototypes.slice.bench_defer.5 ${scenario} 100
    )
endforeach()

# The four versions compared: SLOT's starts and completions as templates on the
# loops they're inside of, or not, and DEFER's choices with and without erased
# alternatives. The other value of each switch is the default, checked above;
# SLOT's `function` is checked with both.
foreach(variant 4.TH_CHOICE_ERASED 5.TH_SLOT_PLAIN)
    string(SUBSTRING ${variant} 0 1 mode)
    string(SUBSTRING ${variant} 2 -1 switch)
    if(mode EQUAL 4)
        set(value 0)
    else()
        set(value 1)
    endif()
    set(target async_prototypes.slice.checks_defer.${variant})
    add_executable(${target})
    target_sources(${target} PRIVATE checks_defer.cpp)
    slice_mode_definitions(${target} ${mode})
    target_compile_definitions(${target} PRIVATE ${switch}=${value} TH_CHECK_NODES)
    target_link_libraries(${target} PRIVATE async_prototypes.stdexec.5afe072)
    add_test(NAME slice.checks_defer.${variant} COMMAND ${target} 1000000)
    set_tests_properties(
        slice.checks_defer.${variant}
        PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0"
    )
endforeach()
foreach(plain 0 1)
    set(target async_prototypes.slice.checks_slot.${plain})
    add_executable(${target})
    target_sources(${target} PRIVATE checks.cpp stores.cpp)
    slice_mode_definitions(${target} 5)
    target_compile_definitions(
        ${target}
        PRIVATE TH_SLOT_PLAIN=${plain} TH_CHECK_NODES SLICE_COUNT
    )
    target_link_libraries(${target} PRIVATE async_prototypes.stdexec.5afe072)
    add_test(NAME slice.checks_slot.${plain} COMMAND ${target})
endforeach()

# The misuse table's algorithms (misuse.sh), written without a mistake.
foreach(mode 4 5)
    set(target async_prototypes.slice.misuse.${mode})
    add_executable(${target})
    target_sources(${target} PRIVATE misuse.cpp)
    slice_mode_definitions(${target} ${mode})
    target_compile_definitions(${target} PRIVATE TH_CHECK_NODES)
    target_link_libraries(${target} PRIVATE async_prototypes.stdexec.5afe072)
    foreach(part loop gate)
        set(args 20000)
        if(part STREQUAL gate)
            list(APPEND args gate)
        endif()
        add_test(NAME slice.misuse.${mode}.${part} COMMAND ${target} ${args})
        set_tests_properties(
            slice.misuse.${mode}.${part}
            PROPERTIES PASS_REGULAR_EXPRESSION "^ok"
        )
    endforeach()
endforeach()

# The reader-writer gate (stage 6): bursts of readers, cascades of writers and
# readers, and rt5 across threads (also run under ThreadSanitizer by hand). The
# nested baselines stop at 1000.
foreach(mode 0 3 4 4t 5 5t)
    set(target async_prototypes.slice.checks_rw.${mode})
    add_executable(${target})
    target_sources(${target} PRIVATE checks_rw.cpp)
    slice_mode_definitions(${target} ${mode})
    target_compile_definitions(${target} PRIVATE TH_CHECK_NODES)
    target_link_libraries(${target} PRIVATE async_prototypes.stdexec.5afe072)
    if(mode STREQUAL "0" OR mode STREQUAL "3")
        set(cap 1000)
    else()
        set(cap 1000000)
    endif()
    add_test(NAME slice.checks_rw.${mode} COMMAND ${target} ${cap} 50)
    set_tests_properties(
        slice.checks_rw.${mode}
        PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0"
    )
endforeach()

# Leftovers that aren't the follower's own work: a gate's release inside a
# when_all's launch, and inside a reader-writer gate's launch of readers.
# Before the fix, the first was a use after free under ASan and the second
# looped for ever (the program's alarm fails it).
foreach(mode 0 3 4 4t 5 5t)
    set(target async_prototypes.slice.checks_leftover.${mode})
    add_executable(${target})
    target_sources(${target} PRIVATE checks_leftover.cpp)
    slice_mode_definitions(${target} ${mode})
    target_compile_definitions(${target} PRIVATE TH_CHECK_NODES)
    target_link_libraries(${target} PRIVATE async_prototypes.stdexec.5afe072)
    add_test(NAME slice.checks_leftover.${mode} COMMAND ${target})
    set_tests_properties(slice.checks_leftover.${mode} PROPERTIES TIMEOUT 60)
endforeach()

# The returned form of the store (TH_RETURNED): DEFER's protocol, gate,
# reader-writer and leftover checks, with deferrals returned from each
# erased call instead of passed down.
foreach(program checks_defer checks_rw checks_leftover)
    set(target async_prototypes.slice.${program}.returned)
    add_executable(${target})
    target_sources(${target} PRIVATE ${program}.cpp)
    slice_mode_definitions(${target} 4)
    target_compile_definitions(${target} PRIVATE TH_RETURNED TH_CHECK_NODES)
    target_link_libraries(${target} PRIVATE async_prototypes.stdexec.5afe072)
    if(program STREQUAL "checks_leftover")
        add_test(NAME slice.${program}.returned COMMAND ${target})
    elseif(program STREQUAL "checks_rw")
        add_test(NAME slice.${program}.returned COMMAND ${target} 1000000 50)
    else()
        add_test(NAME slice.${program}.returned COMMAND ${target} 1000000)
    endif()
    set_tests_properties(
        slice.${program}.returned
        PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0"
    )
endforeach()

# Other ways of bounding a gate cascade's stack against DEFER's, by
# TH_GATE_RELEASE: C++26's (a scheduler hop, a thread-local trampoline), an
# ambient store with the deferrer's verbs, and (DEFER) competitive
# succession. Stack depth, order and barging by N. The nested release (0
# outside DEFER) stops at 1000.
foreach(mode 3 4)
    set(releases 0 1 2 3)
    if(mode STREQUAL "4")
        list(APPEND releases 4)
    endif()
    foreach(release ${releases})
        set(target async_prototypes.slice.checks_release.${mode}.${release})
        add_executable(${target})
        target_sources(${target} PRIVATE checks_release.cpp)
        slice_mode_definitions(${target} ${mode})
        target_compile_definitions(${target} PRIVATE TH_GATE_RELEASE=${release})
        target_link_libraries(${target} PRIVATE async_prototypes.stdexec.5afe072)
        if(mode STREQUAL "3" AND release STREQUAL "0")
            set(ns 1 1000)
        else()
            set(ns 1 1000 1000000)
        endif()
        add_test(NAME slice.checks_release.${mode}.${release} COMMAND ${target} ${ns})
        set_tests_properties(
            slice.checks_release.${mode}.${release}
            PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0"
        )
    endforeach()
endforeach()

# The deferral protocol's measured scenarios (cg_defer.sh), as a short run.
foreach(mode 0 3 4 4t)
    add_executable(async_prototypes.slice.bench_defer.${mode})
    target_sources(async_prototypes.slice.bench_defer.${mode} PRIVATE bench_defer.cpp)
    slice_mode_definitions(async_prototypes.slice.bench_defer.${mode} ${mode})
    target_link_libraries(
        async_prototypes.slice.bench_defer.${mode}
        PRIVATE async_prototypes.stdexec.5afe072
    )
    foreach(
        scenario
        rt4
        rt4_typed
        gate_alone
        gate_handoff
        rw_read_alone
        rw_write_alone
        rw_to_writer
        rw_to_readers1
        rw_to_readers4
    )
        add_test(
            NAME slice.bench_defer.${mode}.${scenario}
            COMMAND async_prototypes.slice.bench_defer.${mode} ${scenario} 100
        )
    endforeach()
endforeach()

# Coroutines under the deferral protocol (DEFER only): the base protocol,
# +S1, +S1+S2, and +S1+S2 with tail calls. GCC compiles symmetric transfer as a
# tail call only when optimizing, and not under ASan, so with S1 the 1,000,000
# round trips would overflow the stack in the debug presets: those cap N.
foreach(variant base s1 s12 s12t)
    set(target async_prototypes.slice.checks_coro.${variant})
    add_executable(${target})
    target_sources(${target} PRIVATE checks_coro.cpp)
    target_compile_definitions(${target} PRIVATE TH_CHECK_NODES)
    target_compile_definitions(${target} PRIVATE TH_MODE=4)
    if(variant STREQUAL "s1")
        target_compile_definitions(${target} PRIVATE CORO_S1=1)
    elseif(variant STREQUAL "s12")
        target_compile_definitions(${target} PRIVATE CORO_S1=1 CORO_S2=1)
    elseif(variant STREQUAL "s12t")
        target_compile_definitions(${target} PRIVATE CORO_S1=1 CORO_S2=1 TH_TAIL=1)
    endif()
    target_link_libraries(${target} PRIVATE async_prototypes.stdexec.5afe072)
    if(variant STREQUAL "base" OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        set(cap 1000000)
    else()
        set(cap 1000)
    endif()
    add_test(NAME slice.checks_coro.${variant} COMMAND ${target} ${cap})
    set_tests_properties(
        slice.checks_coro.${variant}
        PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0"
    )
endforeach()
add_executable(async_prototypes.slice.bench_coro)
target_sources(async_prototypes.slice.bench_coro PRIVATE bench_coro.cpp)
target_compile_definitions(async_prototypes.slice.bench_coro PRIVATE TH_MODE=4 CORO_S1=1 CORO_S2=1)
target_link_libraries(async_prototypes.slice.bench_coro PRIVATE async_prototypes.stdexec.5afe072)
add_test(NAME slice.bench_coro COMMAND async_prototypes.slice.bench_coro 1000)

# A serializing executor over a two-worker pool, and affine. Also run under
# ThreadSanitizer by hand (see the README).
foreach(mode 0 3 4 4t)
    set(target async_prototypes.slice.checks_affine.${mode})
    add_executable(${target})
    target_sources(${target} PRIVATE checks_affine.cpp)
    slice_mode_definitions(${target} ${mode})
    target_compile_definitions(${target} PRIVATE SLICE_COUNT SLICE_RESOURCE_PROBE)
    target_link_libraries(${target} PRIVATE async_prototypes.stdexec.5afe072)
    add_test(NAME slice.checks_affine.${mode} COMMAND ${target})
endforeach()

# The stop-callback leaf: stopped before and after start, racing its start
# from another thread, and inside when_any in a loop, with stack depth.
foreach(mode 0 3 4 4t 5 5t)
    set(target async_prototypes.slice.checks_stop.${mode})
    add_executable(${target})
    target_sources(${target} PRIVATE checks_stop.cpp)
    target_compile_definitions(${target} PRIVATE TH_CHECK_NODES)
    slice_mode_definitions(${target} ${mode})
    target_link_libraries(${target} PRIVATE async_prototypes.stdexec.5afe072)
    add_test(NAME slice.checks_stop.${mode} COMMAND ${target})
    set_tests_properties(
        slice.checks_stop.${mode}
        PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0"
    )
endforeach()

# The C binding (W-170): a serial gate and a leaf written in C, over th_c.h's
# opaque deferrer. Calling a C function through the C++ erased handle's
# function type (and back) is a call through an incompatible function type,
# which the layouts make work on these ABIs; Clang's -fsanitize=function
# rejects it, so that one check is off here (see c_binding.hpp).
foreach(mode 4 4t)
    foreach(program checks_c bench_c)
        set(target async_prototypes.slice.${program}.${mode})
        add_executable(${target})
        target_sources(${target} PRIVATE ${program}.cpp th_c.cpp c_gate.c)
        slice_mode_definitions(${target} ${mode})
        target_compile_options(
            ${target}
            PRIVATE $<$<CXX_COMPILER_ID:Clang>:-fno-sanitize=function>
        )
        target_link_libraries(${target} PRIVATE async_prototypes.stdexec.5afe072)
    endforeach()
    add_test(NAME slice.checks_c.${mode} COMMAND async_prototypes.slice.checks_c.${mode})
    set_tests_properties(
        slice.checks_c.${mode}
        PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0"
    )
    foreach(scenario c_gate_alone c_gate_handoff c_leaf c_push)
        add_test(
            NAME slice.bench_c.${mode}.${scenario}
            COMMAND async_prototypes.slice.bench_c.${mode} ${scenario} 100
        )
    endforeach()
endforeach()

# Constrained builds (Target 7): DEFER's checks without exceptions or RTTI.
foreach(program checks_defer checks_rw checks_stop checks_constexpr)
    set(target async_prototypes.slice.${program}.noexcept)
    add_executable(${target})
    target_sources(${target} PRIVATE ${program}.cpp)
    target_compile_definitions(${target} PRIVATE TH_MODE=4)
    target_compile_options(
        ${target}
        PRIVATE
            -fno-exceptions
            -fno-rtti
            $<$<CXX_COMPILER_ID:GNU>:-fno-sanitize=null,nonnull-attribute,returns-nonnull-attribute>
    )
    target_link_libraries(${target} PRIVATE async_prototypes.stdexec.5afe072)
    add_test(NAME slice.${program}.noexcept COMMAND ${target})
    set_tests_properties(
        slice.${program}.noexcept
        PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0"
    )
endforeach()

# The slice is built as C++26, whatever the preset says: its constant-evaluation
# checks need placement new (P2747) and casts from void* (P2738) in constant
# expressions.
get_property(slice_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
set_target_properties(${slice_targets} PROPERTIES CXX_STANDARD 26 CXX_STANDARD_REQUIRED ON)
